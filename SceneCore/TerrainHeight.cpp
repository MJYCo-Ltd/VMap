#include "TerrainHeight.h"
#include <ISceneCore.h>

#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{
struct HeightGrid
{
    int width{0};
    int height{0};
    double west{-180.0};
    double north{90.0};
    double dx{1.0};
    double dy{1.0};
    std::vector<float> samples;
    bool ready{false};
    bool etopo{false};
};

std::mutex g_mutex;
HeightGrid g_grid;
bool g_tried{false};
bool g_etopoTried{false};

std::uint16_t ReadU16(const std::uint8_t* p, bool le)
{
    return le ? static_cast<std::uint16_t>(p[0] | (p[1] << 8))
              : static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

std::uint32_t ReadU32(const std::uint8_t* p, bool le)
{
    return le ? (static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                 (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24))
              : ((static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
                 (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]));
}

bool LoadRawGrid(const QString& path, HeightGrid& grid)
{
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly))
    {
        return false;
    }
    const QByteArray bytes = file.readAll();
    if(bytes.size() < 16)
    {
        return false;
    }
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.constData());
    const int width = static_cast<int>(ReadU32(data, true));
    const int height = static_cast<int>(ReadU32(data + 4, true));
    if(width < 2 || height < 2 || bytes.size() < 16 + width * height * 4)
    {
        return false;
    }
    grid.width = width;
    grid.height = height;
    grid.west = -180.0;
    grid.north = 90.0;
    grid.dx = 360.0 / static_cast<double>(width);
    grid.dy = 180.0 / static_cast<double>(height);
    grid.samples.resize(static_cast<std::size_t>(width * height));
    const auto* values = reinterpret_cast<const float*>(data + 16);
    for(int i = 0; i < width * height; ++i)
    {
        grid.samples[static_cast<std::size_t>(i)] = values[i];
    }
    grid.ready = true;
    return true;
}

struct TiffMetadata
{
    bool le{true};
    int width{0};
    int height{0};
    int bits{8};
    int samples{1};
    int format{1};
    int compression{1};
    int orientation{1};
    int planar{1};
    int predictor{1};
    std::uint32_t rowsPerStrip{0};
    std::vector<std::uint32_t> strips;
    std::vector<std::uint32_t> stripBytes;
    double dx{1.0};
    double dy{1.0};
    double tieI{0.0};
    double tieJ{0.0};
    double tieX{-180.0};
    double tieY{90.0};
    bool haveGeo{false};
};

