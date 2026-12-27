#include "ModelLoader.h"
#include "ModelSupport.h"
#include "MatchMetrics.h"
#include <algorithm>
#include <exception>
#include <utility>
#include <limits>
#include <QPainter>
#include <QJsonDocument>
#include <QJsonObject>

namespace
{
// Filename-only LoadedObject entries hide source edits and retain failed loads.
// Keep content-based immutable sharing; ModelLoader owns versioned file caching.
class ModelSharedObjects : public vsg::Inherit<vsg::SharedObjects, ModelSharedObjects>
{
public:
    bool suitable(const vsg::Path&) const override { return false; }
};

bool TileExists(const QString& root, int zoom, int x, int y)
{
    return QFileInfo::exists(root + QString("/%1/%2/%3.jpg").arg(zoom).arg(x).arg(y));
}

int HighestCompleteZoom(const QString& root, int maxZoom)
{
    for(int zoom = maxZoom; zoom >= 0; --zoom)
    {
        const int tilesX = 1 << (zoom + 1);
        const int tilesY = 1 << zoom;
        bool complete = true;
        for(int x = 0; x < tilesX && complete; ++x)
        {
            for(int y = 0; y < tilesY; ++y)
            {
                if(!TileExists(root, zoom, x, y))
                {
                    complete = false;
                    break;
                }
            }
        }
        if(complete)
        {
            return zoom;
        }
    }
    return -1;
}

QImage MosaicImagery(const QString& root, const std::atomic_bool& cancel)
{
    QImage canvas;
    const int zoom = HighestCompleteZoom(root, 3);
    if(zoom >= 0)
    {
        const int tilesX = 1 << (zoom + 1);
        const int tilesY = 1 << zoom;
        canvas = QImage(tilesX * 256, tilesY * 256, QImage::Format_RGBA8888);
        canvas.fill(QColor(20, 60, 120));
        QPainter painter(&canvas);
        for(int x = 0; x < tilesX; ++x)
        {
            for(int y = 0; y < tilesY; ++y)
            {
                if(cancel.load(std::memory_order_relaxed)) return {};
                QImage tile;
                tile.load(root + QString("/%1/%2/%3.jpg").arg(zoom).arg(x).arg(y));
                if(tile.isNull())
                {
                    continue;
                }
                const int destY = (tilesY - 1 - y) * 256;
                painter.drawImage(QRect(x * 256, destY, 256, 256), tile);
            }
        }
        painter.end();
    }
    else
    {
        canvas = QImage(512, 256, QImage::Format_RGBA8888);
        canvas.fill(QColor(20, 60, 120));
    }

    return canvas;
}

bool LegacyFormat(const QFileInfo& info)
{
    const auto suffix = info.suffix().toLower();
    return suffix == "ive" || suffix == "flt" || suffix == "osg" || suffix == "osgb" || suffix == "osgt";
}
bool Unsupported(const QString& path)
{
    const auto suffix = QFileInfo(path).suffix().toLower();
    return suffix == "ive" || suffix == "flt";
}
}

ModelLoader::ModelLoader(Reader reader, QString dataRoot, vsg::Paths searchPaths,
    std::chrono::milliseconds checkInterval)
    : m_reader(std::move(reader)), m_dataRoot(std::move(dataRoot)), m_workingDirectory(QDir::currentPath()),
      m_searchPaths(std::move(searchPaths)), m_checkInterval(checkInterval) {}
ModelLoader::~ModelLoader() { Stop(); }

void ModelLoader::Stop()
{
    *m_lifetime = nullptr;
    {
        std::lock_guard lock(m_mutex);
        m_stopping = true;
        for(auto& [key, job] : m_entries) job->cancel.store(true, std::memory_order_relaxed);
        for(auto& task : m_queue)
            if(!task.check) task.job->status.store(Status::Cancelled, std::memory_order_release);
        m_queue.clear();
    }
    m_wake.notify_one();
    if(m_worker.joinable()) m_worker.join();
    m_bindings.clear();
    m_watchers.clear();
    m_due.clear();
    m_pending.clear();
    m_publications.clear();
}

void ModelLoader::BeginFrame() { ++m_frame; Poll(); }

ModelLoader::Binding::~Binding()
{
    if(auto live = owner.lock(); live && *live) (*live)->Unbind(*this);
}

