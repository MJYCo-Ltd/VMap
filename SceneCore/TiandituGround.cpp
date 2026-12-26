#include "TiandituGround.h"
#include "TerrainMath.h"
#include "SceneConstants.h"
#include "TiandituTiles.h"
#include "TerrainViewMath.h"
#include <QPainter>
#include <QHashFunctions>
#include <QtEndian>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
constexpr double kPi = TerrainViewMath::Pi;
using TerrainViewMath::MercatorY;
using TerrainMath::Wrap;
double TileOffset(double longitude, int level, int origin)
{
    const int count = 1 << level;
    return TerrainMath::Wrap((longitude + 180.0) / 360.0 * count - origin, double(count));
}
}

std::pair<int, int> TiandituGround::Levels(double clearanceMeters, double latitude,
    double verticalFovRadians, int viewportHeight, int previousImage, int previousTerrain)
{
    if(!std::isfinite(clearanceMeters) || !std::isfinite(latitude) || !std::isfinite(verticalFovRadians))
        return {12, 8};
    const double metresPerPixel = 2.0 * std::max(1.0, clearanceMeters)
        * std::tan(std::clamp(verticalFovRadians, 0.1, 2.8) * 0.5) / std::max(1, viewportHeight);
    const double image = std::log2(40075016.6856 * std::max(0.087, std::cos(latitude * kPi / 180.0))
        / (256.0 * metresPerPixel));
    const auto select = [](double value, int maximum, int previous)
    {
        value = std::clamp(value, 1.0, double(maximum));
        // Require a substantial change of scale before replacing in-flight work.
        if(previous >= 1 && previous <= maximum && std::abs(value - previous) < 0.85) return previous;
        return std::clamp(int(std::floor(value + 0.5)), 1, maximum);
    };
    return {select(image, TiandituTiles::MaximumImageLevel, previousImage), select(image - 4.0, 12, previousTerrain)};
}

std::shared_ptr<TiandituGround> TiandituGround::Request(const std::shared_ptr<TiandituTiles>& tiles,
    double longitude, double latitude, bool imagery, int imageLevel, int terrainLevel)
{
    const int coarse = imageLevel >= 14 || terrainLevel >= 10 ? std::max(1, imageLevel - 3) : 0;
    return Request(tiles, longitude, latitude, imagery, imageLevel, terrainLevel,
        {longitude, latitude, longitude, latitude, coarse});
}

