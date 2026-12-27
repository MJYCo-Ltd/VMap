#ifndef VMAP_MAPRENDERER_TEXT_H
#define VMAP_MAPRENDERER_TEXT_H

#include "MapRendererInternal.h"
#include "MatchMetrics.h"

// Only the worker touches fonts and QPainter. Cache entries and VSG objects belong
// to the rendering thread; publishing a completed image does not retain any node.
class MapRendererDetail::HudRenderer::TextCache
{
public:
    enum Consumer { Hud = 1, Labels = 2 };

    ~TextCache()
    {
        {
            std::lock_guard lock(m_mutex);
            m_stopping = true;
            m_queue.clear();
        }
        m_wake.notify_one();
        if(m_worker.joinable())
        {
            m_worker.join();
        }
    }

    static std::string Key(const std::string& text, int fontSize, const SceneColor& color, float outline, bool centered)
    {
        return Key(text, std::max(12, fontSize), TextColor(color), outline, centered);
    }

    void Release(Consumer consumer)
    {
        if((m_consumers & consumer) == 0) return;
        m_consumers &= ~consumer;
        m_trimNeeded = true;
        for(auto& [key, entry] : m_entries)
        {
            entry.consumers &= ~consumer;
        }
    }

    int Poll()
    {
        if(!m_completed.exchange(false, std::memory_order_acq_rel)) return 0;
        int changed = 0;
        for(auto& [key, entry] : m_entries)
        {
            if(!entry.observed && entry.job->done.load(std::memory_order_acquire))
            {
                entry.observed = true;
                entry.bytes = entry.job->image.sizeInBytes();
                changed |= entry.consumers;
                m_trimNeeded = true;
            }
        }
        return changed;
    }

    bool Add(vsg::Group* parent, const std::string& text, int fontSize, const SceneColor& color,
             float outline, float x, float y, float z, Consumer consumer)
    {
        if(!parent || text.empty())
        {
            return false;
        }
        const int size = std::max(12, fontSize);
        const QRgb rgba = TextColor(color);
        const bool centered = consumer == Labels;
        const auto key = Key(text, size, rgba, outline, centered);
        auto found = m_entries.find(key);
        if(found == m_entries.end())
        {
            auto job = std::make_shared<Job>();
            job->text = text;
            job->size = size;
            job->rgba = rgba;
            job->outline = outline;
            job->centered = centered;
            found = m_entries.emplace(key, Entry{job}).first;
            found->second.used = ++m_clock;
            {
                std::lock_guard lock(m_mutex);
                std::erase_if(m_queue, [](const auto& pending) { return pending.expired(); });
                m_queue.emplace_back(job);
                if(!m_worker.joinable())
                {
                    m_worker = std::thread([this] { Run(); });
                }
            }
            m_wake.notify_one();
        }
        auto& entry = found->second;
        entry.consumers |= consumer;
        m_consumers |= consumer;
        entry.used = ++m_clock;
        if(!entry.observed || (entry.job->image.isNull() && !entry.texture))
        {
            return false;
        }
        if(!entry.texture)
        {
            entry.width = entry.job->image.width();
            entry.height = entry.job->image.height();
            entry.texture = MapRendererDetail::CreateRgbaTexture(entry.job->image);
            entry.job->image = {};
        }
        // Label instances place this immutable local quad with a transform.
        // Idle quads share their texture entry's existing eviction budget.
        if(consumer == Labels && entry.labelQuad)
        {
            parent->addChild(entry.labelQuad);
            return false;
        }
        auto builder = vsg::Builder::create();
        vsg::StateInfo state;
        state.lighting = false;
        state.blending = true;
        state.two_sided = true;
        state.image = entry.texture;
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(x + (consumer == Labels ? 0.0f : entry.width * 0.5f), y + entry.height * 0.5f, z);
        geom.dx = vsg::vec3(static_cast<float>(entry.width), 0.0f, 0.0f);
        geom.dy = vsg::vec3(0.0f, static_cast<float>(entry.height), 0.0f);
        geom.color = vsg::vec4(1.0f, 1.0f, 1.0f, 1.0f);
        if(auto quad = builder->createQuad(geom, state))
        {
            if(consumer == Labels && MatchMetrics::Enabled()) ++MatchMetrics::counters.labels;
            if(consumer == Labels) entry.labelQuad = quad;
            parent->addChild(quad);
            return true;
        }
        return false;
    }

