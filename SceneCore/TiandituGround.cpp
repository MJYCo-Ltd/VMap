#include "TiandituGround.h"
#include "TerrainMath.h"
#include "SceneConstants.h"
#include "TiandituTiles.h"
#include <QPainter>
#include <QHashFunctions>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
constexpr double kPi = VMapConstants::Pi;
double MercatorY(double latitude)
{
    return (1.0 - std::asinh(std::tan(std::clamp(latitude, -85.05112878, 85.05112878) * kPi / 180.0)) / kPi) * 0.5;
}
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
    auto patch = std::shared_ptr<TiandituGround>(new TiandituGround);
    patch->m_tiles = tiles;
    patch->m_longitude = std::remainder(longitude, 360.0);
    patch->m_latitude = latitude;
    patch->m_imageLevel = std::clamp(imageLevel, 1, TiandituTiles::MaximumImageLevel);
    patch->m_terrainLevel = std::clamp(terrainLevel, 1, 12);
    patch->m_imagery = imagery;
    // Broad mid/high-altitude footprints do not need a second request batch.
    // Near the ground, separate small atlases retain a wide horizon cheaply.
    patch->m_coarse = patch->m_imageLevel >= 14 || patch->m_terrainLevel >= 10;
    const int layers = patch->m_coarse ? 2 : 1;
    patch->m_pending = layers * 9 + (imagery ? FineImageCount + (patch->m_coarse ? CoarseImageSide * CoarseImageSide : 0) : 0);
    struct Request { bool terrain; int index, level, x, y, priority; };
    std::vector<Request> requests;
    for(int layer = 0; layer < layers; ++layer)
    {
        const int terrain = std::max(1, patch->m_terrainLevel - layer * 2);
        const int image = std::max(1, patch->m_imageLevel - layer * 3);
        const int terrainTiles = 1 << terrain, imageTiles = 1 << image;
        const int imageSide = layer ? CoarseImageSide : FineImageSide;
        const int imageOffset = layer ? FineImageCount : 0;
        const double imageX = (patch->m_longitude + 180.0) / 360.0 * imageTiles;
        const double imageY = MercatorY(latitude) * imageTiles;
        patch->m_terrainX[layer] = int(std::floor((patch->m_longitude + 180.0) / 360.0 * terrainTiles)) - 1;
        patch->m_terrainY[layer] = int(std::floor((90.0 - latitude) / 360.0 * terrainTiles)) - 1;
        patch->m_imageX[layer] = int(std::floor(imageX + 0.5)) - imageSide / 2;
        patch->m_imageY[layer] = int(std::floor(imageY + 0.5)) - imageSide / 2;
        for(int y = 0; y < 3; ++y)
            for(int x = 0; x < 3; ++x)
                requests.push_back({true, layer * 9 + y * 3 + x, terrain,
                    Wrap(patch->m_terrainX[layer] + x, terrainTiles), patch->m_terrainY[layer] + y,
                    layer * 20 + (x - 1) * (x - 1) + (y - 1) * (y - 1)});
        if(imagery)
            for(int y = 0; y < imageSide; ++y)
                for(int x = 0; x < imageSide; ++x)
                {
                    const int dx = patch->m_imageX[layer] + x - int(std::floor(imageX));
                    const int dy = patch->m_imageY[layer] + y - int(std::floor(imageY));
                    requests.push_back({false, imageOffset + y * imageSide + x, image,
                        Wrap(patch->m_imageX[layer] + x, imageTiles), patch->m_imageY[layer] + y,
                        layer * 20 + dx * dx + dy * dy});
                }
    }
    std::stable_sort(requests.begin(), requests.end(), [](const auto& a, const auto& b) { return a.priority < b.priority; });
    for(const auto& request : requests)
        patch->RequestTile(request.terrain, request.index, request.level, request.x, request.y);
    return patch;
}

void TiandituGround::RequestTile(bool terrain, int index, int level, int x, int y)
{
    const auto tiles = m_tiles.lock();
    if(!tiles) { Complete(terrain, index, 0, {}); return; }
    const std::weak_ptr<TiandituGround> weak = shared_from_this();
    tiles->Request(terrain, level, x, y,
        [weak, terrain, index, level, x, y](QByteArray bytes)
        {
            if(auto current = weak.lock())
            {
                // Rows outside the projection must not become valid parent rows.
                const int rows = (1 << level) / (terrain ? 2 : 1);
                if(bytes.isEmpty() && level > 1 && y >= 0 && y < rows)
                    current->RequestTile(terrain, index, level - 1, x / 2, y / 2);
                else
                {
                    const int source = bytes.isEmpty() ? 0 : level;
                    current->Complete(terrain, index, source, std::move(bytes));
                }
            }
        }, [weak] { return weak.expired(); });
}