std::shared_ptr<TiandituGround> TiandituGround::Request(const std::shared_ptr<TiandituTiles>& tiles,
    double longitude, double latitude, bool imagery, int imageLevel, int terrainLevel,
    const TiandituView& view, const std::shared_ptr<TiandituGround>& displayedTerrain,
    const std::shared_ptr<TiandituGround>& requestedTerrain)
{
    auto patch = std::shared_ptr<TiandituGround>(new TiandituGround);
    patch->m_tiles = tiles;
    patch->m_longitude = std::remainder(longitude, 360.0);
    patch->m_latitude = latitude;
    patch->m_imageLevel = std::clamp(imageLevel, 1, TiandituTiles::MaximumImageLevel);
    patch->m_terrainLevel = std::clamp(terrainLevel, 1, 12);
    patch->m_imagery = imagery;
    patch->m_view = view;
    patch->m_view.fineLon = std::remainder(view.fineLon, 360.0);
    patch->m_view.coarseLon = std::remainder(view.coarseLon, 360.0);
    patch->m_view.coarseLevel = view.coarseLevel > 0 ? std::clamp(view.coarseLevel, 1, patch->m_imageLevel) : 0;
    patch->m_view.overviewTerrainLevel = view.overviewTerrainLevel > 0
        ? std::clamp(view.overviewTerrainLevel, 1, patch->m_terrainLevel) : 0;
    // Broad mid/high-altitude footprints do not need a second request batch.
    // Near the ground, separate small atlases retain a wide horizon cheaply.
    patch->m_coarse = patch->m_view.overviewTerrainLevel || patch->m_imageLevel >= 14 || patch->m_terrainLevel >= 10;
    const int layers = patch->m_coarse ? 2 : 1;
    patch->m_pending = layers * 9;
    if(imagery)
        for(int layer = 0; layer < ImageLayerCount; ++layer)
            if(patch->ImageLevel(layer)) patch->m_pending += ImageSide(layer) * ImageSide(layer);
    struct Request { bool terrain; int index, level, x, y, priority; };
    std::vector<Request> requests;
    for(int layer = 0; layer < layers; ++layer)
    {
        const int terrain = layer && patch->m_view.overviewTerrainLevel ? patch->m_view.overviewTerrainLevel
            : std::max(1, patch->m_terrainLevel - layer * 2);
        const int terrainTiles = 1 << terrain;
        const double terrainLon = layer && patch->m_view.overviewTerrainLevel ? patch->m_view.coarseLon : patch->m_longitude;
        const double terrainLat = layer && patch->m_view.overviewTerrainLevel ? patch->m_view.coarseLat : latitude;
        patch->m_terrainX[layer] = int(std::floor((terrainLon + 180.0) / 360.0 * terrainTiles)) - 1;
        patch->m_terrainY[layer] = int(std::floor((90.0 - terrainLat) / 360.0 * terrainTiles)) - 1;
        for(int y = 0; y < 3; ++y)
            for(int x = 0; x < 3; ++x)
                requests.push_back({true, layer * 9 + y * 3 + x, terrain,
                    Wrap(patch->m_terrainX[layer] + x, terrainTiles), patch->m_terrainY[layer] + y,
                    x == 1 && y == 1 ? (layer ? 5 : -100)
                        : -10 + layer * 2 + (x - 1) * (x - 1) + (y - 1) * (y - 1)});
    }
    if(imagery)
        for(int layer = 0; layer < ImageLayerCount; ++layer)
        {
            const int image = patch->ImageLevel(layer);
            if(!image) continue;
            const int imageTiles = 1 << image;
            const int imageSide = ImageSide(layer);
            const int imageOffset = ImageOffset(layer);
            const double imageX = ((layer == 1 ? patch->m_view.coarseLon : patch->m_view.fineLon) + 180.0) / 360.0 * imageTiles;
            const double imageY = MercatorY(layer == 1 ? view.coarseLat : view.fineLat) * imageTiles;
            patch->m_imageX[layer] = int(std::floor(imageX + 0.5)) - imageSide / 2;
            patch->m_imageY[layer] = int(std::floor(imageY + 0.5)) - imageSide / 2;
            for(int y = 0; y < imageSide; ++y)
                for(int x = 0; x < imageSide; ++x)
                {
                    const int dx = patch->m_imageX[layer] + x - int(std::floor(imageX));
                    const int dy = patch->m_imageY[layer] + y - int(std::floor(imageY));
                    requests.push_back({false, imageOffset + y * imageSide + x, image,
                        Wrap(patch->m_imageX[layer] + x, imageTiles), patch->m_imageY[layer] + y,
                        (layer == 2 ? 2 : layer * 3) + dx * dx + dy * dy});
                }
        }
    // A view changes imagery independently of its eye terrain. Reuse real
    // height tiles by identity across both terrain partitions, before any new
    // callback can publish. A partial new batch must not erase an already
    // complete neighbouring surface and change the next frame's focus rays.
    for(const auto& source : {displayedTerrain, requestedTerrain})
    {
        if(!source || (!source->m_snapshotData && !source->Ready())) continue;
        for(const auto& request : requests)
        {
            if(!request.terrain) continue;
            for(int layer=0;layer<(source->m_coarse?2:1);++layer)
            {
                const int level=layer && source->m_view.overviewTerrainLevel?source->m_view.overviewTerrainLevel
                    : std::max(1,source->m_terrainLevel-layer*2);
                if(level!=request.level) continue;
                const int x=Wrap(request.x-source->m_terrainX[layer],1<<level),y=request.y-source->m_terrainY[layer];
                if(x>=3 || y<0 || y>=3) continue;
                const int index=layer*9+y*3+x;
                if(source->m_heightLevels[index]<=patch->m_heightLevels[request.index]) continue;
                if(!patch->m_heightLevels[request.index]) ++patch->m_terrainCount;
                patch->m_heights[request.index]=source->m_heights[index];
                patch->m_heightLevels[request.index]=source->m_heightLevels[index];
            }
        }
    }
    const auto critical=[](const Request& request)
    {
        return request.terrain ? request.index == 4 || request.index == 13 : request.priority == 0;
    };
    // The worker can drain while this loop is still enqueuing. Submit all
    // three centres before any ordinary terrain/image ring reaches it.
    std::stable_sort(requests.begin(), requests.end(), [&](const auto& a, const auto& b)
    {
        if(critical(a)!=critical(b)) return critical(a);
        return a.priority<b.priority;
    });
    for(const auto& request : requests)
        patch->RequestTile(request.terrain, request.index, request.level, request.x, request.y,
            critical(request) ? TiandituTiles::Priority::Critical : TiandituTiles::Priority::Foreground);
    return patch;
}