ModelLoader::Bound ModelLoader::Bind(const QString& path, Source source, bool image, std::function<void()> changed)
{
    if(path.isEmpty() || m_stopping) return {};
    auto binding = std::make_shared<Binding>();
    binding->owner = m_lifetime;
    binding->id = ++m_bindingRevision;
    binding->path = path;
    binding->source = source;
    binding->image = image;
    m_bindings.emplace(binding->id, binding.get());
    Update(*binding);
    // The caller consumes this initial state immediately. Only subsequent
    // publications need to schedule another consumer rebuild.
    binding->changed = std::move(changed);
    return binding;
}

void ModelLoader::Schedule(const Ticket& ticket)
{
    if(!ticket->bindings) return;
    const auto time = std::max(ticket->nextCheck, std::chrono::steady_clock::now() + std::chrono::milliseconds(1));
    if(ticket->scheduled) m_due.erase({ticket->due, ticket.get()});
    ticket->due = time;
    ticket->scheduled = true;
    m_due[{time, ticket.get()}] = ticket;
}

void ModelLoader::Release(const Ticket& ticket)
{
    if(--ticket->bindings) return;
    if(ticket->scheduled) m_due.erase({ticket->due, ticket.get()});
    ticket->scheduled = false;
    const auto found = m_entries.find(ticket->cacheKey);
    if(found != m_entries.end() && found->second == ticket) m_unbound.insert(ticket);
    // File-image consumers may Clear/Read while rebuilding in the same frame.
    // EndFrame cancels images that remain unbound after that rebuild.
    if((!ticket->imageRequest || ticket->source == Source::Mosaic) && ticket->used != m_frame &&
        (ticket->status.load(std::memory_order_acquire) == Status::Queued ||
        ticket->status.load(std::memory_order_acquire) == Status::Loading))
        ticket->cancel.store(true, std::memory_order_relaxed);
    // A released binding joins the recent idle cache, without claiming a
    // legacy Request/Use heartbeat in the current frame.
    if(ticket->used != m_frame) ticket->used = m_frame ? m_frame - 1 : 0;
}

void ModelLoader::Unbind(Binding& binding)
{
    m_bindings.erase(binding.id);
    m_pending.erase(binding.id);
    if(auto& ticket = binding.ticket)
    {
        auto watchers = m_watchers.find(ticket.get());
        if(watchers != m_watchers.end())
        {
            watchers->second.erase(binding.id);
            if(watchers->second.empty()) m_watchers.erase(watchers);
        }
        Release(ticket);
    }
}

void ModelLoader::Update(Binding& binding)
{
    Adopt(binding, RequestResource(binding.path, binding.source, binding.image, false, true, &binding.key));
}

void ModelLoader::Adopt(Binding& binding, const Ticket& ticket)
{
    const auto status = ticket ? ticket->status.load(std::memory_order_acquire) : Status::Queued;
    const bool changed = ticket != binding.ticket || status != binding.status;
    if(ticket != binding.ticket)
    {
        if(binding.ticket)
        {
            auto old = std::move(binding.ticket);
            auto watchers = m_watchers.find(old.get());
            if(watchers != m_watchers.end())
            {
                watchers->second.erase(binding.id);
                if(watchers->second.empty()) m_watchers.erase(watchers);
            }
            Release(old);
        }
        binding.ticket = ticket;
        if(ticket)
        {
            ++ticket->bindings;
            m_watchers[ticket.get()].insert(binding.id);
            m_unbound.erase(ticket);
        }
    }
    binding.status = status;
    if(!ticket) m_pending.insert(binding.id);
    else
    {
        m_pending.erase(binding.id);
        if((status == Status::Ready || status == Status::Failed) && !ticket->scheduled)
            Schedule(ticket);
    }
    if(changed && binding.changed) binding.changed();
}

void ModelLoader::Refresh(const Ticket& old)
{
    if(!old->bindings) return;
    auto ticket = RequestResource(old->requested, old->source, old->imageRequest, false, true, &old->cacheKey);
    const auto status = ticket ? ticket->status.load(std::memory_order_acquire) : Status::Queued;
    if(ticket == old && old->publication == status)
    {
        Schedule(old);
        return;
    }
    old->publication = status;
    const auto found = m_watchers.find(old.get());
    if(found == m_watchers.end()) return;
    const auto ids = found->second;
    for(const auto id : ids)
        if(auto binding = m_bindings.find(id); binding != m_bindings.end()) Adopt(*binding->second, ticket);
}