bool ReadTiffMetadata(const std::uint8_t* data, std::size_t size, TiffMetadata& info)
{
    if(size < 8) return false;
    info.le = data[0] == 'I' && data[1] == 'I';
    if(!info.le && !(data[0] == 'M' && data[1] == 'M')) return false;
    if(ReadU16(data + 2, info.le) != 42) return false;
    const std::uint32_t ifd = ReadU32(data + 4, info.le);
    if(static_cast<std::uint64_t>(ifd) + 2 > size) return false;
    const std::uint16_t entries = ReadU16(data + ifd, info.le);
    if(static_cast<std::uint64_t>(ifd) + 2 + entries * 12ULL > size) return false;
    const auto readDouble = [&](const std::uint8_t* p) {
        std::uint64_t bits = 0;
        if(info.le)
        {
            for(int b = 0; b < 8; ++b) bits |= static_cast<std::uint64_t>(p[b]) << (8 * b);
        }
        else
        {
            for(int b = 0; b < 8; ++b) bits = (bits << 8) | p[b];
        }
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    };
    bool haveScale = false;
    bool haveTie = false;
    for(std::uint16_t i = 0; i < entries; ++i)
    {
        const auto* entry = data + ifd + 2 + i * 12;
        const std::uint16_t tag = ReadU16(entry, info.le);
        const std::uint16_t type = ReadU16(entry + 2, info.le);
        const std::uint32_t count = ReadU32(entry + 4, info.le);
        const std::uint32_t value = ReadU32(entry + 8, info.le);
        const int scalar = type == 3 ? ReadU16(entry + 8, info.le) : static_cast<int>(value);
        if(tag == 256) info.width = scalar;
        else if(tag == 257) info.height = scalar;
        else if(tag == 258) info.bits = scalar;
        else if(tag == 259) info.compression = scalar;
        else if(tag == 274) info.orientation = scalar;
        else if(tag == 277) info.samples = scalar;
        else if(tag == 278) info.rowsPerStrip = static_cast<std::uint32_t>(scalar);
        else if(tag == 284) info.planar = scalar;
        else if(tag == 317) info.predictor = scalar;
        else if(tag == 339) info.format = scalar;
        else if(tag == 273 || tag == 279)
        {
            const int bytesPer = type == 3 ? 2 : type == 4 ? 4 : 0;
            if(bytesPer == 0 || count == 0) return false;
            const std::uint64_t bytes = static_cast<std::uint64_t>(count) * bytesPer;
            const auto* values = entry + 8;
            if(bytes > 4)
            {
                if(static_cast<std::uint64_t>(value) + bytes > size) return false;
                values = data + value;
            }
            auto& output = tag == 273 ? info.strips : info.stripBytes;
            output.resize(count);
            for(std::uint32_t index = 0; index < count; ++index)
            {
                const auto* p = values + static_cast<std::size_t>(index) * bytesPer;
                output[index] = type == 3 ? ReadU16(p, info.le) : ReadU32(p, info.le);
            }
        }
        else if(tag == 33550 && type == 12 && count >= 2)
        {
            if(static_cast<std::uint64_t>(value) + 16 > size) return false;
            info.dx = readDouble(data + value);
            info.dy = readDouble(data + value + 8);
            haveScale = true;
        }
        else if(tag == 33922 && type == 12 && count >= 6)
        {
            if(static_cast<std::uint64_t>(value) + 48 > size) return false;
            info.tieI = readDouble(data + value);
            info.tieJ = readDouble(data + value + 8);
            info.tieX = readDouble(data + value + 24);
            info.tieY = readDouble(data + value + 32);
            haveTie = true;
        }
    }
    info.haveGeo = haveScale && haveTie;
    if(info.rowsPerStrip == 0) info.rowsPerStrip = static_cast<std::uint32_t>(info.height);
    return info.width >= 2 && info.height >= 2 && !info.strips.empty();
}

bool LoadGeoTiff(const QString& path, HeightGrid& grid)
{
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray bytes = file.readAll();
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.constData());
    TiffMetadata info;
    if(!ReadTiffMetadata(data, static_cast<std::size_t>(bytes.size()), info) ||
        info.samples != 1 || info.compression != 1 || info.strips.front() == 0) return false;
    const int bytesPer = info.bits / 8;
    if(bytesPer <= 0) return false;
    const std::size_t need = static_cast<std::size_t>(info.width) * info.height * bytesPer;
    if(info.strips.front() + need > static_cast<std::size_t>(bytes.size())) return false;

    grid.width = info.width;
    grid.height = info.height;
    grid.samples.resize(static_cast<std::size_t>(info.width) * info.height);
    const std::uint8_t* src = data + info.strips.front();
    for(std::size_t i = 0; i < grid.samples.size(); ++i)
    {
        const std::uint8_t* p = src + i * bytesPer;
        float heightValue = 0.0f;
        if(info.format == 3 && info.bits == 32)
        {
            const std::uint32_t raw = ReadU32(p, info.le);
            std::memcpy(&heightValue, &raw, sizeof(float));
        }
        else if(info.bits == 16)
        {
            heightValue = static_cast<float>(static_cast<std::int16_t>(ReadU16(p, info.le)));
        }
        else if(info.bits == 32 && info.format == 2)
        {
            heightValue = static_cast<float>(static_cast<std::int32_t>(ReadU32(p, info.le)));
        }
        else if(info.bits == 8)
        {
            heightValue = static_cast<float>(p[0]);
        }
        else return false;
        grid.samples[i] = heightValue;
    }
    grid.west = info.haveGeo ? info.tieX : -180.0;
    grid.north = info.haveGeo ? info.tieY : 90.0;
    grid.dx = info.haveGeo ? info.dx : 360.0 / (info.width - 1);
    grid.dy = info.haveGeo ? info.dy : 180.0 / (info.height - 1);
    grid.ready = true;
    return true;
}

