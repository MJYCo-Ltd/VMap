#ifndef VMAP_TIANDITU_GROUND_H
#define VMAP_TIANDITU_GROUND_H

#include <QByteArray>
#include <QImage>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <cstdint>

class TiandituTiles;

// One bounded, cancellable camera-area request. Callbacks own no renderer or
// scene nodes; only the render thread consumes the completed immutable patch.
class TiandituGround : public std::enable_shared_from_this<TiandituGround>
{
public:
    static std::shared_ptr<TiandituGround> Request(const std::shared_ptr<TiandituTiles>& tiles,
        double longitude, double latitude, bool imagery, int imageLevel = 12, int terrainLevel = 8);
    static std::pair<int, int> Levels(double clearanceMeters, double latitude,
        double verticalFovRadians, int viewportHeight, int previousImage = 0, int previousTerrain = 0);
    bool Covers(double longitude, double latitude) const;
    bool Ready() const;
    float Height(double longitude, double latitude, float fallback) const;
    bool ImageCoordinates(double longitude, double latitude, float& u, float& v, bool coarse = false) const;
    const QImage& Image(bool coarse = false) const { return m_atlases[coarse ? 1 : 0]; }
    int ImageLevel() const { return m_imageLevel; }
    int TerrainLevel() const { return m_terrainLevel; }
    int EffectiveImageLevel() const;
    int EffectiveTerrainLevel() const;
    std::uint64_t TerrainRevision() const { return Ready() ? m_terrainRevision : 0; }
    // Continuous longitude bounds west,north,east,south; east can exceed 180.
    std::array<double, 4> TerrainBounds(bool coarse = false) const;
    int TerrainCount() const { return m_terrainCount; }
    int ImageryCount() const { return m_imageryCount; }
    double Longitude() const { return m_longitude; }
    double Latitude() const { return m_latitude; }

private:
    void RequestTile(bool terrain, int index, int level, int x, int y);
    void Complete(bool terrain, int index, int level, QByteArray bytes);
    static constexpr int FineImageSide = 6;
    static constexpr int FineImageCount = FineImageSide * FineImageSide;
    static constexpr int CoarseImageSide = 4;
    static constexpr int ImageCount = FineImageCount + CoarseImageSide * CoarseImageSide;
    int m_imageLevel = 12, m_terrainLevel = 8;
    bool m_imagery{}, m_coarse{};
    std::array<int, 2> m_terrainX{}, m_terrainY{}, m_imageX{}, m_imageY{};
    double m_longitude{}, m_latitude{};
    std::array<QByteArray, 18> m_heights;
    std::array<QImage, ImageCount> m_images;
    std::array<int, 18> m_heightLevels{};
    std::array<int, ImageCount> m_imageLevels{};
    std::array<QImage, 2> m_atlases;
    std::weak_ptr<TiandituTiles> m_tiles;
    std::uint64_t m_terrainRevision{};
    mutable std::mutex m_mutex;
    int m_pending{}, m_terrainCount{}, m_imageryCount{};
    std::atomic<bool> m_ready{false};
};

#endif