void ModelLoader::Poll()
{
    std::vector<Ticket> publications;
    {
        std::lock_guard lock(m_mutex);
        publications.swap(m_publications);
    }
    auto pending = std::move(m_pending);
    m_pending.clear();
    std::unordered_map<std::string, Ticket> attempted;
    for(const auto id : pending)
        if(auto found = m_bindings.find(id); found != m_bindings.end())
        {
            auto& binding = *found->second;
            auto [attempt, inserted] = attempted.try_emplace(binding.key);
            if(inserted) attempt->second = RequestResource(binding.path, binding.source, binding.image, false, true, &binding.key);
            Adopt(binding, attempt->second);
        }
    for(const auto& ticket : publications) Refresh(ticket);
    const auto now = std::chrono::steady_clock::now();
    while(!m_due.empty() && m_due.begin()->first.first <= now)
    {
        auto ticket = m_due.begin()->second;
        m_due.erase(m_due.begin());
        ticket->scheduled = false;
        Refresh(ticket);
    }
}

QString ModelLoader::Identity(const Job& job, const QString& path)
{
    if(job.source != Source::Mosaic) return ModelSupport::SourceIdentity(path);
    QString identity = path;
    // This exceptional fallback has at most 128 visible local tiles. Include
    // every candidate so a newly completed higher level invalidates the mosaic.
    for(int zoom = 0; zoom <= 3; ++zoom)
        for(int x = 0; x < (1 << (zoom + 1)); ++x)
            for(int y = 0; y < (1 << zoom); ++y)
            {
                if(job.cancel.load(std::memory_order_relaxed)) return {};
                identity += '\n' + ModelSupport::SourceIdentity(path + QString("/%1/%2/%3.jpg").arg(zoom).arg(x).arg(y));
            }
    return identity;
}

QString ModelLoader::Resolve(const Job& job) const
{
    const auto& path = job.requested;
    if(QFileInfo(path).isAbsolute()) return path;
    if(job.source == Source::Data) return m_dataRoot + path;
    if(job.source == Source::ExistingThenData && !QFileInfo::exists(path) && QFileInfo::exists(m_dataRoot + path))
        return m_dataRoot + path;
    if(job.source == Source::SearchPaths)
    {
        const auto found = vsg::findFile(path.toStdString(), m_searchPaths);
        if(found) return QString::fromStdString(found.string());
    }
    return path;
}

ModelLoader::Ticket ModelLoader::Request(const QString& path, Source source, bool refresh)
{
    return RequestResource(path, source, false, refresh);
}

ModelLoader::Ticket ModelLoader::RequestImage(const QString& path, Source source)
{
    return RequestResource(path, source, true, false);
}

ModelLoader::Ticket ModelLoader::RequestResource(const QString& path, Source source, bool image, bool refresh, bool bound, std::string* cachedKey)
{
    if(path.isEmpty() || m_stopping) return {};
    // Count every real nonempty path-processing entry, including periodic
    // resource checks, independently of the caller's binding/cache strategy.
    if(MatchMetrics::Enabled()) ++MatchMetrics::counters.requests;
    // Lexical keys never stat, canonicalize, search directories or decode.
    std::string identity = cachedKey ? *cachedKey : std::string{};
    if(identity.empty())
    {
        auto keySource = source;
        const bool absolute = QFileInfo(path).isAbsolute();
        QString key = path;
        if(absolute && source != Source::Mosaic && source != Source::Tileset) source = keySource = Source::Direct;
        else if(source == Source::Data)
        {
            key = m_dataRoot + path;
            keySource = Source::Direct;
        }
        key = QDir::cleanPath(QDir::fromNativeSeparators(QDir(m_workingDirectory).absoluteFilePath(key)));
#ifdef Q_OS_WIN
        key = key.toCaseFolded();
#endif
        identity = (QString::number(static_cast<int>(keySource)) + (image ? ":image:" : ":model:") + key).toStdString();
        if(cachedKey) *cachedKey = identity;
    }
    // A forced read is its own publication. Normal bindings retain their ready
    // cache entry while this caller loads a fresh immutable prototype.
    if(refresh) identity += ":refresh:" + std::to_string(++m_refreshRevision);
    const auto now = std::chrono::steady_clock::now();
    auto found = m_entries.find(identity);
    if(found != m_entries.end())
    {
        auto& job = found->second;
        const auto status = job->status.load(std::memory_order_acquire);
        if(job->checkDone.exchange(false, std::memory_order_acquire)) job->checking = false;
        if(status != Status::Cancelled && !job->cancel.load(std::memory_order_relaxed) &&
            !(status == Status::Failed && now - job->completed >= std::chrono::seconds(2)))
        {
            if(!bound) job->used = m_frame;
            if((status == Status::Ready || status == Status::Failed) && !job->checking && now >= job->nextCheck)
            {
                std::lock_guard lock(m_mutex);
                if(m_queue.size() < 32)
                {
                    m_queue.push_back({job, true});
                    job->checking = true;
                    job->nextCheck = now + m_checkInterval;
                    m_wake.notify_one();
                }
            }
            if(!bound && job->bindings == 0) m_unbound.insert(job);
            return job;
        }
        m_unbound.erase(job);
        m_entries.erase(found);
    }
    auto job = std::make_shared<Job>();
    job->requested = path;
    job->source = source;
    job->imageRequest = image;
    job->used = bound ? std::numeric_limits<std::uint64_t>::max() : m_frame;
    job->cacheKey = identity;
    job->nextCheck = now + m_checkInterval;
    {
        std::lock_guard lock(m_mutex);
        std::erase_if(m_queue, [](const auto& task) { return task.job->cancel.load(std::memory_order_relaxed); });
        if(m_queue.size() >= 32) return {};
        m_queue.push_back({job, false});
        if(!m_worker.joinable()) m_worker = std::thread([this] { Run(); });
    }
    m_entries.emplace(identity, job);
    if(!bound) m_unbound.insert(job);
    m_wake.notify_one();
    return job;
}

