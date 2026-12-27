#include "ModelSupport.h"
#include "ModelIbl.h"
#include "ModelLoader.h"
#include "MatchMetrics.h"
#include "AlwaysOnTopCommands.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QTextStream>
#include <cmath>
#include <iostream>
#include <thread>

namespace
{
void U16(QByteArray& bytes, int offset, unsigned value)
{
    bytes[offset] = static_cast<char>(value >> 8);
    bytes[offset + 1] = static_cast<char>(value);
}

void U32(QByteArray& bytes, int offset, unsigned value)
{
    for(int i = 0; i < 4; ++i) bytes[offset + i] = static_cast<char>(value >> (24 - i * 8));
}

QByteArray SgiFixture(bool rle)
{
    // Two-by-two RGBA; SGI planes and rows are ordered from the bottom.
    const unsigned pixels[4][4] = {{90,100,110,120}, {130,140,150,160}, {10,20,30,40}, {50,60,70,80}};
    QByteArray bytes(rle ? 608 : 528, '\0');
    U16(bytes, 0, 474);
    bytes[2] = rle ? 1 : 0;
    bytes[3] = 1;
    U16(bytes, 4, 3); U16(bytes, 6, 2); U16(bytes, 8, 2); U16(bytes, 10, 4);
    for(int channel = 0; channel < 4; ++channel)
    {
        for(int row = 0; row < 2; ++row)
        {
            const int index = channel * 2 + row;
            int offset = rle ? 576 + index * 4 : 512 + index * 2;
            if(rle)
            {
                U32(bytes, 512 + index * 4, offset);
                U32(bytes, 544 + index * 4, 4);
                bytes[offset++] = static_cast<char>(0x82);
            }
            bytes[offset++] = static_cast<char>(pixels[row * 2][channel]);
            bytes[offset] = static_cast<char>(pixels[row * 2 + 1][channel]);
        }
    }
    return bytes;
}

bool Save(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool Check(bool condition, const char* description)
{
    if(!condition) std::cerr << "FAIL: " << description << '\n';
    return condition;
}

bool WaitModel(const ModelLoader::Ticket& job, ModelLoader::Status expected)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while(std::chrono::steady_clock::now() < deadline)
    {
        if(job->status.load(std::memory_order_acquire) == expected) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Check(false, "model worker completion deadline");
}

ModelLoader::Ticket WaitReplacement(ModelLoader& loader, const QString& path, const ModelLoader::Ticket& old)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while(std::chrono::steady_clock::now() < deadline)
    {
        auto ticket = loader.Request(path);
        if(ticket && ticket != old) return ticket;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(false, "background source invalidation deadline");
    return {};
}

class CompletedModelReader : public vsg::Inherit<vsg::ReaderWriter, CompletedModelReader>
{
public:
    mutable std::atomic_bool partial{false};
    vsg::ref_ptr<vsg::Object> read(const vsg::Path& path, vsg::ref_ptr<const vsg::Options>) const override
    {
        if(QFileInfo(QString::fromStdString(path.string())).fileName() != "model.obj") return {};
        QFile file(QString::fromStdString(path.string()));
        if(!file.open(QIODevice::ReadOnly)) return {};
        if(file.readAll() != "complete OBJ")
        {
            partial.store(true);
            return {};
        }
        return vsg::Group::create();
    }
};

bool CheckLoader()
{
    QTemporaryDir directory;
    if(!Check(directory.isValid(), "loader temporary directory")) return false;
    const auto firstPath = directory.filePath("first/model.obj");
    const auto secondPath = directory.filePath("second/model.obj");
    if(!Check(QDir().mkpath(QFileInfo(firstPath).absolutePath()) &&
        QDir().mkpath(QFileInfo(secondPath).absolutePath()) && Save(firstPath, "first") &&
        Save(secondPath, "second"), "same-name resource fixtures")) return false;
    if(!Check(ModelSupport::ConvertedModelPath(firstPath, directory.path()) !=
        ModelSupport::ConvertedModelPath(secondPath, directory.path()), "conversion cache isolates full source paths")) return false;

    std::atomic_bool release{false};
    std::atomic_int reads{0};
    ModelLoader loader([&](const QString& path, const std::atomic_bool& cancel) -> vsg::ref_ptr<vsg::Node> {
        ++reads;
        while(!release.load() && !cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if(cancel.load() || !QFileInfo::exists(path)) return {};
        return vsg::Group::create();
    }, {}, {}, std::chrono::milliseconds(20));
    loader.BeginFrame();
    const auto first = loader.Request(firstPath);
    const auto second = loader.Request(secondPath);
    if(!Check(first && second && first != second && loader.Request(firstPath) == first,
        "same identity coalesces and different directories remain distinct")) return false;
    loader.EndFrame();
    loader.BeginFrame();
    if(!Check(loader.Request(secondPath) == second, "remaining consumer retains pending request")) return false;
    loader.EndFrame();
    release = true;
    if(!WaitModel(first, ModelLoader::Status::Cancelled) || !WaitModel(second, ModelLoader::Status::Ready)) return false;
    const int completedReads = reads.load();
    if(!Check(loader.Request(secondPath) == second && reads.load() == completedReads,
        "ready resources reuse their prototype without another read")) return false;
    release = false;
    loader.BeginFrame();
    const auto forced = loader.Request(secondPath, ModelLoader::Source::Direct, true);
    loader.Use(second);
    loader.EndFrame();
    if(!Check(forced && forced != second, "forced reread owns an independent publication") ||
        !WaitModel(forced, ModelLoader::Status::Loading) ||
        !Check(loader.Request(secondPath) == second && second->status.load() == ModelLoader::Status::Ready && second->model,
            "ordinary consumers retain their loaded prototype during another consumer's forced reread")) return false;
    release = true;
    if(!WaitModel(forced, ModelLoader::Status::Ready) ||
        !Check(forced->model && forced->model != second->model && reads.load() == completedReads + 1 &&
            loader.Request(secondPath) == second,
            "forced decoding produces a distinct model without replacing the ordinary cache entry")) return false;
    const auto oldModel = second->model;
    const auto oldCachePath = ModelSupport::ConvertedModelPath(secondPath, directory.path());
    if(!Check(Save(secondPath, "changed source with another version"), "update source version")) return false;
    loader.BeginFrame();
    const auto changed = WaitReplacement(loader, secondPath, second);
    loader.EndFrame();
    if(!Check(changed && changed != second && oldCachePath != ModelSupport::ConvertedModelPath(secondPath, directory.path()),
        "source changes invalidate memory and conversion cache")) return false;
    if(!WaitModel(changed, ModelLoader::Status::Ready) ||
        !Check(changed->model != oldModel && second->model == oldModel, "late/new version does not overwrite an old ticket")) return false;
    const auto missingPath = directory.filePath("missing.obj");
    loader.BeginFrame();
    const auto missing = loader.Request(missingPath);
    loader.Request(secondPath);
    loader.EndFrame();
    if(!WaitModel(missing, ModelLoader::Status::Failed)) return false;
    if(!Check(loader.Request(missingPath) == missing, "failure has bounded retry backoff")) return false;
    if(!Check(Save(missingPath, "now available"), "restore failed resource")) return false;
    const auto retry = WaitReplacement(loader, missingPath, missing);
    if(!Check(retry && retry != missing, "background version check retries changed failed source") ||
        !WaitModel(retry, ModelLoader::Status::Ready)) return false;
    loader.Stop();

    // Two independent consumers share one immutable decoded image. Publication
    // changes are polled without invoking the model reader or touching Vulkan.
    std::atomic_bool imageGate{false};
    ModelLoader images([&](const QString&, const std::atomic_bool& cancel) -> vsg::ref_ptr<vsg::Node> {
        while(!imageGate.load() && !cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return {};
    },
        directory.path() + "/", {}, std::chrono::milliseconds(20));
    QImage pixels(2, 2, QImage::Format_RGBA8888);
    pixels.fill(QColor(11, 22, 33, 44));
    pixels.setPixelColor(0, 1, QColor(99, 88, 77, 66));
    const auto imagePath = directory.filePath("shared.png");
    if(!Check(pixels.save(imagePath), "image fixture")) return false;
    ModelLoader::Images firstView, secondView;
    images.BeginFrame();
    const auto imageBlocker = images.Request(firstPath);
    if(!WaitModel(imageBlocker, ModelLoader::Status::Loading)) return false;
    firstView.Poll(images); secondView.Poll(images);
    firstView.Read("shared.png"); secondView.Read("shared.png");
    const auto image = images.RequestImage("shared.png");
    if(!Check(image == images.RequestImage(imagePath), "relative data and absolute image requests coalesce")) return false;
    ModelLoader::Images abandonedView;
    const auto abandonedPath = directory.filePath("abandoned.png");
    if(!Check(pixels.save(abandonedPath), "abandoned queued image fixture")) return false;
    abandonedView.Poll(images);
    abandonedView.Read("abandoned.png");
    const auto abandonedImage = images.RequestImage("abandoned.png");
    images.EndFrame();
    // Keep the worker blocked across a frame boundary, so the old RequestImage
    // heartbeat cannot mask a Clear/Read cancellation of the last binding.
    images.BeginFrame();
    images.Use(imageBlocker);
    firstView.Clear();
    secondView.Clear();
    firstView.Read("shared.png");
    secondView.Read("shared.png");
    if(!Check(!image->cancel.load() && image->status.load() == ModelLoader::Status::Queued &&
        images.RequestImage("shared.png") == image,
        "queued image Clear/Read reuses the original uncancelled request in the same frame")) return false;
    abandonedView.Clear();
    images.EndFrame();
    if(!Check(abandonedImage && abandonedImage->cancel.load() &&
        abandonedImage->status.load() == ModelLoader::Status::Cancelled,
        "queued image with no consumer at frame end is cancelled")) return false;
    imageGate = true;
    if(!WaitModel(image, ModelLoader::Status::Ready) ||
        !Check(firstView.Poll(images) && secondView.Poll(images) &&
            firstView.Read("shared.png").pixelColor(0, 0) == QColor(11, 22, 33, 44) &&
            firstView.Read("shared.png").pixelColor(0, 1) == QColor(99, 88, 77, 66) &&
            secondView.Read("shared.png").constBits() == image->image.constBits(), "shared image completion retains orientation and alpha")) return false;
    // HUD and sky consumers clear and read their image set while rebuilding.
    // A synchronous ready cache hit is consumed by that rebuild itself; it
    // must not request another rebuild on the following frame.
    for(int rebuild = 0; rebuild < 3; ++rebuild)
    {
        firstView.Clear();
        if(!Check(firstView.Read("shared.png").constBits() == image->image.constBits(),
            "consumer rebuild immediately reads the existing ready publication")) return false;
        images.BeginFrame();
        const bool firstChanged = firstView.Poll(images);
        const bool secondChanged = secondView.Poll(images);
        images.EndFrame();
        if(!Check(!firstChanged && !secondChanged,
            "ready Clear/Read rebuild does not dirty the next frame")) return false;
    }
    pixels = QImage(3, 2, QImage::Format_RGBA8888);
    pixels.fill(QColor(55, 66, 77, 88));
    if(!Check(pixels.save(imagePath), "replace image data")) return false;
    const auto imageDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    ModelLoader::Ticket updated;
    while(std::chrono::steady_clock::now() < imageDeadline)
    {
        firstView.Poll(images); secondView.Poll(images);
        updated = images.RequestImage("shared.png");
        if(updated != image && updated && updated->status.load(std::memory_order_acquire) == ModelLoader::Status::Ready) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    firstView.Poll(images); secondView.Poll(images);
    if(!Check(updated && updated != image && firstView.Read("shared.png").width() == 3 &&
        secondView.Read("shared.png").pixelColor(0, 0) == QColor(55, 66, 77, 88) && image->image.width() == 2,
        "image source update reaches both consumers without mutating the old publication")) return false;
    const auto waitViews = [&](bool ready) {
        bool firstNotified = false, secondNotified = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while(std::chrono::steady_clock::now() < deadline)
        {
            images.BeginFrame();
            firstNotified |= firstView.Poll(images);
            secondNotified |= secondView.Poll(images);
            const auto firstPixels = firstView.Read("shared.png");
            const auto secondPixels = secondView.Read("shared.png");
            images.EndFrame();
            if(firstNotified && secondNotified && firstPixels.isNull() == !ready && secondPixels.isNull() == !ready &&
                (!ready || (firstPixels.pixelColor(0, 0) == QColor(55, 66, 77, 88) && firstPixels.constBits() == secondPixels.constBits())))
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return Check(false, ready ? "image recovery notifies both bound consumers" : "image loss notifies both bound consumers");
    };
    if(!Check(QFile::remove(imagePath), "remove shared image source") || !waitViews(false) ||
        !Check(pixels.save(imagePath), "restore shared image source") || !waitViews(true)) return false;
    const auto broken = images.RequestImage("broken.png");
    if(!WaitModel(broken, ModelLoader::Status::Failed) ||
        !Check(images.RequestImage("broken.png") == broken, "image failures retain retry backoff")) return false;
    images.Stop();

    const auto versionedPath = directory.filePath("versioned/model.obj");
    if(!Check(QDir().mkpath(QFileInfo(versionedPath).absolutePath()) && Save(versionedPath, "complete OBJ"),
        "versioned reader fixture")) return false;
    auto versionReader = CompletedModelReader::create();
    auto readOptions = vsg::Options::create();
    readOptions->add(versionReader);
    std::atomic_bool keepReading{false};
    const auto initial = ModelLoader::Read(versionedPath, readOptions, directory.path(), keepReading);
    if(!Check(initial && Save(versionedPath, "changed incomplete OBJ") &&
        !ModelLoader::Read(versionedPath, readOptions, directory.path(), keepReading) && versionReader->partial.load(),
        "VSG filename cache cannot bypass a source edit")) return false;

    // Hold the actual worker while filling its queue, then stop it while active.
    std::atomic_bool entered{false};
    ModelLoader bounded([&](const QString&, const std::atomic_bool& cancel) -> vsg::ref_ptr<vsg::Node> {
        entered = true;
        while(!cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return {};
    });
    bounded.BeginFrame();
    const auto active = bounded.Request(firstPath);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while(!entered.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if(!Check(entered.load(), "worker starts asynchronously")) return false;
    const auto cancelledImage = bounded.RequestImage(imagePath);
    int queued = cancelledImage ? 1 : 0;
    for(int i = 0; i < 40; ++i)
        if(bounded.Request(directory.filePath(QString::number(i) + ".obj"))) ++queued;
    if(!Check(queued == 32, "pending model queue is bounded")) return false;
    const auto stopStarted = std::chrono::steady_clock::now();
    bounded.Stop();
    return Check(cancelledImage && cancelledImage->status.load() == ModelLoader::Status::Cancelled &&
        active->cancel.load() && active->status.load() == ModelLoader::Status::Cancelled &&
        std::chrono::steady_clock::now() - stopStarted < std::chrono::seconds(1), "shutdown cancels and joins active IO");
}

bool CheckBindings()
{
    QTemporaryDir directory;
    if(!Check(directory.isValid(), "binding temporary directory")) return false;
    const auto path = directory.filePath("bound.obj");
    if(!Check(Save(path, "first"), "binding source fixture")) return false;
    {
        // Keep the next scheduled check far away, and expire this ready
        // ticket explicitly. This exercises the real check task without a
        // wall-clock race with another periodic deadline.
        std::atomic_bool releaseCheckReader{false};
        ModelLoader checks([&](const QString&, const std::atomic_bool& cancel) -> vsg::ref_ptr<vsg::Node> {
            while(!releaseCheckReader.load() && !cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if(cancel.load()) return {};
            return vsg::Group::create();
        }, {}, {}, std::chrono::hours(1));
        checks.BeginFrame();
        auto binding = checks.Bind(path, ModelLoader::Source::Direct, false);
        const auto ticket = binding->Get();
        if(!WaitModel(ticket, ModelLoader::Status::Loading)) return false;
        releaseCheckReader = true;
        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while(binding->State() != ModelLoader::Status::Ready && std::chrono::steady_clock::now() < readyDeadline)
        {
            checks.Poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if(!Check(binding->State() == ModelLoader::Status::Ready && MatchMetrics::Enabled(),
            "stable check fixture consumes its initial publication with request metrics enabled")) return false;
        const auto requests = MatchMetrics::counters.requests;
        ticket->nextCheck = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        if(!Check(checks.Request(path) == ticket && MatchMetrics::counters.requests == requests + 1 && ticket->checking,
            "expired stable version enters RequestResource once to enqueue its check")) return false;
        const auto checkDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while(!ticket->checkDone.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < checkDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if(!Check(ticket->checkDone.load(std::memory_order_acquire), "stable source check actually completes")) return false;
        // checkDone is stored before publication enqueue. Completion of a
        // later worker task proves that enqueue has also finished, so Poll
        // below cannot pass merely by racing the check's publication.
        const auto barrier = checks.Request(directory.filePath("check-barrier.obj"));
        if(!WaitModel(barrier, ModelLoader::Status::Ready)) return false;
        const auto beforePoll = MatchMetrics::counters.requests;
        checks.Poll();
        if(!Check(beforePoll == requests + 2 && MatchMetrics::counters.requests == beforePoll &&
            binding->Get() == ticket && binding->State() == ModelLoader::Status::Ready,
            "unchanged completed check does not reenter RequestResource through publication polling")) return false;
        checks.EndFrame();
    }
    std::atomic_int reads{0};
    std::atomic_bool gate{false};
    ModelLoader loader([&](const QString& source, const std::atomic_bool& cancel) -> vsg::ref_ptr<vsg::Node> {
        ++reads;
        while(!gate.load() && !cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if(cancel.load() || !QFileInfo::exists(source)) return {};
        return vsg::Group::create();
    }, {}, {}, std::chrono::milliseconds(20));
    const auto pump = [&](const auto& condition) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while(std::chrono::steady_clock::now() < deadline)
        {
            loader.BeginFrame();
            loader.EndFrame();
            if(condition()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return Check(false, "bound publication deadline");
    };
    loader.BeginFrame();
    unsigned notifications = 0;
    auto first = loader.Bind(path, ModelLoader::Source::Direct, false, [&] { ++notifications; });
    auto second = loader.Bind(path, ModelLoader::Source::Direct, false, [&] { ++notifications; });
    const auto old = first->Get();
    if(!Check(old == second->Get(), "two explicit bindings share one ticket") ||
        !WaitModel(old, ModelLoader::Status::Loading)) return false;
    first.reset();
    loader.EndFrame();
    if(!Check(!old->cancel.load(), "one remaining binding retains active IO without Request or Use")) return false;
    gate = true;
    if(!pump([&] { return second->State() == ModelLoader::Status::Ready; })) return false;
    const auto stableNotifications = notifications;
    for(int frame = 0; frame < 100; ++frame) { loader.BeginFrame(); loader.EndFrame(); }
    if(!Check(second->Get() == old && reads.load() == 1 && notifications == stableNotifications,
        "ready binding stays alive without per-frame requests or duplicate notifications")) return false;
    if(!Check(Save(path, "replacement with a different size"), "replace bound source") ||
        !pump([&] { return second->Get() != old && second->State() == ModelLoader::Status::Ready; }) ||
        !Check(old->model && second->Get()->model != old->model, "bound version replacement preserves immutable old result")) return false;

    const auto missingPath = directory.filePath("missing-bound.obj");
    auto missing = loader.Bind(missingPath, ModelLoader::Source::Direct, false);
    if(!pump([&] { return missing->State() == ModelLoader::Status::Failed; })) return false;
    const auto failed = missing->Get();
    loader.BeginFrame(); loader.EndFrame();
    if(!Check(missing->Get() == failed, "bound failures retain retry backoff") ||
        !pump([&] { return missing->Get() != failed && missing->State() == ModelLoader::Status::Failed; }) ||
        !Check(missing->Get()->completed - failed->completed >= std::chrono::seconds(2), "unchanged bound failure retries after two seconds")) return false;
    if(!Check(Save(missingPath, "restored"), "restore bound failure") ||
        !pump([&] { return missing->State() == ModelLoader::Status::Ready; })) return false;

    gate = false;
    auto cancelled = loader.Bind(directory.filePath("cancel.obj"), ModelLoader::Source::Direct, false);
    const auto abandoned = cancelled->Get();
    if(!WaitModel(abandoned, ModelLoader::Status::Loading)) return false;
    cancelled.reset();
    if(!WaitModel(abandoned, ModelLoader::Status::Cancelled)) return false;
    // The worker is blocked while all 32 queue slots are retained by bindings.
    const auto blockerPath = directory.filePath("blocker.obj");
    if(!Check(Save(blockerPath, "blocker"), "binding queue blocker fixture")) return false;
    auto blocker = loader.Bind(blockerPath, ModelLoader::Source::Direct, false);
    if(!WaitModel(blocker->Get(), ModelLoader::Status::Loading)) return false;
    std::vector<ModelLoader::Bound> queued;
    for(int index = 0; index < 33; ++index)
    {
        const auto queuedPath = directory.filePath(QString("queued-%1.obj").arg(index));
        if(!Check(Save(queuedPath, "queued"), "queued binding fixture")) return false;
        queued.push_back(loader.Bind(queuedPath, ModelLoader::Source::Direct, false));
    }
    if(!Check(!queued.back()->Get(), "full queue retains an explicit pending binding")) return false;
    gate = true;
    if(!pump([&] {
        for(const auto& binding : queued) if(binding->State() != ModelLoader::Status::Ready) return false;
        return true;
    })) return false;
    std::vector<ModelLoader::Ticket> cached;
    for(const auto& binding : queued) cached.push_back(binding->Get());
    queued.clear();
    loader.EndFrame();
    unsigned retained = 0;
    for(std::size_t index = 0; index < cached.size(); ++index)
        if(loader.Request(directory.filePath(QString("queued-%1.obj").arg(index))) == cached[index]) ++retained;
    if(!Check(retained == 32, "released bindings retain at most 32 idle publications")) return false;
    const auto stopped = second->Get();
    loader.Stop();
    return Check(!second->Connected(loader) && stopped->cancel.load(), "Stop detaches live bindings before their later destruction");
}

bool CheckConversion()
{
    struct Environment
    {
        bool set = qEnvironmentVariableIsSet("VMAP_OSGCONV");
        QByteArray value = qgetenv("VMAP_OSGCONV");
        ~Environment()
        {
            if(set) qputenv("VMAP_OSGCONV", value);
            else qunsetenv("VMAP_OSGCONV");
        }
    } environment;
    const QString realTool = QString::fromLocal8Bit(environment.value);
    QTemporaryDir directory;
    if(!Check(directory.isValid(), "conversion temporary directory")) return false;
    const QString root = directory.path();
    const QString bundled = directory.filePath("osgconv.exe");
    const QString tools = directory.filePath("tools/osgconv.exe");
    const QString external = directory.filePath("external tool/osgconv.exe");
    if(!Check(QDir().mkpath(QFileInfo(tools).absolutePath()) &&
        QDir().mkpath(QFileInfo(external).absolutePath()), "tool fixture directories")) return false;
    qunsetenv("VMAP_OSGCONV");
    if(!Check(ModelSupport::FindOsgConv(root).isEmpty(), "no tool without PATH fallback")) return false;
    const QString source = directory.filePath("source model.osgt");
    const QString dest = directory.filePath("output model.obj");
    if(!Check(Save(source, "unused") && !ModelSupport::ConvertModelWithOsgConv(source, dest, root) &&
        !QFileInfo::exists(dest), "conversion without tool fails without output")) return false;
    for(const QString& invalid : QStringList{"osgconv.exe", "tools/osgconv.exe", "C:osgconv.exe",
        directory.filePath("missing.exe"), root})
    {
        qputenv("VMAP_OSGCONV", invalid.toLocal8Bit());
        if(!Check(ModelSupport::FindOsgConv(root).isEmpty(), "reject relative, missing and directory tool paths")) return false;
    }
    // Empty executable fixtures test only discovery; they are never launched.
    for(const auto& fixture : {external, tools, bundled})
    {
        if(!Check(Save(fixture, {}) && QFile::setPermissions(fixture,
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner), "tool lookup fixture")) return false;
    }
#ifdef Q_OS_WIN
    {
        struct CurrentDirectory
        {
            QString previous = QDir::currentPath();
            ~CurrentDirectory() { QDir::setCurrent(previous); }
        } currentDirectory;
        const QString externalDirectory = QFileInfo(external).absolutePath();
        if(!Check(QDir::setCurrent(externalDirectory), "set drive-relative tool fixture directory")) return false;
        const QString driveRelative = externalDirectory.left(2) + "osgconv.exe";
        const QString emptyApplicationDirectory = directory.filePath("empty application");
        if(!Check(QDir().mkpath(emptyApplicationDirectory) && QFileInfo(driveRelative).isFile(),
            "drive-relative executable fixture actually exists")) return false;
        qputenv("VMAP_OSGCONV", driveRelative.toLocal8Bit());
        if(!Check(ModelSupport::FindOsgConv(emptyApplicationDirectory).isEmpty(),
            "reject existing drive-relative executable")) return false;
    }
#endif
    qputenv("VMAP_OSGCONV", external.toLocal8Bit());
    if(!Check(ModelSupport::FindOsgConv(root) == bundled, "application tool has highest priority")) return false;
    if(!Check(QFile::remove(bundled) && ModelSupport::FindOsgConv(root) == tools,
        "tools subdirectory precedes environment")) return false;
    if(!Check(QFile::remove(tools) && ModelSupport::FindOsgConv(root) == external,
        "absolute environment tool with spaces")) return false;

    // Run this executable as a controlled child, rather than relying on a real
    // converter or shell. It writes an incomplete OBJ before waiting to be killed.
    const QString stalledSource = directory.filePath("waiting.vmap-conversion-wait");
    if(!Check(Save(stalledSource, "fixture"), "conversion cancellation fixture")) return false;
    qputenv("VMAP_OSGCONV", QCoreApplication::applicationFilePath().toLocal8Bit());
    std::atomic_bool cancel{false};
    bool partialSeen = false;
    std::thread stop([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while(!QFileInfo::exists(dest) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        partialSeen = QFileInfo::exists(dest);
        cancel.store(true);
    });
    auto started = std::chrono::steady_clock::now();
    const bool cancelledConversion = ModelSupport::ConvertModelWithOsgConv(stalledSource, dest, root, &cancel);
    stop.join();
    if(!Check(partialSeen && !cancelledConversion && !QFileInfo::exists(dest) &&
        std::chrono::steady_clock::now() - started < std::chrono::seconds(2),
        "cancel conversion promptly and discard partial output")) return false;
    started = std::chrono::steady_clock::now();
    if(!Check(!ModelSupport::ConvertModelWithOsgConv(stalledSource, dest, root, nullptr, 100) &&
        !QFileInfo::exists(dest) && std::chrono::steady_clock::now() - started < std::chrono::seconds(2),
        "conversion timeout kills the child and discards partial output")) return false;

    const auto sharedSource = directory.filePath("success.vmap-conversion-success.osgt");
    if(!Check(Save(sharedSource, "fixture"), "shared conversion fixture")) return false;
    const auto sharedDest = ModelSupport::ConvertedModelPath(sharedSource, root);
    bool converted = false;
    std::thread writer([&] {
        converted = ModelSupport::ConvertModelWithOsgConv(sharedSource, sharedDest, root);
    });
    const auto writerDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while(!QFileInfo::exists(sharedDest) && std::chrono::steady_clock::now() < writerDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool writerActive = QFileInfo::exists(sharedDest);
    std::atomic_bool cancelWaiting{false};
    std::thread waiterCancellation([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        cancelWaiting.store(true);
    });
    const bool cancelledWaiter = ModelSupport::ConvertModelWithOsgConv(sharedSource, sharedDest, root, &cancelWaiting);
    waiterCancellation.join();
    auto reader = CompletedModelReader::create();
    auto options = vsg::Options::create();
    options->add(reader);
    std::atomic_bool keepReading{false};
    std::atomic_bool readFinished{false};
    vsg::ref_ptr<vsg::Node> complete;
    std::thread cacheReader([&] {
        complete = ModelLoader::Read(sharedSource, options, root, keepReading);
        readFinished.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const bool waitedForWriter = !readFinished.load();
    const bool releasedWriter = Save(sharedDest + ".release", "finish");
    cacheReader.join();
    writer.join();
    if(!Check(writerActive && waitedForWriter && releasedWriter && converted && !cancelledWaiter && complete && !reader->partial.load() &&
        QFileInfo::exists(sharedDest + ".ready"),
        "shared conversion publishes only complete cache and cancelled waiter preserves writer output")) return false;

    if(realTool.isEmpty())
    {
        std::cout << "ModelSupport: real osgconv conversion not requested (set VMAP_OSGCONV to enable)\n";
        return true;
    }
    qputenv("VMAP_OSGCONV", environment.value);
    if(!Check(!ModelSupport::FindOsgConv(root).isEmpty() &&
        ModelSupport::FindOsgConv(root) == QFileInfo(realTool).absoluteFilePath(),
        "explicit integration tool must be an absolute executable file")) return false;
    const QByteArray triangle = R"(#Ascii Scene
#Version 202
#Generator OpenSceneGraph 3.7.0
osg::Geode {
  UniqueID 1
  Drawables 1 {
    osg::Geometry {
      UniqueID 2
      PrimitiveSetList 1 {
        osg::DrawElementsUShort {
          UniqueID 3
          Mode TRIANGLES
          vector 3 { 0 1 2 }
        }
      }
      VertexArray TRUE {
        osg::Vec3Array {
          UniqueID 4
          Binding BIND_PER_VERTEX
          vector 3 {
            0 0 0
            1 0 0
            0 0 1
          }
        }
      }
    }
  }
}
)";
    if(!Check(Save(source, triangle) && ModelSupport::ConvertModelWithOsgConv(source, dest, root),
        "real osgconv converts temporary triangle using paths with spaces")) return false;
    QFile obj(dest);
    if(!Check(obj.open(QIODevice::ReadOnly), "open converted OBJ")) return false;
    QTextStream input(&obj);
    int vertices = 0, faces = 0;
    while(!input.atEnd())
    {
        const auto fields = input.readLine().simplified().split(' ');
        if(fields.front() == "v")
        {
            if(!Check(fields.size() >= 4, "OBJ vertex coordinates")) return false;
            for(int i = 1; i <= 3; ++i)
            {
                bool valid = false;
                const double value = fields[i].toDouble(&valid);
                if(!Check(valid && std::isfinite(value), "OBJ finite vertex coordinates")) return false;
            }
            ++vertices;
        }
        else if(fields.front() == "f")
        {
            if(!Check(fields.size() >= 4, "OBJ triangle face")) return false;
            for(int i = 1; i < fields.size(); ++i)
            {
                bool valid = false;
                const int index = fields[i].section('/', 0, 0).toInt(&valid);
                if(!Check(valid && index != 0 && std::abs(index) <= vertices, "OBJ face references valid vertices")) return false;
            }
            ++faces;
        }
    }
    if(!Check(vertices >= 3 && faces >= 1, "converted OBJ contains vertices and faces")) return false;
    std::cout << "ModelSupport: real osgconv OSGT -> OBJ conversion PASS (vertices="
        << vertices << ", faces=" << faces << ")\n";
    return true;
}

struct Inspect : vsg::Visitor
{
    vsg::ref_ptr<vsg::PbrMaterialValue> material;
    vsg::ref_ptr<vsg::DescriptorImage> image;
    vsg::ref_ptr<vsg::VertexIndexDraw> draw;
    void apply(vsg::Object& object) override { object.traverse(*this); }
    void apply(vsg::BindGraphicsPipeline&) override {} // No GPU pipeline is needed by these material checks.
    void apply(vsg::DescriptorBuffer& buffer) override
    {
        for(const auto& info : buffer.bufferInfoList)
            if(info && info->data && info->data->cast<vsg::PbrMaterialValue>()) material = info->data.cast<vsg::PbrMaterialValue>();
    }
    void apply(vsg::DescriptorImage& descriptor) override { image = &descriptor; }
    void apply(vsg::VertexIndexDraw& value) override { draw = &value; }
};

bool Same(const vsg::PbrMaterial& a, const vsg::PbrMaterial& b)
{
    return a.baseColorFactor == b.baseColorFactor && a.emissiveFactor == b.emissiveFactor &&
        a.diffuseFactor == b.diffuseFactor && a.specularFactor == b.specularFactor &&
        a.metallicFactor == b.metallicFactor && a.roughnessFactor == b.roughnessFactor &&
        a.alphaMask == b.alphaMask && a.alphaMaskCutoff == b.alphaMaskCutoff;
}
}

int main(int argc, char** argv)
{
    qputenv("VMAP_TEST_MATCH_BENCH", "1");
    QCoreApplication app(argc, argv);
    if(argc == 3 && QString::fromLocal8Bit(argv[1]).endsWith(".vmap-conversion-wait"))
    {
        Save(QString::fromLocal8Bit(argv[2]), "partial OBJ");
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }
    if(argc == 3 && QString::fromLocal8Bit(argv[1]).endsWith(".vmap-conversion-success.osgt"))
    {
        const auto output = QString::fromLocal8Bit(argv[2]);
        Save(output, "partial OBJ");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while(!QFileInfo::exists(output + ".release") && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return Save(output, "complete OBJ") ? 0 : 1;
    }
    if(!CheckConversion() || !CheckLoader() || !CheckBindings()) return 1;
    QTemporaryDir directory;
    if(!Check(directory.isValid(), "temporary directory")) return 1;
    auto reader = ModelSupport::SgiReader::create();
    for(bool rle : {false, true})
    {
        const QString path = directory.filePath(rle ? "rle.rgb" : "raw.rgb");
        if(!Check(Save(path, SgiFixture(rle)), "write SGI fixture")) return 1;
        auto data = reader->read(vsg::Path(path.toStdString())).cast<vsg::ubvec4Array2D>();
        if(!Check(data && data->properties.format == VK_FORMAT_R8G8B8A8_SRGB && data->properties.origin == vsg::TOP_LEFT,
            "SGI format and origin")) return 1;
        if(!Check((*data)(0,0) == vsg::ubvec4(10,20,30,40) && (*data)(1,0) == vsg::ubvec4(50,60,70,80) &&
            (*data)(0,1) == vsg::ubvec4(90,100,110,120) && (*data)(1,1) == vsg::ubvec4(130,140,150,160),
            "SGI raw/RLE RGBA and vertical orientation")) return 1;
    }
    auto bad = SgiFixture(true);
    U32(bad, 512, 10000);
    const QString badOffset = directory.filePath("bad-offset.rgb");
    if(!Check(Save(badOffset, bad) && !reader->read(vsg::Path(badOffset.toStdString())), "reject out-of-file RLE row")) return 1;
    bad = SgiFixture(true);
    bad[576] = static_cast<char>(0x83);
    const QString badRun = directory.filePath("bad-run.rgb");
    if(!Check(Save(badRun, bad) && !reader->read(vsg::Path(badRun.toStdString())), "reject overlong RLE run")) return 1;
    bad = SgiFixture(false);
    U16(bad, 6, 65535); U16(bad, 8, 65535);
    const QString badSize = directory.filePath("bad-size.rgb");
    if(!Check(Save(badSize, bad) && !reader->read(vsg::Path(badSize.toStdString())), "reject excessive pixel allocation")) return 1;

    auto options = vsg::Options::create();
    ModelSupport::ConfigureOptions(*options, directory.path());
    auto relocated = vsg::read_cast<vsg::Data>("E:/obsolete/location/raw.png", options);
    if(!Check(relocated && relocated->width() == 2, "historical PNG path resolves same-basename SGI")) return 1;
    auto replaced = SgiFixture(false);
    replaced[514] = 99;
    replaced.append('\0'); // A new file size gives a deterministic metadata version.
    const auto rawPath = directory.filePath("raw.rgb");
    const auto oldPixels = reader->read(vsg::Path(rawPath.toStdString()));
    if(!Check(Save(rawPath, replaced), "replace cached SGI")) return 1;
    auto newPixels = reader->read(vsg::Path(rawPath.toStdString())).cast<vsg::ubvec4Array2D>();
    if(!Check(newPixels && newPixels != oldPixels && (*newPixels)(0,0).r == 99,
        "SGI metadata version invalidates a cached texture")) return 1;

    auto material = vsg::PbrMaterialValue::create();
    auto& m = material->value();
    m.baseColorFactor = vsg::vec4(0.3f,0.6f,0.8f,0.4f);
    m.emissiveFactor = vsg::vec4(0.12f,0.24f,0.36f,1.0f);
    m.metallicFactor = 0.83f; m.roughnessFactor = 0.27f;
    m.alphaMask = 0.0f; m.alphaMaskCutoff = 0.37f;
    const auto original = m;
    auto texture = vsg::ubvec4Array2D::create(1,1);
    (*texture)(0,0) = vsg::ubvec4(13,27,41,255);
    auto image = vsg::DescriptorImage::create(vsg::Sampler::create(), texture, 0);
    auto descriptorLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
        {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
        {10,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}});
    auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{vsg::DescriptorSetLayout::create(), descriptorLayout},
        vsg::PushConstantRanges{});
    auto prototype = vsg::StateGroup::create();
    // These commands inherit Node::clone in this VSG release. They must remain
    // shared, valid StateCommands when only the model's container nodes are cloned.
    auto pipeline = vsg::GraphicsPipeline::create(layout, vsg::createPhysicsBasedRenderingShaderSet()->stages,
        vsg::GraphicsPipelineStates{});
    auto pipelineBinding = vsg::BindGraphicsPipeline::create(pipeline);
    auto viewBinding = vsg::BindViewDescriptorSets::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0);
    prototype->add(pipelineBinding);
    prototype->add(viewBinding);
    prototype->add(vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1,
        vsg::DescriptorSet::create(descriptorLayout, vsg::Descriptors{image, vsg::DescriptorBuffer::create(material,10)})));
    auto colors = vsg::vec4Array::create(1, vsg::vec4(0.2f,0.4f,0.6f,1.0f));
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({colors});
    draw->assignIndices(vsg::uintArray::create(3, 0));
    prototype->addChild(draw);
    auto a = ModelSupport::Instantiate(prototype);
    auto b = ModelSupport::Instantiate(prototype);
    if(!Check(a && b, "instantiate two model copies")) return 1;
    auto instanceStates = a.cast<vsg::Group>()->children.front().cast<vsg::StateGroup>();
    if(!Check(instanceStates && instanceStates != prototype && instanceStates->stateCommands.size() == 3 &&
        instanceStates->stateCommands[0] == pipelineBinding && instanceStates->stateCommands[1] == viewBinding &&
        instanceStates->stateCommands[2], "retain immutable no-clone pipeline/view commands without null entries")) return 1;
    // Exercise descriptor ownership independently of the real-GPU screenshot tests.
    vsg::DescriptorSetLayoutBindings bindings;
    for(uint32_t i=0; i<5; ++i)
        bindings.push_back({i,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr});
    bindings.push_back({5,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr});
    auto envLayout = vsg::DescriptorSetLayout::create(bindings);
    auto envA = vsg::DescriptorSet::create(envLayout, vsg::Descriptors{});
    auto envB = vsg::DescriptorSet::create(envLayout, vsg::Descriptors{});
    auto fallback = vsg::StateGroup::create();
    fallback->add(vsg::BindGraphicsPipeline::create(vsg::GraphicsPipeline::create(layout,
        vsg::createFlatShadedShaderSet()->stages, vsg::GraphicsPipelineStates{})));
    const auto unmodified = fallback->stateCommands;
    if(!Check(!ModelIbl::Bind(*fallback, envA) && fallback->stateCommands == unmodified &&
        !ModelIbl::Bind(*a, vsg::DescriptorSet::create(descriptorLayout, vsg::Descriptors{})) &&
        instanceStates->stateCommands[0] == pipelineBinding, "non-PBR shader or incorrect environment layout keeps original pipeline")) return 1;
    const auto hasEnvironment = [](vsg::StateGroup& group, const vsg::DescriptorSet* expected)
    {
        if(group.stateCommands.size() != 4) return false;
        auto command = group.stateCommands[3].cast<vsg::BindDescriptorSet>();
        auto graphics = group.stateCommands[0].cast<vsg::BindGraphicsPipeline>();
        return command && command->firstSet == 2 && command->descriptorSet.get() == expected &&
            graphics && graphics->pipeline && graphics->pipeline->layout == command->layout;
    };
    auto otherStates = b.cast<vsg::Group>()->children.front().cast<vsg::StateGroup>();
    if(!Check(ModelIbl::Bind(*a, envA) && ModelIbl::Bind(*a, envA) && ModelIbl::Bind(*b, envB) &&
        hasEnvironment(*instanceStates, envA) && hasEnvironment(*otherStates, envB) &&
        prototype->stateCommands.size() == 3 && pipeline->layout == layout && layout->setLayouts.size() == 2,
        "binding twice is idempotent and two views keep separate environment descriptors")) return 1;
    const auto originalInstancePipeline = instanceStates->stateCommands[0];
    const auto otherInstancePipeline = otherStates->stateCommands[0];
    std::unordered_map<const vsg::GraphicsPipeline*, vsg::ref_ptr<vsg::GraphicsPipeline>> onTopVariants;
    const auto onTopPipeline = [](const vsg::GraphicsPipeline* source) {
        return vsg::GraphicsPipeline::create(source->layout, source->stages, source->pipelineStates, source->subpass);
    };
    if(!Check(MapRendererDetail::ApplyAlwaysOnTopCommands(*instanceStates, true, onTopVariants, onTopPipeline) &&
        instanceStates->stateCommands[0] != originalInstancePipeline && hasEnvironment(*instanceStates, envA),
        "enable on-top pipeline on the real PBR instance before tint")) return 1;
    ModelSupport::Tint(*a, {1.0f,0.2f,0.3f,0.1f}, true);
    if(!Check(MapRendererDetail::ApplyAlwaysOnTopCommands(*instanceStates, false, onTopVariants, onTopPipeline) &&
        instanceStates->stateCommands[0] == originalInstancePipeline && otherStates->stateCommands[0] == otherInstancePipeline &&
        hasEnvironment(*instanceStates, envA) && hasEnvironment(*otherStates, envB),
        "disable on-top after tint restores only the pipeline and retains both IBL bindings")) return 1;
    Inspect first, second;
    a->accept(first); b->accept(second);
    if(!Check(first.material && second.material && first.material != material && second.material == material && Same(m,original),
        "tint never mutates prototype or other instance")) return 1;
    const auto& tinted = first.material->value();
    if(!Check(tinted.metallicFactor == original.metallicFactor && tinted.roughnessFactor == original.roughnessFactor &&
        tinted.baseColorFactor.a == original.baseColorFactor.a && tinted.alphaMask == original.alphaMask &&
        tinted.alphaMaskCutoff == original.alphaMaskCutoff && tinted.emissiveFactor.r > original.emissiveFactor.r &&
        first.image == image && first.draw == draw && draw->indices->data->cast<vsg::uintArray>() &&
        (*colors)[0] == vsg::vec4(0.2f,0.4f,0.6f,1.0f), "retain PBR properties, textures, colors and shared index type")) return 1;
    ModelSupport::Tint(*a, {0.1f,0.2f,1.0f,1.0f}, true);
    Inspect retinted;
    a->accept(retinted);
    if(!Check(std::abs(retinted.material->value().emissiveFactor.r - (original.emissiveFactor.r + 0.065f)) < 1.0e-6f,
        "retint derives from original emission without accumulation")) return 1;
    ModelSupport::Tint(*b, {0.2f,1.0f,0.3f,1.0f}, true);
    auto wrapper = vsg::Group::create();
    wrapper->addChild(a);
    if(!Check(MapRendererDetail::ApplyAlwaysOnTopCommands(*instanceStates, true, onTopVariants, onTopPipeline) &&
        instanceStates->stateCommands[0] != originalInstancePipeline,
        "enable on-top again before restoring the tinted PBR instance")) return 1;
    if(!Check(ModelSupport::Restore(wrapper), "restore through enclosing location-like group")) return 1;
    if(!Check(MapRendererDetail::ApplyAlwaysOnTopCommands(*instanceStates, false, onTopVariants, onTopPipeline) &&
        instanceStates->stateCommands[0] == originalInstancePipeline && otherStates->stateCommands[0] == otherInstancePipeline &&
        hasEnvironment(*instanceStates, envA) && hasEnvironment(*otherStates, envB),
        "disable on-top after material restoration recovers the pipeline without reviving tinted descriptors")) return 1;
    Inspect restored, stillTinted;
    a->accept(restored); b->accept(stillTinted);
    if(!Check(restored.material == material && Same(restored.material->value(),original) && Same(m,original) &&
        stillTinted.material != material, "restore one instance exactly while another stays highlighted")) return 1;
    ModelSupport::Restore(b);
    Inspect final;
    b->accept(final);
    if(!Check(final.material == material && Same(final.material->value(),original), "restore second original PBR material")) return 1;
    if(!Check(hasEnvironment(*instanceStates, envA) && hasEnvironment(*otherStates, envB),
        "tint and restore preserve each view's environment")) return 1;
    std::cout << "ModelSupport: SGI raw/RLE, bounds, path relocation, IBL isolation/fallback, instance tint/restore PASS\n";
    return 0;
}