void TiandituGround::RequestTile(bool terrain, int index, int level, int x, int y, TiandituTiles::Priority priority)
{
    const auto tiles = m_tiles.lock();
    if(!tiles) { Complete(terrain, index, 0, {}); return; }
    const std::weak_ptr<TiandituGround> weak = shared_from_this();
    tiles->Request(terrain, level, x, y,
        [weak, terrain, index, level, x, y, priority](QByteArray bytes)
        {
            if(auto current = weak.lock())
            {
                // Rows outside the projection must not become valid parent rows.
                const int rows = (1 << level) / (terrain ? 2 : 1);
                if(bytes.isEmpty() && level > 1 && y >= 0 && y < rows)
                    current->RequestTile(terrain, index, level - 1, x / 2, y / 2, priority);
                else
                {
                    const int source = bytes.isEmpty() ? 0 : level;
                    current->Complete(terrain, index, source, std::move(bytes));
                }
            }
        }, [weak] { return weak.expired(); }, priority);
}

void TiandituGround::Complete(bool terrain, int index, int level, QByteArray bytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if(terrain)
    {
        if(bytes.size() == 150 * 150 * 2 && level >= m_heightLevels[index])
        {
            if(!m_heightLevels[index]) ++m_terrainCount;
            m_changedTerrain |= m_heightLevels[index]!=level || m_heights[index]!=bytes;
            m_heights[index] = std::move(bytes);
            m_heightLevels[index] = level;
        }
    }
    else
    {
        QImage decoded = QImage::fromData(bytes);
        if(decoded.size() == QSize(256, 256))
        {
            const int layer = ImageLayer(index);
            const int local = index - ImageOffset(layer);
            const int side = ImageSide(layer);
            const int requested = ImageLevel(layer);
            const int factor = 1 << (requested - level);
            const int column = Wrap(m_imageX[layer] + local % side, 1 << requested);
            const int row = m_imageY[layer] + local / side;
            // An ancestor contributes only its true child subrectangle. Its
            // source resolution is retained separately from the requested LOD.
            QImage child(256, 256, QImage::Format_RGBA8888);
            child.fill(Qt::transparent);
            QPainter painter(&child);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(QRectF(0, 0, 256, 256), decoded,
                QRectF((column % factor) * 256.0 / factor, (row % factor) * 256.0 / factor,
                       256.0 / factor, 256.0 / factor));
            painter.end();
            m_images[index] = std::move(child);
            m_imageLevels[index] = level;
            ++m_imageryCount;
        }
    }
    --m_pending;
    ++m_completed;
    // Coalesce a hot-cache batch into one version. With a cold cache, bounded
    // milestones publish useful centre/outer coverage without awaiting the
    // slowest tile (or uploading a new atlas for every callback).
    constexpr int milestones[] = {1, 4, 12, 24, 40, 56};
    for(unsigned i = 0; i < std::size(milestones); ++i)
        if(m_completed >= milestones[i]) m_publishMilestones |= 1u << i;
    if(terrain && index == 4) m_publishMilestones |= 1u << 6;
    if(terrain && index == 13) m_publishMilestones |= 1u << 11;
    if(m_completed >= 72) m_publishMilestones |= 1u << 10;
    if(!terrain)
    {
        const int layer = ImageLayer(index);
        const int imageLevel = ImageLevel(layer);
        const int side = ImageSide(layer);
        const double lon = layer == 1 ? m_view.coarseLon : m_view.fineLon;
        const double lat = layer == 1 ? m_view.coarseLat : m_view.fineLat;
        const int x = int(TileOffset(lon, imageLevel, m_imageX[layer]));
        const int y = int(MercatorY(lat) * (1 << imageLevel) - m_imageY[layer]);
        if(index == ImageOffset(layer) + y * side + x)
            m_publishMilestones |= 1u << (7 + layer);
    }
    // A newly resolved centre (including a real parent fallback) is useful
    // immediately. It may replace a scheduled outer-ring publication, whose
    // ticket then expires. Other arrivals retain the bounded coalescing window.
    constexpr unsigned centres = (1u << 6) | (1u << 7) | (1u << 11);
    const bool centre = ((m_publishMilestones ^ m_publishedMilestones) & centres) != 0;
    if((m_publishQueued && (!centre || m_publishUrgent)) || (m_pending && !m_changedTerrain && m_publishMilestones == m_publishedMilestones
        && (m_snapshot || (!m_terrainCount && !m_imageryCount)))) return;
    m_publishQueued = true;
    m_publishUrgent = centre;
    const unsigned ticket = ++m_publishTicket;
    const std::weak_ptr<TiandituGround> weak = shared_from_this();
    QTimer::singleShot(centre ? 0 : 60, [weak, ticket] { if(auto patch = weak.lock()) patch->Publish(ticket); });
}