bool ModelLoader::Images::Poll(ModelLoader& loader)
{
    if(m_loader != &loader || (!m_entries.empty() && m_entries.begin()->second.binding &&
        !m_entries.begin()->second.binding->Connected(loader)))
        Clear();
    m_loader = &loader;
    loader.Poll();
    return std::exchange(m_dirty, false);
}

QImage ModelLoader::Images::Read(const std::string& path)
{
    if(path.empty() || !m_loader) return {};
    auto& entry = m_entries[path];
    if(!entry.binding)
        entry.binding = m_loader->Bind(QString::fromStdString(path), Source::Data, true, [this] { m_dirty = true; });
    const auto ticket = entry.binding ? entry.binding->Get() : Ticket{};
    return ticket && entry.binding->State() == Status::Ready ? ticket->image : QImage{};
}

void ModelLoader::EndFrame()
{
    std::vector<std::pair<std::string, Ticket>> idle;
    for(auto it = m_unbound.begin(); it != m_unbound.end();)
    {
        const auto& job = *it;
        if(job->bindings) { it = m_unbound.erase(it); continue; }
        if(job->used == m_frame) { ++it; continue; }
        const auto status = job->status.load(std::memory_order_acquire);
        if(status == Status::Queued || status == Status::Loading || status == Status::Cancelled)
        {
            job->cancel.store(true, std::memory_order_relaxed);
            auto queued = Status::Queued;
            job->status.compare_exchange_strong(queued, Status::Cancelled, std::memory_order_release);
            const auto found = m_entries.find(job->cacheKey);
            if(found != m_entries.end() && found->second == job) m_entries.erase(found);
            it = m_unbound.erase(it);
        }
        else
        {
            idle.emplace_back(job->cacheKey, job);
            ++it;
        }
    }
    std::sort(idle.begin(), idle.end(), [](const auto& a, const auto& b) { return a.second->used > b.second->used; });
    for(std::size_t i = 32; i < idle.size(); ++i)
    {
        const auto found = m_entries.find(idle[i].first);
        if(found != m_entries.end() && found->second == idle[i].second) m_entries.erase(found);
        m_unbound.erase(idle[i].second);
    }
}

