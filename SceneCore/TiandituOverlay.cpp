#include "TiandituOverlay.h"
#include "TiandituTiles.h"

#include <vsgCs/CsOverlay.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumGeospatial/WebMercatorProjection.h>
#include <CesiumRasterOverlays/UrlTemplateRasterOverlay.h>

#include <QBuffer>
#include <QDebug>
#include <QImage>

#include <atomic>
#include <charconv>
#include <string_view>
#include <utility>

namespace
{
// These addresses are identifiers for the in-process accessor, never network URLs.
constexpr std::string_view ImageryPrefix = "https://tianditu.vmap.invalid/imagery/";
// Native's quadtree y increases from the southern edge, and this installed
// UrlTemplate implementation substitutes tileID.y directly despite its header
// describing {y} as north-origin. Tianditu XYZ needs north-origin reverseY.
constexpr const char* ImageryTemplate = "https://tianditu.vmap.invalid/imagery/{z}/{x}/{reverseY}";

class TileAssetResponse final : public CesiumAsync::IAssetResponse
{
public:
    explicit TileAssetResponse(QByteArray bytes) : _bytes(std::move(bytes)) {}

    uint16_t statusCode() const override { return 200; }
    std::string contentType() const override
    {
        return _bytes.startsWith("\x89PNG") ? "image/png" : "image/jpeg";
    }
    const CesiumAsync::HttpHeaders& headers() const override { return _headers; }
    std::span<const std::byte> data() const override
    {
        return {reinterpret_cast<const std::byte*>(_bytes.constData()),
                static_cast<size_t>(_bytes.size())};
    }

private:
    QByteArray _bytes;
    CesiumAsync::HttpHeaders _headers;
};

class TileAssetRequest final : public CesiumAsync::IAssetRequest
{
public:
    TileAssetRequest(std::string url, QByteArray bytes)
        : _url(std::move(url)), _response(std::move(bytes)) {}

    const std::string& method() const override { return _method; }
    const std::string& url() const override { return _url; }
    const CesiumAsync::HttpHeaders& headers() const override { return _headers; }
    const CesiumAsync::IAssetResponse* response() const override { return &_response; }

private:
    const std::string _method = "GET";
    std::string _url;
    CesiumAsync::HttpHeaders _headers;
    TileAssetResponse _response;
};

class TileAssetAccessor final : public CesiumAsync::IAssetAccessor
{
public:
    TileAssetAccessor(const std::shared_ptr<TiandituTiles>& tiles, std::weak_ptr<void> lifetime)
        : _tiles(tiles), _lifetime(std::move(lifetime)), _logged(std::make_shared<std::atomic_bool>(false))
    {
        // UrlTemplateRasterOverlay treats 204/empty bodies as load failures. A full
        // transparent tile preserves local imagery beneath holes in online coverage.
        QImage image(256, 256, QImage::Format_RGBA8888);
        image.fill(Qt::transparent);
        QBuffer buffer(&_emptyImage);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> get(
        const CesiumAsync::AsyncSystem& asyncSystem,
        const std::string& url,
        const std::vector<THeader>& = {}) override
    {
        int coordinates[3] = {};
        std::string_view remaining(url);
        bool valid = remaining.starts_with(ImageryPrefix);
        if(valid)
        {
            remaining.remove_prefix(ImageryPrefix.size());
            for(int i = 0; i < 3 && valid; ++i)
            {
                const auto separator = remaining.find('/');
                const auto part = remaining.substr(0, separator);
                const auto result = std::from_chars(part.data(), part.data() + part.size(), coordinates[i]);
                valid = !part.empty() && result.ec == std::errc()
                    && result.ptr == part.data() + part.size()
                    && ((i < 2) == (separator != std::string_view::npos));
                if(i < 2 && valid) remaining.remove_prefix(separator + 1);
            }
            valid = valid && coordinates[0] >= 1 && coordinates[0] <= TiandituTiles::MaximumImageLevel;
            if(valid)
            {
                const int count = 1 << coordinates[0];
                valid = coordinates[1] >= 0 && coordinates[1] < count
                    && coordinates[2] >= 0 && coordinates[2] < count;
            }
        }

        const auto tiles = valid && !_lifetime.expired() ? _tiles.lock() : nullptr;
        if(!tiles)
        {
            return asyncSystem.createResolvedFuture<std::shared_ptr<CesiumAsync::IAssetRequest>>(
                std::make_shared<TileAssetRequest>(std::string(ImageryPrefix) + "unavailable", _emptyImage));
        }

        const int level = coordinates[0], x = coordinates[1], y = coordinates[2];
        return asyncSystem.createFuture<std::shared_ptr<CesiumAsync::IAssetRequest>>(
            [tiles, url, level, x, y, emptyImage = _emptyImage, logged = _logged, lifetime = _lifetime](const auto& promise)
            {
                // The callback owns only the promise and response state. In-flight
                // native work cannot keep the Qt service alive or access this accessor.
                tiles->Request(false, level, x, y,
                    [promise, url, level, x, y, emptyImage, logged](QByteArray bytes)
                    {
                        if(bytes.isEmpty()) bytes = emptyImage;
                        else if(!logged->exchange(true))
                            qInfo() << "Tianditu overlay: first imagery tile served" << level << x << y;
                        promise.resolve(std::shared_ptr<CesiumAsync::IAssetRequest>(
                            std::make_shared<TileAssetRequest>(url, std::move(bytes))));
                    }, [lifetime] { return lifetime.expired(); });
            });
    }

    CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> request(
        const CesiumAsync::AsyncSystem& asyncSystem,
        const std::string& verb,
        const std::string& url,
        const std::vector<THeader>& headers = {},
        const std::span<const std::byte>& contentPayload = {}) override
    {
        return get(asyncSystem,
                   verb == "GET" && contentPayload.empty() ? url : std::string(), headers);
    }

    void tick() noexcept override {}

private:
    std::weak_ptr<TiandituTiles> _tiles;
    std::weak_ptr<void> _lifetime;
    QByteArray _emptyImage;
    std::shared_ptr<std::atomic_bool> _logged;
};

class TiandituRasterOverlay final : public CesiumRasterOverlays::RasterOverlay
{
public:
    TiandituRasterOverlay(const std::string& name,
                         const std::shared_ptr<TiandituTiles>& tiles,
                         std::weak_ptr<void> lifetime,
                         const CesiumRasterOverlays::RasterOverlayOptions& options)
        : RasterOverlay(name, options), _accessor(std::make_shared<TileAssetAccessor>(tiles, std::move(lifetime)))
    {
        CesiumRasterOverlays::UrlTemplateRasterOverlayOptions templateOptions;
        templateOptions.minimumLevel = 1;
        templateOptions.maximumLevel = TiandituTiles::MaximumImageLevel;
        templateOptions.projection = CesiumGeospatial::WebMercatorProjection(options.ellipsoid);
        _inner = new CesiumRasterOverlays::UrlTemplateRasterOverlay(
            name, ImageryTemplate, {}, templateOptions, options);
    }