void EnsureGrid(bool allowFallback = true)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if(g_tried)
    {
        return;
    }
    if(!allowFallback && g_etopoTried)
    {
        return;
    }
    const QString root = QString::fromStdString(GetDataPath()) + "Earth/";
    const QStringList candidates{
        root + "height.f32",
        root + "dem.tif",
        root + "height.tif",
        root + "etopo.tif"
    };
    const QString etopoBin = root + "etopo10_ice_g_i2.bin";
    if(!g_etopoTried && QFileInfo::exists(etopoBin))
    {
        QFile file(etopoBin);
        if(file.open(QIODevice::ReadOnly))
        {
            const QByteArray bytes = file.readAll();
            constexpr int width = 2161;
            constexpr int height = 1081;
            if(bytes.size() >= width * height * 2)
            {
                g_grid.width = width;
                g_grid.height = height;
                g_grid.west = -180.0;
                g_grid.north = 90.0;
                g_grid.dx = 360.0 / static_cast<double>(width - 1);
                g_grid.dy = 180.0 / static_cast<double>(height - 1);
                g_grid.samples.resize(static_cast<std::size_t>(width * height));
                const auto* src = reinterpret_cast<const std::uint8_t*>(bytes.constData());
                for(int y = 0; y < height; ++y)
                {
                    for(int x = 0; x < width; ++x)
                    {
                        const int srcIndex = (y * width + x) * 2;
                        const auto value = static_cast<std::int16_t>(src[srcIndex] | (src[srcIndex + 1] << 8));
                        g_grid.samples[static_cast<std::size_t>(y * width + x)] = value == -32768 ? 0.0f : static_cast<float>(value);
                    }
                }
                g_grid.ready = true;
                g_grid.etopo = true;
                g_tried = true;
                g_etopoTried = true;
                return;
            }
        }
    }
    g_etopoTried = true;
    if(!allowFallback)
    {
        return;
    }
    g_tried = true;
    for(const auto& path : candidates)
    {
        if(!QFileInfo::exists(path))
        {
            continue;
        }
        if(path.endsWith(".f32") && LoadRawGrid(path, g_grid))
        {
            return;
        }
        if(LoadGeoTiff(path, g_grid))
        {
            return;
        }
    }
}
}

bool ReadTerrainWindow(double west, double north, double step, int columns, int rows,
    std::vector<float>& meters)
{
    QFile file(QString::fromStdString(GetDataPath()) + "Earth/dem.tif");
    if(!file.open(QIODevice::ReadOnly) || file.size() < 8) return false;
    const auto size = static_cast<std::size_t>(file.size());
    auto* mapped = file.map(0, file.size());
    if(!mapped) return false;
    const bool success = [&]() {
        TiffMetadata info;
        if(!ReadTiffMetadata(mapped, size, info) || !info.haveGeo || info.samples != 1 ||
            info.compression != 1 || info.bits != 16 || info.format != 2 || info.rowsPerStrip != 1 ||
            info.orientation != 1 || info.planar != 1 || info.predictor != 1 ||
            info.strips.size() != static_cast<std::size_t>(info.height) ||
            info.stripBytes.size() != info.strips.size()) return false;
        const double firstLon = info.tieX + (0.5 - info.tieI) * info.dx;
        const double firstLat = info.tieY - (0.5 - info.tieJ) * info.dy;
        if(!std::isfinite(info.dx) || !std::isfinite(info.dy) || info.dx <= 0.0 || info.dy <= 0.0 ||
            !std::isfinite(firstLon) || !std::isfinite(firstLat) ||
            std::abs(firstLon + 180.0) > 1.0e-4 || std::abs(firstLat - 90.0) > 1.0e-4 ||
            std::abs((info.width - 1) * info.dx - 360.0) > 1.0e-4 ||
            std::abs((info.height - 1) * info.dy - 180.0) > 1.0e-4) return false;
        for(std::size_t i = 0; i < info.strips.size(); ++i)
        {
            const std::uint64_t rowBytes = static_cast<std::uint64_t>(info.width) * 2;
            if(info.strips[i] == 0 || info.stripBytes[i] < rowBytes ||
                static_cast<std::uint64_t>(info.strips[i]) + rowBytes > size) return false;
        }

        std::vector<int> x0s(columns);
        std::vector<int> x1s(columns);
        std::vector<double> fractions(columns);
        for(int x = 0; x < columns; ++x)
        {
            double lon = std::fmod(west + x * step + 180.0, 360.0);
            if(lon < 0.0) lon += 360.0;
            const double sx = std::clamp((lon - 180.0 - firstLon) / info.dx, 0.0, static_cast<double>(info.width - 1));
            x0s[x] = static_cast<int>(sx);
            x1s[x] = std::min(x0s[x] + 1, info.width - 1);
            fractions[x] = sx - x0s[x];
        }
        std::vector<float> output(static_cast<std::size_t>(columns) * rows);
        for(int y = 0; y < rows; ++y)
        {
            const double sy = std::clamp((firstLat - (north - y * step)) / info.dy, 0.0, static_cast<double>(info.height - 1));
            const int y0 = static_cast<int>(sy);
            const int y1 = std::min(y0 + 1, info.height - 1);
            const double fy = sy - y0;
            const auto* upper = mapped + info.strips[y0];
            const auto* lower = mapped + info.strips[y1];
            for(int x = 0; x < columns; ++x)
            {
                const auto h00 = static_cast<std::int16_t>(ReadU16(upper + x0s[x] * 2, info.le));
                const auto h10 = static_cast<std::int16_t>(ReadU16(upper + x1s[x] * 2, info.le));
                const auto h01 = static_cast<std::int16_t>(ReadU16(lower + x0s[x] * 2, info.le));
                const auto h11 = static_cast<std::int16_t>(ReadU16(lower + x1s[x] * 2, info.le));
                if(h00 == -32768 || h10 == -32768 || h01 == -32768 || h11 == -32768) return false;
                const double h0 = h00 + fractions[x] * (h10 - h00);
                const double h1 = h01 + fractions[x] * (h11 - h01);
                output[static_cast<std::size_t>(y) * columns + x] = static_cast<float>(h0 + fy * (h1 - h0));
            }
        }
        meters.swap(output);
        return true;
    }();
    file.unmap(mapped);
    return success;
}