void TiandituGround::Publish(unsigned ticket)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    if(ticket != m_publishTicket) return;
    m_publishQueued = false;
    m_publishUrgent = false;
    m_publishedMilestones = m_publishMilestones;
    const bool complete = m_pending == 0;
    if(!m_terrainCount && !m_imageryCount)
    {
        if(complete) m_ready.store(true, std::memory_order_release);
        return;
    }
    if(m_snapshot && !m_changedTerrain && m_snapshot->m_terrainCount == m_terrainCount
        && m_snapshot->m_imageryCount == m_imageryCount)
    {
        if(complete) m_ready.store(true, std::memory_order_release);
        return;
    }
    auto snapshot = std::shared_ptr<TiandituGround>(new TiandituGround);
    snapshot->m_snapshotData = true;
    snapshot->m_owner = m_owner;
    snapshot->m_imageLevel = m_imageLevel; snapshot->m_terrainLevel = m_terrainLevel;
    snapshot->m_imagery = m_imagery; snapshot->m_coarse = m_coarse;
    snapshot->m_view = m_view;
    snapshot->m_longitude = m_longitude; snapshot->m_latitude = m_latitude;
    snapshot->m_terrainX = m_terrainX; snapshot->m_terrainY = m_terrainY;
    snapshot->m_imageX = m_imageX; snapshot->m_imageY = m_imageY;
    snapshot->m_heights = m_heights; snapshot->m_heightLevels = m_heightLevels;
    snapshot->m_images = m_images; snapshot->m_imageLevels = m_imageLevels;
    snapshot->m_terrainCount = m_terrainCount; snapshot->m_imageryCount = m_imageryCount;
    m_changedTerrain = false;
    lock.unlock();
    snapshot->m_ready.store(complete, std::memory_order_release);
    snapshot->m_terrainRevision = 14695981039346656037ULL;
    // Independent of request/completion order and camera coordinates inside
    // the same terrain footprint; lets the renderer reuse unchanged geometry.
    const auto mix = [&snapshot](std::uint64_t value)
    {
        snapshot->m_terrainRevision = (snapshot->m_terrainRevision ^ value) * 1099511628211ULL;
    };
    mix(m_terrainLevel);
    mix(m_coarse); mix(m_view.overviewTerrainLevel);
    for(int layer = 0; layer < (m_coarse ? 2 : 1); ++layer)
    {
        mix(m_terrainX[layer]); mix(m_terrainY[layer]);
        for(int i = layer * 9; i < (layer + 1) * 9; ++i)
        {
            mix(m_heightLevels[i]); mix(qHash(m_heights[i]));
        }
    }
    for(int layer = 0; layer < ImageLayerCount; ++layer)
    {
        if(!m_imagery || !ImageLevel(layer)) continue;
        const int side = ImageSide(layer);
        const int offset = ImageOffset(layer);
        if(std::none_of(m_images.begin() + offset, m_images.begin() + offset + side * side,
                        [](const QImage& image) { return !image.isNull(); })) continue;
        // QImage sharing keeps an unchanged layer's GPU identity stable.
        bool unchanged = false;
        if(m_snapshot)
        {
            unchanged = true;
            for(int i = offset; i < offset + side * side; ++i)
                if(m_images[i].cacheKey() != m_snapshot->m_images[i].cacheKey()) unchanged = false;
        }
        if(unchanged) { snapshot->m_atlases[layer] = m_snapshot->m_atlases[layer]; continue; }
        snapshot->m_atlases[layer] = QImage(side * 256, side * 256, QImage::Format_RGBA8888);
        snapshot->m_atlases[layer].fill(Qt::transparent);
        QPainter painter(&snapshot->m_atlases[layer]);
        for(int i = 0; i < side * side; ++i)
            if(!m_images[offset + i].isNull())
                painter.drawImage((i % side) * 256, (i / side) * 256, m_images[offset + i]);
    }
    lock.lock();
    m_snapshot = snapshot;
    m_atlases = snapshot->m_atlases;
    m_terrainRevision = snapshot->m_terrainRevision;
    if(complete) m_ready.store(true, std::memory_order_release);
}