    CesiumAsync::Future<CreateTileProviderResult> createTileProvider(
        const CesiumAsync::AsyncSystem& asyncSystem,
        const std::shared_ptr<CesiumAsync::IAssetAccessor>&,
        const std::shared_ptr<CesiumUtility::CreditSystem>& creditSystem,
        const std::shared_ptr<CesiumRasterOverlays::IPrepareRasterOverlayRendererResources>& renderer,
        const std::shared_ptr<spdlog::logger>& logger,
        CesiumUtility::IntrusivePointer<const RasterOverlay> owner) const override
    {
        owner = owner ? owner : this;
        return _inner->createTileProvider(asyncSystem, _accessor, creditSystem, renderer, logger, owner);
    }

private:
    std::shared_ptr<TileAssetAccessor> _accessor;
    CesiumUtility::IntrusivePointer<CesiumRasterOverlays::UrlTemplateRasterOverlay> _inner;
};

class TiandituCsOverlay final : public vsg::Inherit<vsgCs::CsOverlay, TiandituCsOverlay>
{
public:
    TiandituCsOverlay(const std::shared_ptr<TiandituTiles>& tiles, std::weak_ptr<void> lifetime)
        : _tiles(tiles), _lifetime(std::move(lifetime))
    {
        _rasterOverlay = nullptr;
        MaterialLayerKey = "tianditu-imagery";
        layerNumber = 0; // vsgCs composites from high to low: local TMS uses layer 1.
        ShowCreditsOnScreen = false;
    }

    CesiumRasterOverlays::RasterOverlay* createOverlay(
        const CesiumRasterOverlays::RasterOverlayOptions& options) override
    {
        auto tiles = _tiles.lock();
        return tiles ? new TiandituRasterOverlay(MaterialLayerKey, tiles, _lifetime, options) : nullptr;
    }

private:
    std::weak_ptr<TiandituTiles> _tiles;
    std::weak_ptr<void> _lifetime;
};
}

void AddTiandituOverlay(const vsg::ref_ptr<vsgCs::TilesetNode>& tileset,
                       const std::shared_ptr<TiandituTiles>& tiles, std::weak_ptr<void> lifetime)
{
    if(tileset && tiles) TiandituCsOverlay::create(tiles, std::move(lifetime))->addToTileset(tileset);
}