    void Trim()
    {
        if(!m_trimNeeded) return;
        m_trimNeeded = false;
        // Visible consumers own their textures, even when a large scene exceeds
        // the reuse budget. Only idle entries count against this bounded cache.
        std::size_t idleCount = 0;
        qsizetype idleBytes = 0;
        for(const auto& [key, entry] : m_entries)
        {
            if(entry.consumers == 0)
            {
                ++idleCount;
                idleBytes += entry.bytes;
            }
        }
        while(idleCount > 512 || idleBytes > 32 * 1024 * 1024)
        {
            auto oldest = m_entries.end();
            for(auto it = m_entries.begin(); it != m_entries.end(); ++it)
            {
                if(it->second.consumers == 0 && (oldest == m_entries.end() || it->second.used < oldest->second.used))
                {
                    oldest = it;
                }
            }
            idleBytes -= oldest->second.bytes;
            --idleCount;
            m_entries.erase(oldest);
        }
    }

private:
    static QRgb TextColor(const SceneColor& color)
    {
        return QColor::fromRgbF(std::clamp(color.fR, 0.0f, 1.0f), std::clamp(color.fG, 0.0f, 1.0f),
                                std::clamp(color.fB, 0.0f, 1.0f), std::clamp(color.fA, 0.0f, 1.0f)).rgba();
    }

    static std::string Key(const std::string& text, int size, QRgb rgba, float outline, bool centered)
    {
        std::string key;
        key.append(reinterpret_cast<const char*>(&size), sizeof(size));
        key.append(reinterpret_cast<const char*>(&rgba), sizeof(rgba));
        key.append(reinterpret_cast<const char*>(&outline), sizeof(outline));
        key += centered ? '1' : '0';
        key += text;
        return key;
    }

    struct Job
    {
        std::string text;
        int size{};
        QRgb rgba{};
        float outline{};
        bool centered{false};
        QImage image;
        std::atomic_bool done{false};
    };
    struct Entry
    {
        std::shared_ptr<Job> job;
        vsg::ref_ptr<vsg::Data> texture;
        vsg::ref_ptr<vsg::Node> labelQuad;
        std::uint64_t used{};
        qsizetype bytes{};
        int width{};
        int height{};
        int consumers{};
        bool observed{false};
    };

    static QImage Rasterize(const Job& job)
    {
        // Bound individual allocations, including pathological input, and remember
        // failures in the same cache so an unchanged request is not retried.
        if(job.size > 4096 || job.text.size() > 65536)
        {
            return {};
        }
        QFont font(QStringLiteral("Microsoft YaHei"));
        font.setPixelSize(job.size);
        const QFontMetricsF metrics(font);
        QString text = QString::fromUtf8(job.text.data(), static_cast<qsizetype>(job.text.size()));
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
        text.replace(QLatin1Char('\t'), QStringLiteral("    "));
        const auto lines = text.split(QLatin1Char('\n'));
        QPainterPath path;
        qreal width = 0.0;
        for(const auto& line : lines)
        {
            width = std::max(width, metrics.horizontalAdvance(line));
        }
        qreal baseline = metrics.ascent();
        for(const auto& line : lines)
        {
            const qreal x = job.centered ? (width - metrics.horizontalAdvance(line)) * 0.5 : 0.0;
            path.addText(QPointF(x, baseline), font, line);
            baseline += metrics.lineSpacing();
        }
        if(path.isEmpty())
        {
            return {};
        }
        const qreal stroke = std::max(1.0, static_cast<double>(job.size) * job.outline);
        const qreal padding = std::ceil(stroke * 0.5) + 1.0;
        const QRectF logical(0.0, 0.0, width, metrics.height() + (lines.size() - 1) * metrics.lineSpacing());
        const QRect bounds = logical.united(path.boundingRect()).adjusted(-padding, -padding, padding, padding).toAlignedRect();
        if(bounds.width() <= 0 || bounds.height() <= 0 || bounds.width() > 8192 || bounds.height() > 8192 ||
           static_cast<std::int64_t>(bounds.width()) * bounds.height() > 4 * 1024 * 1024)
        {
            return {};
        }
        QImage image(bounds.size(), QImage::Format_RGBA8888);
        if(image.isNull())
        {
            return {};
        }
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.translate(-bounds.left(), -bounds.top());
        painter.strokePath(path, QPen(Qt::black, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.fillPath(path, QColor::fromRgba(job.rgba));
        painter.end();
        return image;
    }

    void Run()
    {
        for(;;)
        {
            std::shared_ptr<Job> job;
            {
                std::unique_lock lock(m_mutex);
                m_wake.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
                if(m_stopping)
                {
                    return;
                }
                job = m_queue.front().lock();
                m_queue.pop_front();
            }
            if(job)
            {
                job->image = Rasterize(*job);
                job->done.store(true, std::memory_order_release);
                m_completed.store(true, std::memory_order_release);
            }
        }
    }

    std::unordered_map<std::string, Entry> m_entries;
    std::uint64_t m_clock{};
    int m_consumers{};
    bool m_trimNeeded{false};
    std::atomic_bool m_completed{false};
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::weak_ptr<Job>> m_queue;
    std::thread m_worker;
    bool m_stopping{false};
};

#endif
