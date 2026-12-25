#include "TerrainHeight.h"
#include <ISceneCore.h>

#include <QFile>
#include <QFileInfo>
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
};

std::mutex g_mutex;
HeightGrid g_grid;
bool g_tried{false};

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

bool LoadGeoTiff(const QString& path, HeightGrid& grid)
{
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly))
    {
        return false;
    }
    const QByteArray bytes = file.readAll();
    if(bytes.size() < 8)
    {
        return false;
    }
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.constData());
    const bool le = data[0] == 'I' && data[1] == 'I';
    if(!le && !(data[0] == 'M' && data[1] == 'M'))
    {
        return false;
    }
    const std::uint32_t ifd = ReadU32(data + 4, le);
    if(ifd + 2 > static_cast<std::uint32_t>(bytes.size()))
    {
        return false;
    }
    const std::uint16_t entries = ReadU16(data + ifd, le);
    int width = 0;
    int height = 0;
    int bits = 8;
    int samples = 1;
    int format = 1;
    int compression = 1;
    std::uint32_t stripOffset = 0;
    std::uint32_t stripCount = 0;
    double scaleX = 0.0;
    double scaleY = 0.0;
    double tieX = 0.0;
    double tieY = 0.0;
    bool haveScale = false;
    bool haveTie = false;

    auto readDoubles = [&](std::uint32_t offset, int count, std::vector<double>& out) {
        out.resize(static_cast<std::size_t>(count));
        for(int i = 0; i < count; ++i)
        {
            const std::uint32_t at = offset + static_cast<std::uint32_t>(i * 8);
            if(at + 8 > static_cast<std::uint32_t>(bytes.size()))
            {
                return false;
            }
            std::uint64_t bits64 = 0;
            if(le)
            {
                for(int b = 0; b < 8; ++b)
                {
                    bits64 |= static_cast<std::uint64_t>(data[at + b]) << (8 * b);
                }
            }
            else
            {
                for(int b = 0; b < 8; ++b)
                {
                    bits64 = (bits64 << 8) | data[at + b];
                }
            }
            double value = 0.0;
            std::memcpy(&value, &bits64, sizeof(double));
            out[static_cast<std::size_t>(i)] = value;
        }
        return true;
    };

    for(std::uint16_t i = 0; i < entries; ++i)
    {
        const std::uint32_t at = ifd + 2 + static_cast<std::uint32_t>(i) * 12;
        if(at + 12 > static_cast<std::uint32_t>(bytes.size()))
        {
            return false;
        }
        const std::uint16_t tag = ReadU16(data + at, le);
        const std::uint16_t type = ReadU16(data + at + 2, le);
        const std::uint32_t count = ReadU32(data + at + 4, le);
        const std::uint32_t value = ReadU32(data + at + 8, le);
        auto shortValue = [&]() {
            return type == 3 ? static_cast<int>(le ? (value & 0xffff) : (value >> 16)) : static_cast<int>(value);
        };
        if(tag == 256) width = shortValue();
        else if(tag == 257) height = shortValue();
        else if(tag == 258) bits = shortValue();
        else if(tag == 259) compression = shortValue();
        else if(tag == 277) samples = shortValue();
        else if(tag == 339) format = shortValue();
        else if(tag == 273)
        {
            stripCount = count;
            if(count == 1 && type == 3)
            {
                stripOffset = static_cast<std::uint32_t>(shortValue());
            }
            else if(count == 1)
            {
                stripOffset = value;
            }
            else if(type == 4 && value + 4 <= static_cast<std::uint32_t>(bytes.size()))
            {
                stripOffset = ReadU32(data + value, le);
            }
        }
        else if(tag == 33550 && type == 12 && count >= 2)
        {
            std::vector<double> scales;
            if(readDoubles(value, static_cast<int>(count), scales))
            {
                scaleX = scales[0];
                scaleY = scales[1];
                haveScale = true;
            }
        }
        else if(tag == 33922 && type == 12 && count >= 6)
        {
            std::vector<double> ties;
            if(readDoubles(value, static_cast<int>(count), ties))
            {
                tieX = ties[3];
                tieY = ties[4];
                haveTie = true;
            }
        }
    }

    if(width < 2 || height < 2 || samples != 1 || compression != 1 || stripOffset == 0)
    {
        return false;
    }
    const int bytesPer = bits / 8;
    if(bytesPer <= 0)
    {
        return false;
    }
    const std::size_t need = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(bytesPer);
    if(stripOffset + need > static_cast<std::size_t>(bytes.size()))
    {
        return false;
    }

    grid.width = width;
    grid.height = height;
    grid.samples.resize(static_cast<std::size_t>(width * height));
    const std::uint8_t* src = data + stripOffset;
    for(int i = 0; i < width * height; ++i)
    {
        const std::uint8_t* p = src + i * bytesPer;
        float heightValue = 0.0f;
        if(format == 3 && bits == 32)
        {
            std::uint32_t raw = ReadU32(p, le);
            std::memcpy(&heightValue, &raw, sizeof(float));
        }
        else if(bits == 16)
        {
            const auto raw = static_cast<std::int16_t>(ReadU16(p, le));
            heightValue = static_cast<float>(raw);
        }
        else if(bits == 32 && format == 2)
        {
            heightValue = static_cast<float>(static_cast<std::int32_t>(ReadU32(p, le)));
        }
        else if(bits == 8)
        {
            heightValue = static_cast<float>(p[0]);
        }
        else
        {
            return false;
        }
        grid.samples[static_cast<std::size_t>(i)] = heightValue;
    }
    if(haveScale && haveTie)
    {
        grid.west = tieX;
        grid.north = tieY;
        grid.dx = scaleX;
        grid.dy = scaleY;
    }
    else
    {
        grid.west = -180.0;
        grid.north = 90.0;
        grid.dx = 360.0 / static_cast<double>(width - 1);
        grid.dy = 180.0 / static_cast<double>(height - 1);
    }
    grid.ready = true;
    return true;
}

void EnsureGrid()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if(g_tried)
    {
        return;
    }
    g_tried = true;
    const QString root = QString::fromStdString(GetDataPath()) + "Earth/";
    const QStringList candidates{
        root + "height.f32",
        root + "dem.tif",
        root + "height.tif",
        root + "etopo.tif"
    };
    const QString etopoBin = root + "etopo10_ice_g_i2.bin";
    if(QFileInfo::exists(etopoBin))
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
                return;
            }
        }
    }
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
    double lon = lonDeg;
    while(lon < g_grid.west)
    {
        lon += 360.0;
    }
    while(lon >= g_grid.west + 360.0)
    {
        lon -= 360.0;
    }
    const double x = (lon - g_grid.west) / g_grid.dx;
    const double y = (g_grid.north - latDeg) / g_grid.dy;
    const int x0 = std::clamp(static_cast<int>(std::floor(x)), 0, g_grid.width - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(y)), 0, g_grid.height - 1);
    const int x1 = std::min(x0 + 1, g_grid.width - 1);
    const int y1 = std::min(y0 + 1, g_grid.height - 1);
    const double tx = std::clamp(x - x0, 0.0, 1.0);
    const double ty = std::clamp(y - y0, 0.0, 1.0);
    const auto at = [&](int ix, int iy) {
        return static_cast<double>(g_grid.samples[static_cast<std::size_t>(iy * g_grid.width + ix)]);
    };
    const double h0 = at(x0, y0) * (1.0 - tx) + at(x1, y0) * tx;
    const double h1 = at(x0, y1) * (1.0 - tx) + at(x1, y1) * tx;
    return h0 * (1.0 - ty) + h1 * ty;
}
