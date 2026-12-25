#include "StarCatalog.h"

#include <QDir>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <vector>

namespace
{
constexpr std::uint32_t kFileMagic = 0x835f040a;
constexpr std::uint32_t kFileMagicOther = 0x0a045f83;

struct Vec3
{
    double x{0.0};
    double y{0.0};
    double z{0.0};
};

Vec3 Normalize(Vec3 v)
{
    const double len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if(len <= 1e-12)
    {
        return {0.0, 0.0, 1.0};
    }
    return {v.x / len, v.y / len, v.z / len};
}

Vec3 Cross(const Vec3& a, const Vec3& b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vec3 Add(const Vec3& a, const Vec3& b)
{
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 Sub(const Vec3& a, const Vec3& b)
{
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 Mul(const Vec3& a, double s)
{
    return {a.x * s, a.y * s, a.z * s};
}

double Dot(const Vec3& a, const Vec3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

std::uint32_t ReadU32(const std::vector<std::uint8_t>& data, std::size_t& offset)
{
    if(offset + 4 > data.size())
    {
        return 0;
    }
    const std::uint32_t value = static_cast<std::uint32_t>(data[offset])
        | (static_cast<std::uint32_t>(data[offset + 1]) << 8)
        | (static_cast<std::uint32_t>(data[offset + 2]) << 16)
        | (static_cast<std::uint32_t>(data[offset + 3]) << 24);
    offset += 4;
    return value;
}

std::int32_t ReadI32(const std::vector<std::uint8_t>& data, std::size_t& offset)
{
    return static_cast<std::int32_t>(ReadU32(data, offset));
}

int SignExtend(std::uint32_t value, int bits)
{
    const std::uint32_t sign = 1u << (bits - 1);
    value &= (1u << bits) - 1u;
    if(value & sign)
    {
        value |= ~((1u << bits) - 1u);
    }
    return static_cast<int>(value);
}

float IndexToBV(std::uint8_t bv)
{
    return static_cast<float>(bv * (4.0 / 127.0) - 0.50);
}

vsg::vec4 ColorFromBV(float bv)
{
    const float t = std::clamp((bv + 0.4f) / 2.0f, 0.0f, 1.0f);
    return vsg::vec4(0.65f + 0.35f * t, 0.75f + 0.15f * (1.0f - std::abs(t - 0.45f)), 1.0f - 0.55f * t, 1.0f);
}

const Vec3 kCorners[12] = {
    {},
};

struct Icosa
{
    Vec3 corners[12];
    int triangles[20][3];
};

Icosa MakeIcosa()
{
    Icosa icosa{};
    const double g = 0.5 * (1.0 + std::sqrt(5.0));
    const double b = 1.0 / std::sqrt(1.0 + g * g);
    const double a = b * g;
    icosa.corners[0] = {a, -b, 0.0};
    icosa.corners[1] = {a, b, 0.0};
    icosa.corners[2] = {-a, b, 0.0};
    icosa.corners[3] = {-a, -b, 0.0};
    icosa.corners[4] = {0.0, a, -b};
    icosa.corners[5] = {0.0, a, b};
    icosa.corners[6] = {0.0, -a, b};
    icosa.corners[7] = {0.0, -a, -b};
    icosa.corners[8] = {-b, 0.0, a};
    icosa.corners[9] = {b, 0.0, a};
    icosa.corners[10] = {b, 0.0, -a};
    icosa.corners[11] = {-b, 0.0, -a};
    const int tris[20][3] = {
        {1, 0, 10}, {0, 1, 9}, {0, 9, 6}, {9, 8, 6}, {0, 7, 10},
        {6, 7, 0}, {7, 6, 3}, {6, 8, 3}, {11, 10, 7}, {7, 3, 11},
        {3, 2, 11}, {2, 3, 8}, {10, 11, 4}, {2, 4, 11}, {5, 4, 2},
        {2, 8, 5}, {4, 1, 10}, {4, 5, 1}, {5, 9, 1}, {8, 9, 5}
    };
    for(int i = 0; i < 20; ++i)
    {
        icosa.triangles[i][0] = tris[i][0];
        icosa.triangles[i][1] = tris[i][1];
        icosa.triangles[i][2] = tris[i][2];
    }
    return icosa;
}

struct TriangleMid
{
    Vec3 e0;
    Vec3 e1;
    Vec3 e2;
};

class GeodesicGrid
{
public:
    explicit GeodesicGrid(int maxLevel):
        m_maxLevel(std::max(1, maxLevel))
    {
        m_icosa = MakeIcosa();
        int count = 20;
        m_levels.resize(static_cast<std::size_t>(m_maxLevel));
        for(int i = 0; i < m_maxLevel; ++i)
        {
            m_levels[static_cast<std::size_t>(i)].resize(static_cast<std::size_t>(count));
            count *= 4;
        }
        for(int i = 0; i < 20; ++i)
        {
            InitTriangle(0, i,
                         m_icosa.corners[m_icosa.triangles[i][0]],
                         m_icosa.corners[m_icosa.triangles[i][1]],
                         m_icosa.corners[m_icosa.triangles[i][2]]);
        }
    }

    void Corners(int lev, int index, Vec3& h0, Vec3& h1, Vec3& h2) const
    {
        if(lev <= 0)
        {
            h0 = m_icosa.corners[m_icosa.triangles[index][0]];
            h1 = m_icosa.corners[m_icosa.triangles[index][1]];
            h2 = m_icosa.corners[m_icosa.triangles[index][2]];
            return;
        }
        const int parentLev = lev - 1;
        const int parent = index >> 2;
        const TriangleMid& t = m_levels[static_cast<std::size_t>(parentLev)][static_cast<std::size_t>(parent)];
        Vec3 c0, c1, c2;
        Corners(parentLev, parent, c0, c1, c2);
        switch(index & 3)
        {
        case 0:
            h0 = c0;
            h1 = t.e2;
            h2 = t.e1;
            break;
        case 1:
            h0 = t.e2;
            h1 = c1;
            h2 = t.e0;
            break;
        case 2:
            h0 = t.e1;
            h1 = t.e0;
            h2 = c2;
            break;
        default:
            h0 = t.e0;
            h1 = t.e1;
            h2 = t.e2;
            break;
        }
    }

private:
    void InitTriangle(int lev, int index, const Vec3& c0, const Vec3& c1, const Vec3& c2)
    {
        TriangleMid& t = m_levels[static_cast<std::size_t>(lev)][static_cast<std::size_t>(index)];
        t.e0 = Normalize(Add(c1, c2));
        t.e1 = Normalize(Add(c2, c0));
        t.e2 = Normalize(Add(c0, c1));
        const int next = lev + 1;
        if(next < m_maxLevel)
        {
            const int child = index * 4;
            InitTriangle(next, child + 0, c0, t.e2, t.e1);
            InitTriangle(next, child + 1, t.e2, c1, t.e0);
            InitTriangle(next, child + 2, t.e1, t.e0, c2);
            InitTriangle(next, child + 3, t.e0, t.e1, t.e2);
        }
    }

    int m_maxLevel{1};
    Icosa m_icosa{};
    std::vector<std::vector<TriangleMid>> m_levels;
};

struct ZoneAxes
{
    Vec3 center;
    Vec3 axis0;
    Vec3 axis1;
};

ZoneAxes MakeAxes(const Vec3& c0, const Vec3& c1, const Vec3& c2, double scale)
{
    ZoneAxes axes;
    axes.center = Normalize(Add(Add(c0, c1), c2));
    const Vec3 north{0.0, 0.0, 1.0};
    axes.axis0 = Normalize(Cross(north, axes.center));
    if(std::abs(axes.axis0.x) + std::abs(axes.axis0.y) + std::abs(axes.axis0.z) < 1e-8)
    {
        axes.axis0 = {1.0, 0.0, 0.0};
    }
    axes.axis1 = Cross(axes.center, axes.axis0);
    axes.axis0 = Mul(axes.axis0, scale);
    axes.axis1 = Mul(axes.axis1, scale);
    return axes;
}

void AccumulateScale(const Vec3& c0, const Vec3& c1, const Vec3& c2, double& scale)
{
    const Vec3 center = Normalize(Add(Add(c0, c1), c2));
    const Vec3 north{0.0, 0.0, 1.0};
    Vec3 axis0 = Normalize(Cross(north, center));
    if(std::abs(axis0.x) + std::abs(axis0.y) + std::abs(axis0.z) < 1e-8)
    {
        axis0 = {1.0, 0.0, 0.0};
    }
    const Vec3 axis1 = Cross(center, axis0);
    const Vec3 corners[3] = {c0, c1, c2};
    for(const auto& corner : corners)
    {
        const Vec3 delta = Sub(corner, center);
        const double mu0 = Dot(delta, axis0);
        const double mu1 = Dot(delta, axis1);
        const double denom = std::max(1e-12, 1.0 - mu0 * mu0 - mu1 * mu1);
        const double f = 1.0 / std::sqrt(denom);
        scale = std::max(scale, std::abs(mu0) * f);
        scale = std::max(scale, std::abs(mu1) * f);
    }
}

struct DecodedStar
{
    int x0{0};
    int x1{0};
    int mag{0};
    std::uint8_t bv{0};
    int hip{-1};
};

DecodedStar DecodeStar(int type, const std::uint8_t* d)
{
    DecodedStar star;
    if(type == 0)
    {
        const std::uint32_t hip = static_cast<std::uint32_t>(d[0])
            | (static_cast<std::uint32_t>(d[1]) << 8)
            | (static_cast<std::uint32_t>(d[2]) << 16);
        star.hip = SignExtend(hip, 24);
        star.x0 = static_cast<int>(static_cast<std::uint32_t>(d[4])
            | (static_cast<std::uint32_t>(d[5]) << 8)
            | (static_cast<std::uint32_t>(d[6]) << 16)
            | (static_cast<std::uint32_t>(d[7]) << 24));
        star.x1 = static_cast<int>(static_cast<std::uint32_t>(d[8])
            | (static_cast<std::uint32_t>(d[9]) << 8)
            | (static_cast<std::uint32_t>(d[10]) << 16)
            | (static_cast<std::uint32_t>(d[11]) << 24));
        star.bv = d[12];
        star.mag = d[13];
        return star;
    }
    if(type == 1)
    {
        const std::uint32_t x0 = static_cast<std::uint32_t>(d[0])
            | (static_cast<std::uint32_t>(d[1]) << 8)
            | ((static_cast<std::uint32_t>(d[2]) & 0xF) << 16);
        const std::uint32_t x1 = (static_cast<std::uint32_t>(d[2]) >> 4)
            | (static_cast<std::uint32_t>(d[3]) << 4)
            | (static_cast<std::uint32_t>(d[4]) << 12);
        star.x0 = SignExtend(x0, 20);
        star.x1 = SignExtend(x1, 20);
        star.bv = static_cast<std::uint8_t>((d[8] >> 4) | ((d[9] & 0x7) << 4));
        star.mag = d[9] >> 3;
        return star;
    }
    const std::uint32_t x0 = static_cast<std::uint32_t>(d[0])
        | (static_cast<std::uint32_t>(d[1]) << 8)
        | ((static_cast<std::uint32_t>(d[2]) & 0x3) << 16);
    const std::uint32_t x1 = (static_cast<std::uint32_t>(d[2]) >> 2)
        | (static_cast<std::uint32_t>(d[3]) << 6)
        | ((static_cast<std::uint32_t>(d[4]) & 0xF) << 14);
    star.x0 = SignExtend(x0, 18);
    star.x1 = SignExtend(x1, 18);
    star.bv = static_cast<std::uint8_t>((d[4] >> 4) | ((d[5] & 0x7) << 4));
    star.mag = d[5] >> 3;
    return star;
}

int StarSize(int type)
{
    if(type == 0) return 28;
    if(type == 1) return 10;
    return 6;
}

int MaxPosVal(int type)
{
    if(type == 0) return 0x7FFFFFFF;
    if(type == 1) return (1 << 19) - 1;
    return (1 << 17) - 1;
}
}

bool StarCatalog::Load(const std::string& starsDir)
{
    m_stars.clear();
    m_constellations.clear();
    m_names.clear();
    m_boundaries.clear();
    m_hipPos.clear();
    m_loaded = false;

    QDir dir(QString::fromStdString(starsDir));
    const auto files = dir.entryInfoList(QStringList() << "*.cat", QDir::Files, QDir::Name);
    for(const auto& file : files)
    {
        LoadCat(file.absoluteFilePath().toStdString());
    }
    LoadConstellations((dir.filePath("constellations")).toStdString());
    LoadNames((dir.filePath("names")).toStdString());
    LoadBoundaries((dir.filePath("boundaries")).toStdString());
    m_loaded = !m_stars.empty();
    return m_loaded;
}

bool StarCatalog::LoadCat(const std::string& path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if(!in)
    {
        return false;
    }
    const auto bytes = static_cast<std::streamsize>(in.tellg());
    if(bytes < 32)
    {
        return false;
    }
    std::vector<std::uint8_t> data(static_cast<std::size_t>(bytes));
    in.seekg(0);
    if(!in.read(reinterpret_cast<char*>(data.data()), bytes) || in.gcount() != bytes)
    {
        return false;
    }

    std::size_t offset = 0;
    const std::uint32_t magic = ReadU32(data, offset);
    if(magic != kFileMagic && magic != kFileMagicOther)
    {
        return false;
    }
    const int type = static_cast<int>(ReadU32(data, offset));
    const int major = static_cast<int>(ReadU32(data, offset));
    ReadU32(data, offset);
    const int level = static_cast<int>(ReadU32(data, offset));
    if(major > 0 || type < 0 || type > 2 || level < 0 || level > 6)
    {
        return false;
    }

    const int magMin = ReadI32(data, offset);
    const int magRange = ReadI32(data, offset);
    const int magSteps = std::max(1, ReadI32(data, offset));
    const int zoneCount = 20 << (level * 2);
    if(offset + static_cast<std::size_t>(zoneCount) * 4 > data.size())
    {
        return false;
    }

    std::vector<std::uint32_t> counts(static_cast<std::size_t>(zoneCount));
    std::uint32_t starCount = 0;
    for(int i = 0; i < zoneCount; ++i)
    {
        counts[static_cast<std::size_t>(i)] = ReadU32(data, offset);
        starCount += counts[static_cast<std::size_t>(i)];
    }

    const int starSize = StarSize(type);
    if(offset + static_cast<std::size_t>(starCount) * static_cast<std::size_t>(starSize) > data.size())
    {
        return false;
    }

    GeodesicGrid grid(std::max(1, level));
    double scale = 0.0;
    for(int zone = 0; zone < zoneCount; ++zone)
    {
        Vec3 c0, c1, c2;
        grid.Corners(level, zone, c0, c1, c2);
        AccumulateScale(c0, c1, c2, scale);
    }
    scale /= static_cast<double>(MaxPosVal(type));

    m_stars.reserve(m_stars.size() + starCount);
    for(int zone = 0; zone < zoneCount; ++zone)
    {
        Vec3 c0, c1, c2;
        grid.Corners(level, zone, c0, c1, c2);
        const ZoneAxes axes = MakeAxes(c0, c1, c2, scale);
        for(std::uint32_t i = 0; i < counts[static_cast<std::size_t>(zone)]; ++i)
        {
            const DecodedStar decoded = DecodeStar(type, data.data() + offset);
            offset += static_cast<std::size_t>(starSize);
            Vec3 pos = axes.center;
            pos = Add(pos, Mul(axes.axis0, static_cast<double>(decoded.x0)));
            pos = Add(pos, Mul(axes.axis1, static_cast<double>(decoded.x1)));
            pos = Normalize(pos);

            StarSample sample;
            sample.j2000 = vsg::dvec3(pos.x, pos.y, pos.z);
            sample.mag = static_cast<float>(0.001 * magMin + decoded.mag * (0.001 * magRange) / magSteps);
            sample.color = ColorFromBV(IndexToBV(decoded.bv));
            sample.hip = decoded.hip;
            m_stars.push_back(sample);
            if(decoded.hip > 0)
            {
                m_hipPos[decoded.hip] = sample.j2000;
            }
        }
    }
    return true;
}

bool StarCatalog::LoadConstellations(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if(!in)
    {
        return false;
    }
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::size_t offset = 0;
    while(offset < data.size())
    {
        while(offset < data.size() && data[offset] != '>')
        {
            ++offset;
        }
        if(offset >= data.size())
        {
            break;
        }
        ++offset;
        if(offset + 4 > data.size())
        {
            break;
        }
        const int count = ReadI32(data, offset) * 2;
        if(count <= 0 || offset + static_cast<std::size_t>(count) * 4 > data.size())
        {
            break;
        }
        std::vector<int> hips(static_cast<std::size_t>(count));
        for(int i = 0; i < count; ++i)
        {
            hips[static_cast<std::size_t>(i)] = ReadI32(data, offset);
        }
        for(int i = 0; i + 1 < count; i += 2)
        {
            m_constellations.push_back({hips[static_cast<std::size_t>(i)], hips[static_cast<std::size_t>(i + 1)]});
        }
    }
    return !m_constellations.empty();
}

bool StarCatalog::LoadNames(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if(!in)
    {
        return false;
    }
    m_names.clear();
    while(in)
    {
        std::int32_t hip = 0;
        in.read(reinterpret_cast<char*>(&hip), sizeof(hip));
        if(!in)
        {
            break;
        }
        std::string name;
        char ch = 0;
        while(in.read(&ch, 1))
        {
            if(ch == '>')
            {
                break;
            }
            name.push_back(ch);
        }
        if(!name.empty())
        {
            m_names.push_back({static_cast<int>(hip), name});
        }
    }
    return !m_names.empty();
}

bool StarCatalog::LoadBoundaries(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if(!in)
    {
        return false;
    }
    m_boundaries.clear();
    while(in)
    {
        std::int32_t count = 0;
        in.read(reinterpret_cast<char*>(&count), sizeof(count));
        if(!in || count <= 0)
        {
            break;
        }
        std::vector<double> data(static_cast<std::size_t>(count) * 2);
        in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size() * sizeof(double)));
        if(!in)
        {
            break;
        }
        BoundaryStrip strip;
        strip.j2000.reserve(static_cast<std::size_t>(count));
        for(int i = 0; i < count; ++i)
        {
            const double ra = data[static_cast<std::size_t>(i) * 2] * 3.14159265358979323846 / 12.0;
            const double dec = data[static_cast<std::size_t>(i) * 2 + 1] * 3.14159265358979323846 / 180.0;
            strip.j2000.emplace_back(std::cos(ra) * std::cos(dec), std::sin(ra) * std::cos(dec), std::sin(dec));
        }
        if(strip.j2000.size() >= 2)
        {
            m_boundaries.push_back(std::move(strip));
        }
    }
    return !m_boundaries.empty();
}