void ModelLoader::Run()
{
    for(;;)
    {
        Task task;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
            if(m_stopping) return;
            task = m_queue.front();
            m_queue.pop_front();
        }
        auto& job = task.job;
        if(task.check)
        {
            const auto path = Resolve(*job);
            const bool changed = path != job->path || Identity(*job, path).toStdString() != job->identity;
            if(changed) job->status.store(Status::Cancelled, std::memory_order_release);
            job->checkDone.store(true, std::memory_order_release);
            if(changed) { std::lock_guard lock(m_mutex); m_publications.push_back(job); }
            continue;
        }
        if(!job->cancel.load(std::memory_order_relaxed))
        {
            job->status.store(Status::Loading, std::memory_order_release);
            try
            {
                job->path = Resolve(*job);
                job->identity = Identity(*job, job->path).toStdString();
                if(job->source == Source::Mosaic) job->image = MosaicImagery(job->path, job->cancel);
                else if(job->source == Source::Tileset)
                {
                    QFile manifest(job->path);
                    if(manifest.open(QIODevice::ReadOnly))
                    {
                        const auto document = QJsonDocument::fromJson(manifest.readAll());
                        const auto root = document.object();
                        if(root.value("asset").isObject() && root.value("root").isObject() &&
                            root.value("root").toObject().value("boundingVolume").isObject())
                            job->manifestValidated = true;
                    }
                }
                else if(job->imageRequest) job->image.load(job->path);
                else job->model = m_reader(job->path, job->cancel);
            }
            catch(const std::exception& error)
            {
                qWarning() << "VMap resource reader failed:" << job->path << error.what();
            }
        }
        const bool cancelled = job->cancel.load(std::memory_order_relaxed) ||
            Identity(*job, job->path).toStdString() != job->identity;
        if(cancelled) { job->model = {}; job->image = {}; }
        job->completed = std::chrono::steady_clock::now();
        job->status.store(cancelled ? Status::Cancelled : (job->model || !job->image.isNull() || job->manifestValidated) ? Status::Ready : Status::Failed,
            std::memory_order_release);
        { std::lock_guard lock(m_mutex); m_publications.push_back(job); }
    }
}

vsg::ref_ptr<vsg::Node> ModelLoader::Read(const QString& path, vsg::ref_ptr<vsg::Options> base,
    const QString& executableDirectory, const std::atomic_bool& cancel)
{
    if(cancel.load(std::memory_order_relaxed)) return {};
    const QFileInfo info(path);
    if(!base->sharedObjects || !base->sharedObjects.cast<ModelSharedObjects>())
        base->sharedObjects = ModelSharedObjects::create();
    base->sharedObjects->prune();
    auto options = vsg::Options::create(*base);
    ModelSupport::ConfigureOptions(*options, info.absolutePath());
    QString loadedPath = info.absoluteFilePath();
    const QString converted = ModelSupport::ConvertedModelPath(path, executableDirectory);
    auto read = [&](const QString& candidate) -> vsg::ref_ptr<vsg::Node> {
        if(cancel.load(std::memory_order_relaxed) || Unsupported(candidate) || !QFileInfo::exists(candidate)) return {};
        std::unique_ptr<QLockFile> cacheLock;
        if(candidate == converted)
        {
            cacheLock = std::make_unique<QLockFile>(converted + ".lock");
            cacheLock->setStaleLockTime(0);
            QElapsedTimer elapsed;
            elapsed.start();
            while(!cacheLock->tryLock(50))
                if(cancel.load(std::memory_order_relaxed) || elapsed.elapsed() >= 30000) return {};
            if(cancel.load(std::memory_order_relaxed)) return {};
            QFile ready(converted + ".ready");
            if(!ready.open(QIODevice::ReadOnly) || ready.readAll() != ModelSupport::SourceIdentity(path).toUtf8()) return {};
        }
        return vsg::read_cast<vsg::Node>(candidate.toStdString(), options);
    };
    auto loaded = read(loadedPath);
    if(!loaded)
    {
        const QString stem = info.absolutePath() + "/" + info.completeBaseName();
        QStringList candidates{stem + ".vsgt", stem + ".vsgb", stem + ".gltf", stem + ".glb", stem + ".obj"};
        const QString legacy = QDir(executableDirectory).filePath("Cache/models/" + info.completeBaseName() + ".obj");
        if(LegacyFormat(info))
        {
            if(!QDir(info.absolutePath()).entryList({"*.rgb"}, QDir::Files).isEmpty())
            {
                candidates.removeAll(stem + ".obj");
                candidates.prepend(stem + ".obj");
            }
            if(QFileInfo::exists(legacy)) candidates.prepend(legacy);
            if(QFileInfo::exists(converted)) candidates.prepend(converted);
        }
        for(const auto& candidate : candidates)
        {
            loaded = read(candidate);
            if(loaded) { loadedPath = candidate; break; }
        }
        if(!loaded && LegacyFormat(info) && !cancel.load(std::memory_order_relaxed) &&
            ModelSupport::ConvertModelWithOsgConv(info.absoluteFilePath(), converted, executableDirectory, &cancel))
        {
            loaded = read(converted);
            loadedPath = converted;
        }
    }
    if(cancel.load(std::memory_order_relaxed)) return {};
    if(loaded) ModelSupport::LogMaterials(*loaded, info.absoluteFilePath(), loadedPath);
    else qWarning() << "VMap cannot read model" << path;
    return loaded;
}