void TiandituGround::Complete(bool terrain, int index, int level, QByteArray bytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if(terrain)
    {
        if(bytes.size() == 150 * 150 * 2)
        {
            m_heights[index] = std::move(bytes);
            m_heightLevels[index] = level;
            ++m_terrainCount;
        }
    }
    else
    {
        QImage decoded = QImage::fromData(bytes);
        if(decoded.size() == QSize(256, 256))
        {
            const int layer = index >= FineImageCount ? 1 : 0;
            const int local = index - (layer ? FineImageCount : 0);
            const int side = layer ? CoarseImageSide : FineImageSide;
            const int requested = std::max(1, m_imageLevel - layer * 3);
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
    if(--m_pending != 0) return;
    // Independent of request/completion order and camera coordinates inside
    // the same terrain footprint; lets the renderer reuse unchanged geometry.
    m_terrainRevision = 14695981039346656037ULL;
    const auto mix = [this](std::uint64_t value)
    {
        m_terrainRevision = (m_terrainRevision ^ value) * 1099511628211ULL;
    };
    mix(m_terrainLevel);
    mix(m_coarse);
    for(int layer = 0; layer < (m_coarse ? 2 : 1); ++layer)
    {
        mix(m_terrainX[layer]); mix(m_terrainY[layer]);
        for(int i = layer * 9; i < (layer + 1) * 9; ++i)
        {
            mix(m_heightLevels[i]); mix(qHash(m_heights[i]));
        }
    }
    for(int layer = 0; layer < (m_coarse ? 2 : 1); ++layer)
    {
        if(!m_imagery) continue;
        const int side = layer ? CoarseImageSide : FineImageSide;
        const int offset = layer ? FineImageCount : 0;
        if(std::none_of(m_images.begin() + offset, m_images.begin() + offset + side * side,
                        [](const QImage& image) { return !image.isNull(); })) continue;
        m_atlases[layer] = QImage(side * 256, side * 256, QImage::Format_RGBA8888);
        m_atlases[layer].fill(Qt::transparent);
        QPainter painter(&m_atlases[layer]);
        for(int i = 0; i < side * side; ++i)
            if(!m_images[offset + i].isNull())
                painter.drawImage((i % side) * 256, (i / side) * 256, m_images[offset + i]);
    }
    m_ready.store(true, std::memory_order_release);
}

bool TiandituGround::Ready() const { return m_ready.load(std::memory_order_acquire); }

int TiandituGround::EffectiveImageLevel() const
{
    if(!Ready() || !m_imagery) return 0;
    const int x = int(TileOffset(m_longitude, m_imageLevel, m_imageX[0]));
    const int y = int(MercatorY(m_latitude) * (1 << m_imageLevel) - m_imageY[0]);
    return m_imageLevels[y * FineImageSide + x];
}

int TiandituGround::EffectiveTerrainLevel() const
{
    return Ready() ? m_heightLevels[4] : 0;
}

std::array<double, 4> TiandituGround::TerrainBounds(bool coarse) const
{
    const int layer = coarse ? 1 : 0;
    if(coarse && !m_coarse) return {};
    const double span = 360.0 / (1 << std::max(1, m_terrainLevel - layer * 2));
    return {-180.0 + m_terrainX[layer] * span, 90.0 - m_terrainY[layer] * span,
            -180.0 + (m_terrainX[layer] + 3) * span, 90.0 - (m_terrainY[layer] + 3) * span};
}

bool TiandituGround::Covers(double longitude, double latitude) const
{
    if(m_imagery)
    {
        const double x = TileOffset(longitude, m_imageLevel, m_imageX[0]);
        const double y = MercatorY(latitude) * (1 << m_imageLevel) - m_imageY[0];
        // Retain at least 2.5 tiles on every side while reusing the atlas.
        // Crossing the nearest tile boundary shifts only one cached row/column.
        const double margin = (FineImageSide - 1) * 0.5;
        return x >= margin && x <= FineImageSide - margin
            && y >= margin && y <= FineImageSide - margin;
    }
    const double x = TileOffset(longitude, m_terrainLevel, m_terrainX[0]);
    const double y = (90.0 - latitude) / 360.0 * (1 << m_terrainLevel) - m_terrainY[0];
    return x >= 0.5 && x <= 2.5 && y >= 0.5 && y <= 2.5;
}

float TiandituGround::Height(double longitude, double latitude, float fallback) const
{
    // Blend coarse native coverage into the local DEM, then the fine patch.
    for(int layer = m_coarse ? 1 : 0; layer >= 0; --layer)
    {
        const int requested = std::max(1, m_terrainLevel - layer * 2);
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

bool TiandituGround::ImageCoordinates(double longitude, double latitude, float& u, float& v, bool coarse) const
{
    if(!m_imagery || (coarse && !m_coarse)) return false;
    const int layer = coarse ? 1 : 0, level = std::max(1, m_imageLevel - layer * 3);
    const int side = layer ? CoarseImageSide : FineImageSide;
    const int offset = layer ? FineImageCount : 0;
    const double x = TileOffset(longitude, level, m_imageX[layer]);
    const double y = MercatorY(latitude) * (1 << level) - m_imageY[layer];
    u = float(x / side);
    v = float(y / side);
    return x >= 0.0 && x < side && y >= 0.0 && y < side
        && !m_images[offset + int(y) * side + int(x)].isNull();
}