std::string EarthSurfaceTerrainIdentity()
{
    const QFileInfo file(QString::fromStdString(GetDataPath()) + "Earth/etopo10_ice_g_i2.bin");
    if(!file.isFile() || file.size() < 2161LL * 1081 * 2)
    {
        return "no-etopo";
    }
    return (file.absoluteFilePath() + ":" + QString::number(file.size()) + ":" +
            QString::number(file.lastModified().toMSecsSinceEpoch())).toStdString();
}

bool ReadEarthSurfaceTerrain(TerrainHeightGridView& view)
{
    EnsureGrid(false);
    std::lock_guard<std::mutex> lock(g_mutex);
    if(!g_grid.ready || !g_grid.etopo)
    {
        return false;
    }
    view = {g_grid.samples.data(), g_grid.width, g_grid.height,
        g_grid.west, g_grid.north, g_grid.dx, g_grid.dy};
    return true;
}

bool TerrainHeightReady()
{
    EnsureGrid();
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_grid.ready;
}

double SampleTerrainHeight(double lonDeg, double latDeg)
{
    EnsureGrid();
    std::lock_guard<std::mutex> lock(g_mutex);
    if(!g_grid.ready || g_grid.samples.empty())
    {
        return 0.0;
    }
    return SampleTerrainHeight({g_grid.samples.data(), g_grid.width, g_grid.height,
        g_grid.west, g_grid.north, g_grid.dx, g_grid.dy}, lonDeg, latDeg);
}

double SampleTerrainHeight(const TerrainHeightGridView& grid, double lonDeg, double latDeg)
{
    // All longitudes describe the same point at a pole; keep the mesh watertight there.
    double lon = std::abs(latDeg) >= 90.0 ? grid.west : lonDeg;
    while(lon < grid.west)
    {
        lon += 360.0;
    }
    while(lon >= grid.west + 360.0)
    {
        lon -= 360.0;
    }
    const double x = (lon - grid.west) / grid.dx;
    const double y = (grid.north - latDeg) / grid.dy;
    const int x0 = std::clamp(static_cast<int>(std::floor(x)), 0, grid.width - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(y)), 0, grid.height - 1);
    const int x1 = std::min(x0 + 1, grid.width - 1);
    const int y1 = std::min(y0 + 1, grid.height - 1);
    const double tx = std::clamp(x - x0, 0.0, 1.0);
    const double ty = std::clamp(y - y0, 0.0, 1.0);
    const auto at = [&](int ix, int iy) {
        return static_cast<double>(grid.samples[static_cast<std::size_t>(iy * grid.width + ix)]);
    };
    const double h0 = at(x0, y0) * (1.0 - tx) + at(x1, y0) * tx;
    const double h1 = at(x0, y1) * (1.0 - tx) + at(x1, y1) * tx;
    return h0 * (1.0 - ty) + h1 * ty;
}