std::shared_ptr<TiandituGround> TiandituGround::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

bool TiandituGround::Owns(const std::shared_ptr<TiandituGround>& snapshot) const
{
    return snapshot && snapshot->m_snapshotData && snapshot->m_owner == m_owner;
}

bool TiandituGround::Ready() const { return m_ready.load(std::memory_order_acquire); }

int TiandituGround::EffectiveImageLevel() const
{
    if((!m_snapshotData && !Ready()) || !m_imagery) return 0;
    const int x = int(TileOffset(m_view.fineLon, m_imageLevel, m_imageX[0]));
    const int y = int(MercatorY(m_view.fineLat) * (1 << m_imageLevel) - m_imageY[0]);
    return m_imageLevels[y * FineImageSide + x];
}

int TiandituGround::EffectiveTerrainLevel(bool coarse) const
{
    return m_snapshotData || Ready() ? m_heightLevels[coarse ? 13 : 4] : 0;
}

int TiandituGround::MaximumLoadedTerrainLevel(bool coarse) const
{
    if(!m_snapshotData && !Ready()) return 0;
    const auto first=m_heightLevels.begin()+(coarse?9:0);
    return *std::max_element(first,first+9);
}

std::array<double, 4> TiandituGround::TerrainBounds(bool coarse) const
{
    const int layer = coarse ? 1 : 0;
    if(coarse && !m_coarse) return {};
    const int level = layer && m_view.overviewTerrainLevel ? m_view.overviewTerrainLevel
        : std::max(1, m_terrainLevel - layer * 2);
    const double span = 360.0 / (1 << level);
    return {-180.0 + m_terrainX[layer] * span, 90.0 - m_terrainY[layer] * span,
            -180.0 + (m_terrainX[layer] + 3) * span, 90.0 - (m_terrainY[layer] + 3) * span};
}

bool TiandituGround::Covers(double longitude, double latitude) const
{
    return Covers(longitude, latitude, {longitude, latitude, longitude, latitude, m_view.coarseLevel});
}

bool TiandituGround::Covers(double longitude, double latitude, const TiandituView& view) const
{
    const double tx = TileOffset(longitude, m_terrainLevel, m_terrainX[0]);
    const double ty = (90.0 - latitude) / 360.0 * (1 << m_terrainLevel) - m_terrainY[0];
    if(tx < 0.5 || tx > 2.5 || ty < 0.5 || ty > 2.5) return false;
    if(view.overviewTerrainLevel != m_view.overviewTerrainLevel) return false;
    if(m_view.overviewTerrainLevel)
    {
        const int level=m_view.overviewTerrainLevel;
        const double x=TileOffset(view.coarseLon,level,m_terrainX[1]);
        const double y=(90.0-view.coarseLat)/360.0*(1<<level)-m_terrainY[1];
        if(x<0.5 || x>2.5 || y<0.5 || y>2.5) return false;
    }
    if(!m_imagery) return true;
    if(view.coarseLevel != m_view.coarseLevel) return false;
    for(int layer = 0; layer < ImageLayerCount; ++layer)
    {
        const int level = ImageLevel(layer);
        if(!level) continue;
        const int side = ImageSide(layer);
        const double x = TileOffset(layer == 1 ? view.coarseLon : view.fineLon, level, m_imageX[layer]);
        const double y = MercatorY(layer == 1 ? view.coarseLat : view.fineLat) * (1 << level) - m_imageY[layer];
        const double margin = (side - 1) * 0.5;
        if(x < margin || x > side - margin || y < margin || y > side - margin) return false;
    }
    return true;
}

std::array<double, 4> TiandituGround::ImageBounds(int layer) const
{
    const int level = ImageLevel(layer);
    if(!m_imagery || !level) return {};
    const int side = ImageSide(layer);
    const double count = 1 << level;
    const auto latitude = [count](int row)
    { return std::atan(std::sinh(kPi * (1.0 - 2.0 * row / count))) * 180.0 / kPi; };
    return {-180.0 + m_imageX[layer] * 360.0 / count, latitude(m_imageY[layer]),
            -180.0 + (m_imageX[layer] + side) * 360.0 / count, latitude(m_imageY[layer] + side)};
}

