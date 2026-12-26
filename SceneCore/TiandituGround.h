#ifndef VMAP_TIANDITU_GROUND_H
#define VMAP_TIANDITU_GROUND_H

#include <QByteArray>
#include <QImage>
#include "TiandituTiles.h"
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <cstdint>

struct TiandituView
{
    double fineLon{}, fineLat{}, coarseLon{}, coarseLat{};
    int coarseLevel{};
    int overviewTerrainLevel{};
};

// One bounded, cancellable camera-area request. Callbacks own no renderer or
// scene nodes; only the render thread consumes the completed immutable patch.
class TiandituGround : public std::enable_shared_from_this<TiandituGround>
{
public:
    // 0: fine 6x6; 1: overview 4x4; 2: optional middle 4x4.
    static constexpr int ImageLayerCount = 3;
    static std::shared_ptr<TiandituGround> Request(const std::shared_ptr<TiandituTiles>& tiles,
        double longitude, double latitude, bool imagery, int imageLevel = 12, int terrainLevel = 8);
    // Matching height identities survive imagery/focus changes and failed new
    // reads; sources are immutable snapshots, independent of the new owner.
    static std::shared_ptr<TiandituGround> Request(const std::shared_ptr<TiandituTiles>& tiles,
        double longitude, double latitude, bool imagery, int imageLevel, int terrainLevel,
        const TiandituView& view, const std::shared_ptr<TiandituGround>& displayedTerrain = {},
        const std::shared_ptr<TiandituGround>& requestedTerrain = {});
    static std::pair<int, int> Levels(double clearanceMeters, double latitude,
        double verticalFovRadians, int viewportHeight, int previousImage = 0, int previousTerrain = 0);
    bool Covers(double longitude, double latitude) const;
    bool Covers(double longitude, double latitude, const TiandituView& view) const;
    std::shared_ptr<TiandituGround> Snapshot() const;
    bool Owns(const std::shared_ptr<TiandituGround>& snapshot) const;
    const TiandituView& View() const { return m_view; }
    bool Ready() const;
    float Height(double longitude, double latitude, float fallback) const;
    bool ImageCoordinates(double longitude, double latitude, float& u, float& v,
        int layer = 0, int* sourceLevel = nullptr) const;
    const QImage& Image(int layer = 0) const { return m_atlases[layer]; }
    int ImageLevel(int layer = 0) const
    {
        return layer == 0 ? m_imageLevel : layer == 1 ? m_view.coarseLevel
            : m_view.coarseLevel && m_imageLevel - m_view.coarseLevel >= 5 ? m_imageLevel - 3 : 0;
    }
    int TerrainLevel() const { return m_terrainLevel; }
    int EffectiveImageLevel() const;
    int EffectiveTerrainLevel(bool coarse = false) const;
    int MaximumLoadedTerrainLevel(bool coarse = false) const;
    std::uint64_t TerrainRevision() const { return m_snapshotData || Ready() ? m_terrainRevision : 0; }
    // Continuous longitude bounds west,north,east,south; east can exceed 180.
    std::array<double, 4> TerrainBounds(bool coarse = false) const;
    std::array<double, 4> ImageBounds(int layer = 0) const;
    int TerrainCount() const { return m_terrainCount; }
    int ImageryCount() const { return m_imageryCount; }
    double Longitude() const { return m_longitude; }
    double Latitude() const { return m_latitude; }

private:
    void RequestTile(bool terrain, int index, int level, int x, int y, TiandituTiles::Priority priority);
    void Complete(bool terrain, int index, int level, QByteArray bytes);
    void Publish(unsigned ticket);
    static constexpr int FineImageSide = 6;
    static constexpr int FineImageCount = FineImageSide * FineImageSide;
    static constexpr int CoarseImageSide = 4;
    static constexpr int ImageCount = FineImageCount + (ImageLayerCount - 1) * CoarseImageSide * CoarseImageSide;
    static constexpr int ImageSide(int layer) { return layer ? CoarseImageSide : FineImageSide; }
    static constexpr int ImageOffset(int layer) { return layer ? FineImageCount + (layer - 1) * CoarseImageSide * CoarseImageSide : 0; }
    static constexpr int ImageLayer(int index) { return index < FineImageCount ? 0 : 1 + (index - FineImageCount) / (CoarseImageSide * CoarseImageSide); }
    int m_imageLevel = 12, m_terrainLevel = 8;
    bool m_imagery{}, m_coarse{};
    TiandituView m_view;
    std::array<int, 2> m_terrainX{}, m_terrainY{};
    std::array<int, ImageLayerCount> m_imageX{}, m_imageY{};
    double m_longitude{}, m_latitude{};
    std::array<QByteArray, 18> m_heights;
    std::array<QImage, ImageCount> m_images;
    std::array<int, 18> m_heightLevels{};
    std::array<int, ImageCount> m_imageLevels{};
    std::array<QImage, ImageLayerCount> m_atlases;
    std::weak_ptr<TiandituTiles> m_tiles;
    std::uint64_t m_terrainRevision{};
    std::shared_ptr<int> m_owner = std::make_shared<int>(0);
    std::shared_ptr<TiandituGround> m_snapshot;
    bool m_snapshotData{}, m_publishQueued{}, m_publishUrgent{}, m_changedTerrain{};
    unsigned m_publishMilestones{}, m_publishedMilestones{}, m_publishTicket{};
    int m_completed{};
    mutable std::mutex m_mutex;
    int m_pending{}, m_terrainCount{}, m_imageryCount{};
    std::atomic<bool> m_ready{false};
};

#endif
