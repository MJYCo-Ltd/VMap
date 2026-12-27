#pragma once

#include <vsg/all.h>
#include <QString>
#include <QImage>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// One CPU reader per renderer. Tickets contain no scene/business pointers.
// Completed prototypes are immutable; only the render thread instantiates them.
class ModelLoader final
{
public:
    enum class Status { Queued, Loading, Ready, Failed, Cancelled };
    enum class Source { Direct, Data, ExistingThenData, SearchPaths, Mosaic, Tileset };
    struct Job
    {
        QString requested;
        QString path;
        Source source{Source::Direct};
        bool imageRequest{false};
        std::string identity;
        std::atomic<Status> status{Status::Queued};
        std::atomic_bool cancel{false};
        vsg::ref_ptr<vsg::Node> model;
        QImage image;
        bool manifestValidated{false}; // immutable after terminal status publication
        bool checking{false}; // render thread only
        std::atomic_bool checkDone{false};
        std::chrono::steady_clock::time_point nextCheck;
        std::chrono::steady_clock::time_point completed;
        std::uint64_t used{}; // render thread only
        std::string cacheKey;
        unsigned bindings{}; // render thread only
        Status publication{Status::Queued}; // last render-thread notification
        bool scheduled{};
        std::chrono::steady_clock::time_point due;
    };
    using Ticket = std::shared_ptr<Job>;
    using Reader = std::function<vsg::ref_ptr<vsg::Node>(const QString&, const std::atomic_bool&)>;

    explicit ModelLoader(Reader reader, QString dataRoot = {}, vsg::Paths searchPaths = {},
        std::chrono::milliseconds checkInterval = std::chrono::seconds(2));
    ~ModelLoader();
    void BeginFrame();
    Ticket Request(const QString& path, Source source = Source::Direct, bool refresh = false);
    Ticket RequestImage(const QString& path, Source source = Source::Data);
    void Use(const Ticket& ticket) { if(ticket) ticket->used = m_frame; }
    class Binding
    {
    public:
        ~Binding();
        const Ticket& Get() const { return ticket; }
        Status State() const { return status; }
        bool Connected(const ModelLoader& loader) const
        {
            const auto live = owner.lock();
            return live && *live == &loader;
        }
    private:
        friend class ModelLoader;
        std::weak_ptr<ModelLoader*> owner;
        std::uint64_t id{};
        std::string key;
        QString path;
        Source source{Source::Direct};
        bool image{};
        Ticket ticket;
        Status status{Status::Queued};
        std::function<void()> changed;
    };
    using Bound = std::shared_ptr<Binding>;
    Bound Bind(const QString& path, Source source, bool image, std::function<void()> changed = {});
    // Render-thread publications and due checks; ready bindings need no heartbeat.
    void Poll();
    // Consumer bindings observe publications; decoding and retry state stays here.
    class Images
    {
    public:
        bool Poll(ModelLoader& loader);
        QImage Read(const std::string& path);
        void Clear() { m_entries.clear(); m_dirty = false; }
    private:
        struct Entry { Bound binding; };
        ModelLoader* m_loader{};
        bool m_dirty{};
        std::unordered_map<std::string, Entry> m_entries;
    };
    void EndFrame();
    void Stop();

    // IO implementation is independent of any renderer's mutable options/shaders.
    static vsg::ref_ptr<vsg::Node> Read(const QString& path, vsg::ref_ptr<vsg::Options> options,
        const QString& executableDirectory, const std::atomic_bool& cancel);

private:
    Ticket RequestResource(const QString& path, Source source, bool image, bool refresh, bool bound = false, std::string* cachedKey = nullptr);
    void Update(Binding& binding);
    void Adopt(Binding& binding, const Ticket& ticket);
    void Refresh(const Ticket& ticket);
    void Unbind(Binding& binding);
    void Schedule(const Ticket& ticket);
    void Release(const Ticket& ticket);
    QString Resolve(const Job& job) const;
    static QString Identity(const Job& job, const QString& path);
    void Run();
    Reader m_reader;
    QString m_dataRoot;
    QString m_workingDirectory;
    vsg::Paths m_searchPaths;
    std::chrono::milliseconds m_checkInterval;
    std::unordered_map<std::string, Ticket> m_entries;
    std::unordered_set<Ticket> m_unbound;
    std::shared_ptr<ModelLoader*> m_lifetime{std::make_shared<ModelLoader*>(this)};
    std::unordered_map<std::uint64_t, Binding*> m_bindings;
    std::unordered_map<Job*, std::unordered_set<std::uint64_t>> m_watchers;
    std::map<std::pair<std::chrono::steady_clock::time_point, Job*>, Ticket> m_due;
    std::unordered_set<std::uint64_t> m_pending;
    std::uint64_t m_bindingRevision{};
    std::uint64_t m_frame{};
    std::uint64_t m_refreshRevision{};
    std::mutex m_mutex;
    std::condition_variable m_wake;
    struct Task { Ticket job; bool check; };
    std::deque<Task> m_queue;
    std::vector<Ticket> m_publications;
    std::thread m_worker;
    bool m_stopping{false};
};