float TiandituGround::Height(double longitude, double latitude, float fallback) const
{
    // Blend coarse native coverage into the local DEM, then the fine patch.
    for(int layer = m_coarse ? 1 : 0; layer >= 0; --layer)
    {
        const int requested = layer && m_view.overviewTerrainLevel ? m_view.overviewTerrainLevel
            : std::max(1, m_terrainLevel - layer * 2);
        const double tx = TileOffset(longitude, requested, m_terrainX[layer]);
        const double ty = (90.0 - latitude) / 360.0 * (1 << requested) - m_terrainY[layer];
        if(tx < 0.0 || ty < 0.0 || tx >= 3.0 || ty >= 3.0) continue;
        const int column = int(tx), row = int(ty), index = layer * 9 + row * 3 + column;
        const auto& bytes = m_heights[index];
        if(bytes.isEmpty()) continue;
        const int factor = 1 << (requested - m_heightLevels[index]);
        const int tileX = Wrap(m_terrainX[layer] + column, 1 << requested);
        const int tileY = m_terrainY[layer] + row;
        const double sx = ((tileX % factor) + tx - column) / factor * 149.0;
        const double sy = ((tileY % factor) + ty - row) / factor * 149.0;
        const int x = std::clamp(int(sx), 0, 148), y = std::clamp(int(sy), 0, 148);
        const double fx = sx - x, fy = sy - y;
        const auto at = [&](int cx, int cy)
        {
            const auto value = qFromLittleEndian<qint16>(reinterpret_cast<const uchar*>(bytes.constData()) + (cy * 150 + cx) * 2);
            return value == -1 ? fallback : static_cast<float>(value);
        };
        const double sample = TerrainMath::Bilinear(at(x,y),at(x+1,y),at(x,y+1),at(x+1,y+1),fx,fy);
        double margin = std::min({tx, ty, 3.0-tx, 3.0-ty});
        if(column > 0 && m_heights[index-1].isEmpty()) margin = std::min(margin, tx-column);
        if(column < 2 && m_heights[index+1].isEmpty()) margin = std::min(margin, column+1.0-tx);
        if(row > 0 && m_heights[index-3].isEmpty()) margin = std::min(margin, ty-row);
        if(row < 2 && m_heights[index+3].isEmpty()) margin = std::min(margin, row+1.0-ty);
        const double t = std::clamp(margin * 12.0, 0.0, 1.0);
        fallback += float((sample - fallback) * t * t * (3.0 - 2.0*t));
    }
    return fallback;
}

bool TiandituGround::ImageCoordinates(double longitude, double latitude, float& u, float& v,
    int layer, int* sourceLevel) const
{
    if(sourceLevel) *sourceLevel = 0;
    const int level = ImageLevel(layer);
    if(!m_imagery || !level) return false;
    const int side = ImageSide(layer);
    const int offset = ImageOffset(layer);
    double x = TileOffset(longitude, level, m_imageX[layer]);
    double y = MercatorY(latitude) * (1 << level) - m_imageY[layer];
    constexpr double epsilon = 1e-7;
    if(x > (1 << level) - epsilon) x = 0.0;
    if(x < -epsilon || x > side + epsilon || y < -epsilon || y > side + epsilon) return false;
    x = std::clamp(x, 0.0, double(side)); y = std::clamp(y, 0.0, double(side));
    u = float(x / side);
    v = float(y / side);
    // Atlas and tile boundaries belong to both neighbours. The caller also
    // tests each cell interior so a missing tile cannot borrow four corners.
    const int west = std::max(0, int(std::ceil(x - epsilon)) - 1);
    const int east = std::min(side - 1, int(std::floor(x + epsilon)));
    const int north = std::max(0, int(std::ceil(y - epsilon)) - 1);
    const int south = std::min(side - 1, int(std::floor(y + epsilon)));
    int availableLevel = 0;
    for(int row = north; row <= south; ++row)
        for(int column = west; column <= east; ++column)
            if(!m_images[offset + row * side + column].isNull())
                availableLevel = std::max(availableLevel, m_imageLevels[offset + row * side + column]);
    if(sourceLevel) *sourceLevel = availableLevel;
    return availableLevel != 0;
}
