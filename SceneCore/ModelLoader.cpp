#include "ModelLoader.h"
#include "ModelSupport.h"
#include <algorithm>
#include <exception>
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
}

void ModelLoader::BeginFrame() { ++m_frame; }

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

ModelLoader::Ticket ModelLoader::RequestResource(const QString& path, Source source, bool image, bool refresh)
{
    if(path.isEmpty() || m_stopping) return {};
    // Lexical keys never stat, canonicalize, search directories or decode.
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
    auto identity = (QString::number(static_cast<int>(keySource)) + (image ? ":image:" : ":model:") + key).toStdString();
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
            job->used = m_frame;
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
            return job;
        }
        m_entries.erase(found);
    }
    auto job = std::make_shared<Job>();
    job->requested = path;
    job->source = source;
    job->imageRequest = image;
    job->used = m_frame;
    job->nextCheck = now + m_checkInterval;
    {
        std::lock_guard lock(m_mutex);
        std::erase_if(m_queue, [](const auto& task) { return task.job->cancel.load(std::memory_order_relaxed); });
        if(m_queue.size() >= 32) return {};
        m_queue.push_back({job, false});
        if(!m_worker.joinable()) m_worker = std::thread([this] { Run(); });
    }
    m_entries.emplace(identity, job);
    m_wake.notify_one();
    return job;
}

bool ModelLoader::Images::Poll(ModelLoader& loader)
{
    m_loader = &loader;
    bool changed = false;
    for(auto& [path, entry] : m_entries)
    {
        auto ticket = loader.RequestImage(QString::fromStdString(path));
        const auto status = ticket ? ticket->status.load(std::memory_order_acquire) : Status::Queued;
        changed |= ticket != entry.ticket || status != entry.status;
        entry = {std::move(ticket), status};
    }
    return changed;
}

QImage ModelLoader::Images::Read(const std::string& path)
{
    if(path.empty() || !m_loader) return {};
    auto& entry = m_entries[path];
    entry.ticket = m_loader->RequestImage(QString::fromStdString(path));
    entry.status = entry.ticket ? entry.ticket->status.load(std::memory_order_acquire) : Status::Queued;
    return entry.status == Status::Ready ? entry.ticket->image : QImage{};
}

void ModelLoader::EndFrame()
{
    std::vector<std::pair<std::string, Ticket>> idle;
    for(auto it = m_entries.begin(); it != m_entries.end();)
    {
        auto& job = it->second;
        if(job->used == m_frame) { ++it; continue; }
        const auto status = job->status.load(std::memory_order_acquire);
        if(status == Status::Queued || status == Status::Loading || status == Status::Cancelled)
        {
            job->cancel.store(true, std::memory_order_relaxed);
            auto queued = Status::Queued;
            job->status.compare_exchange_strong(queued, Status::Cancelled, std::memory_order_release);
            it = m_entries.erase(it);
        }
        else
        {
            idle.emplace_back(it->first, job);
            ++it;
        }
    }
    std::sort(idle.begin(), idle.end(), [](const auto& a, const auto& b) { return a.second->used > b.second->used; });
    for(std::size_t i = 32; i < idle.size(); ++i) m_entries.erase(idle[i].first);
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
            if(path != job->path || Identity(*job, path).toStdString() != job->identity)
                job->status.store(Status::Cancelled, std::memory_order_release);
            job->checkDone.store(true, std::memory_order_release);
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
