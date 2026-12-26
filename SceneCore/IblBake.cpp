#include "IblFormat.h"
#include "SceneConstants.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <thread>
#include <vector>

namespace
{
constexpr double Pi = VMapConstants::Pi;
constexpr unsigned SourceSize = 256;
constexpr unsigned DiffuseSamples = 1024;
constexpr unsigned BrdfSamples = 2048;
static_assert(IblFormat::SpecularSize == (1u << (IblFormat::Levels - 1)));

struct Vec3
{
    double x{}, y{}, z{};
    Vec3 operator+(Vec3 b) const { return {x + b.x, y + b.y, z + b.z}; }
    Vec3 operator-(Vec3 b) const { return {x - b.x, y - b.y, z - b.z}; }
    Vec3 operator*(double s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(double s) const { return *this * (1.0 / s); }
    Vec3& operator+=(Vec3 b) { *this = *this + b; return *this; }
};

double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 normalized(Vec3 v) { return v / std::sqrt(dot(v, v)); }
Vec3 mix(Vec3 a, Vec3 b, double t) { return a * (1.0 - t) + b * t; }
double clamp(double x) { return std::clamp(x, 0.0, 1.0); }
double smooth(double a, double b, double x)
{
    const double t = clamp((x - a) / (b - a));
    return t * t * (3.0 - 2.0 * t);
}
double luminance(Vec3 c) { return dot(c, {0.2126, 0.7152, 0.0722}); }

template<class Function> void forRows(unsigned count, Function function)
{
    const unsigned workers = std::min({8u, std::max(1u, std::thread::hardware_concurrency()), count});
    std::atomic<unsigned> next{0};
    std::vector<std::jthread> threads;
    for (unsigned i = 0; i < workers; ++i)
        threads.emplace_back([&]
        {
            for (unsigned row = next.fetch_add(1); row < count; row = next.fetch_add(1))
                function(row);
        });
}

std::uint32_t hash(std::uint32_t x)
{
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}

double noise(Vec3 p)
{
    const int x = static_cast<int>(std::floor(p.x));
    const int y = static_cast<int>(std::floor(p.y));
    const int z = static_cast<int>(std::floor(p.z));
    Vec3 f = p - Vec3{double(x), double(y), double(z)};
    // Quintic interpolation gives smooth gradients and no lattice edges in reflections.
    const auto fade = [](double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); };
    f = {fade(f.x), fade(f.y), fade(f.z)};
    double result = 0.0;
    for (unsigned i = 0; i < 8; ++i)
    {
        const unsigned dx = i & 1u, dy = (i >> 1) & 1u, dz = (i >> 2) & 1u;
        const auto key = std::uint32_t(x + int(dx)) * 0x8da6b343u ^
            std::uint32_t(y + int(dy)) * 0xd8163841u ^ std::uint32_t(z + int(dz)) * 0xcb1ab31fu;
        const double value = double(hash(key) >> 8) / 16777215.0;
        result += value * (dx ? f.x : 1.0 - f.x) * (dy ? f.y : 1.0 - f.y) * (dz ? f.z : 1.0 - f.z);
    }
    return result;
}

Vec3 environment(Vec3 d, bool dusk)
{
    const double z = d.z;
    const double azimuthSun = std::max(d.x, 0.0);
    const double horizon = std::exp(-std::abs(z) * (dusk ? 8.0 : 5.0));
    const Vec3 solar = normalized(dusk ? Vec3{1.0, 0.0, 0.035} : Vec3{0.76, 0.0, 0.65});
    const double sunCos = clamp(dot(d, solar));
    const double sunDistance = std::max(0.0, 1.0 - sunCos);
    Vec3 sky;
    if (dusk)
    {
        sky = mix({0.045, 0.065, 0.18}, {0.26, 0.13, 0.20}, horizon);
        const double warm = horizon * (0.50 + 0.50 * azimuthSun * azimuthSun);
        sky = mix(sky, {0.68, 0.235, 0.075}, warm);
        sky += Vec3{1.10, 0.50, 0.20} * std::exp(-sunDistance / 0.10);
        sky += Vec3{0.12, 0.05, 0.025} * std::exp(-sunDistance / 0.30);
    }
    else
    {
        sky = mix({0.20, 0.36, 0.60}, {0.43, 0.49, 0.58}, horizon);
        // A broad HDR sky region supplies directionality without an independent specular sun point.
        sky += Vec3{1.45, 1.25, 0.95} * std::exp(-sunDistance / 0.10);
        sky += Vec3{0.12, 0.10, 0.07} * std::exp(-sunDistance / 0.30);
    }

    const Vec3 cloudPoint{d.x * 4.8 / (0.22 + std::max(z, 0.0)),
        d.y * 4.8 / (0.22 + std::max(z, 0.0)), 2.7 + z * 1.4};
    const double broad = 0.64 * noise(cloudPoint) + 0.36 * noise(cloudPoint * 2.21 + Vec3{4.1, 1.7, 8.3});
    const double detail = noise(cloudPoint * 5.13 + Vec3{8.7, 3.9, 0.6});
    const double cloud = smooth(0.53, 0.72, broad + 0.09 * (detail - 0.5)) * smooth(0.01, 0.14, z);
    const double silver = std::exp(-sunDistance / 0.11) * 0.14;
    Vec3 cloudColor = dusk ? mix({0.10, 0.11, 0.21}, {0.67, 0.25, 0.105},
        horizon * (0.45 + 0.55 * azimuthSun)) :
        Vec3{0.50 + silver, 0.54 + silver, 0.60 + silver};
    cloudColor = cloudColor * (0.82 + 0.23 * detail);
    sky = mix(sky, cloudColor, cloud * 0.72);

    const double land = noise(d * 8.7 + Vec3{7.1, 2.8, 4.6});
    const double grain = noise(d * 31.3 + Vec3{0.7, 9.4, 2.3});
    Vec3 ground = mix({0.047, 0.055, 0.045}, {0.12, 0.105, 0.078}, land);
    ground = ground * (0.87 + 0.23 * grain);
    if (dusk)
        ground = Vec3{ground.x * 0.64, ground.y * 0.51, ground.z * 0.50};
    // The horizon has a finite atmospheric blend instead of a hard upper/lower hemisphere edge.
    return mix(ground, sky, smooth(-0.065, 0.025, z));
}

Vec3 cubeDirection(unsigned face, double s, double t)
{
    switch (face)
    {
    case 0: return normalized({ 1.0, -t, -s});
    case 1: return normalized({-1.0, -t,  s});
    case 2: return normalized({ s,  1.0,  t});
    case 3: return normalized({ s, -1.0, -t});
    case 4: return normalized({ s, -t,  1.0});
    default:return normalized({-s, -t, -1.0});
    }
}

struct Address { unsigned face; double u, v; };
Address cubeAddress(Vec3 d)
{
    const double x = std::abs(d.x), y = std::abs(d.y), z = std::abs(d.z);
    unsigned face;
    double s, t, axis;
    if (x >= y && x >= z)
    {
        face = d.x >= 0.0 ? 0u : 1u; axis = x;
        s = d.x >= 0.0 ? -d.z : d.z; t = -d.y;
    }
    else if (y >= z)
    {
        face = d.y >= 0.0 ? 2u : 3u; axis = y;
        s = d.x; t = d.y >= 0.0 ? d.z : -d.z;
    }
    else
    {
        face = d.z >= 0.0 ? 4u : 5u; axis = z;
        s = d.z >= 0.0 ? d.x : -d.x; t = -d.y;
    }
    return {face, 0.5 + 0.5 * s / axis, 0.5 + 0.5 * t / axis};
}

struct CubeLevel
{
    unsigned size;
    std::vector<Vec3> pixels;
    explicit CubeLevel(unsigned n) : size(n), pixels(6ull * n * n) {}
    Vec3& at(unsigned face, unsigned x, unsigned y) { return pixels[(face * size + y) * size + x]; }
    Vec3 at(unsigned face, unsigned x, unsigned y) const { return pixels[(face * size + y) * size + x]; }

    Vec3 edgeTexel(unsigned face, int x, int y) const
    {
        if (x >= 0 && y >= 0 && x < int(size) && y < int(size))
            return at(face, unsigned(x), unsigned(y));
        const Address a = cubeAddress(cubeDirection(face, 2.0 * (x + 0.5) / size - 1.0,
            2.0 * (y + 0.5) / size - 1.0));
        return at(a.face, std::min(unsigned(a.u * size), size - 1), std::min(unsigned(a.v * size), size - 1));
    }

    Vec3 sample(Vec3 direction) const
    {
        const Address a = cubeAddress(direction);
        const double x = a.u * size - 0.5, y = a.v * size - 0.5;
        const int ix = int(std::floor(x)), iy = int(std::floor(y));
        return mix(mix(edgeTexel(a.face, ix, iy), edgeTexel(a.face, ix + 1, iy), x - ix),
            mix(edgeTexel(a.face, ix, iy + 1), edgeTexel(a.face, ix + 1, iy + 1), x - ix), y - iy);
    }
};
using Cube = std::vector<CubeLevel>;

double cubeWeight(unsigned x, unsigned y, unsigned size)
{
    const double s = 2.0 * (x + 0.5) / size - 1.0, t = 2.0 * (y + 0.5) / size - 1.0;
    const double r = 1.0 + s * s + t * t;
    return 1.0 / (r * std::sqrt(r));
}

Cube sourceEnvironment(bool dusk)
{
    Cube cube;
    cube.reserve(9);
    cube.emplace_back(SourceSize);
    forRows(6 * SourceSize, [&](unsigned row)
    {
        const unsigned face = row / SourceSize, y = row % SourceSize;
        for (unsigned x = 0; x < SourceSize; ++x)
            cube[0].at(face, x, y) = environment(cubeDirection(face,
                2.0 * (x + 0.5) / SourceSize - 1.0, 2.0 * (y + 0.5) / SourceSize - 1.0), dusk);
    });
    for (unsigned size = SourceSize / 2; size; size /= 2)
    {
        const auto& previous = cube.back();
        cube.emplace_back(size);
        auto& level = cube.back();
        forRows(6 * size, [&](unsigned row)
        {
            const unsigned face = row / size, y = row % size;
            for (unsigned x = 0; x < size; ++x)
            {
                Vec3 sum{};
                double weight = 0.0;
                for (unsigned i = 0; i < 4; ++i)
                {
                    const unsigned sx = 2 * x + (i & 1u), sy = 2 * y + (i >> 1);
                    const double w = cubeWeight(sx, sy, previous.size);
                    sum += previous.at(face, sx, sy) * w; weight += w;
                }
                level.at(face, x, y) = sum / weight;
            }
        });
    }
    return cube;
}

Vec3 sampleSource(const Cube& source, Vec3 direction, double lod)
{
    lod = std::clamp(lod, 0.0, double(source.size() - 1));
    const unsigned low = unsigned(lod), high = std::min(low + 1, unsigned(source.size() - 1));
    const Vec3 first = source[low].sample(direction);
    return high == low ? first : mix(first, source[high].sample(direction), lod - low);
}

double radicalInverse(std::uint32_t n)
{
    n = (n << 16) | (n >> 16);
    n = ((n & 0x55555555u) << 1) | ((n & 0xaaaaaaaau) >> 1);
    n = ((n & 0x33333333u) << 2) | ((n & 0xccccccccu) >> 2);
    n = ((n & 0x0f0f0f0fu) << 4) | ((n & 0xf0f0f0f0u) >> 4);
    n = ((n & 0x00ff00ffu) << 8) | ((n & 0xff00ff00u) >> 8);
    return double(n) / 4294967296.0;
}

struct FilterSample { Vec3 direction; double weight, lod; };
std::vector<FilterSample> filterSamples(unsigned count, double roughness, bool diffuse)
{
    std::vector<FilterSample> samples;
    samples.reserve(count);
    const double alpha2 = std::pow(roughness, 4.0);
    const double texelOmega = 4.0 * Pi / (6.0 * SourceSize * SourceSize);
    for (unsigned i = 0; i < count; ++i)
    {
        const double u = (i + 0.5) / count, phi = 2.0 * Pi * radicalInverse(i);
        if (diffuse)
        {
            const double r = std::sqrt(u), z = std::sqrt(1.0 - u);
            const double omega = Pi / (count * z);
            samples.push_back({{r * std::cos(phi), r * std::sin(phi), z}, 1.0,
                std::max(0.0, 0.5 * std::log2(omega / texelOmega))});
        }
        else
        {
            const double nh = std::sqrt((1.0 - u) / (1.0 + (alpha2 - 1.0) * u));
            const double sinH = std::sqrt(std::max(0.0, 1.0 - nh * nh));
            const Vec3 h{sinH * std::cos(phi), sinH * std::sin(phi), nh};
            const Vec3 l = h * (2.0 * nh) - Vec3{0.0, 0.0, 1.0};
            if (l.z <= 0.0) continue;
            const double denominator = nh * nh * (alpha2 - 1.0) + 1.0;
            const double pdf = alpha2 / (4.0 * Pi * denominator * denominator);
            const double omega = 1.0 / (count * pdf);
            samples.push_back({l, l.z, std::max(0.0, 0.5 * std::log2(omega / texelOmega))});
        }
    }
    return samples;
}

Vec3 convolve(const Cube& source, Vec3 n, const std::vector<FilterSample>& samples)
{
    const Vec3 tangent = normalized(cross(std::abs(n.z) < 0.999 ? Vec3{0.0, 0.0, 1.0} : Vec3{0.0, 1.0, 0.0}, n));
    const Vec3 bitangent = cross(n, tangent);
    Vec3 sum{};
    double weight = 0.0;
    for (const auto& sample : samples)
    {
        const auto d = sample.direction;
        sum += sampleSource(source, tangent * d.x + bitangent * d.y + n * d.z, sample.lod) * sample.weight;
        weight += sample.weight;
    }
    return sum / weight; // Cosine importance sampling stores E/pi, not E or an extra Lambert factor.
}

CubeLevel filteredLevel(const Cube& source, unsigned size, const std::vector<FilterSample>& samples)
{
    CubeLevel result(size);
    forRows(6 * size, [&](unsigned row)
    {
        const unsigned face = row / size, y = row % size;
        for (unsigned x = 0; x < size; ++x)
        {
            const Vec3 n = cubeDirection(face, 2.0 * (x + 0.5) / size - 1.0, 2.0 * (y + 0.5) / size - 1.0);
            result.at(face, x, y) = samples.empty() ? sampleSource(source, n, 0.0) : convolve(source, n, samples);
        }
    });
    return result;
}

std::vector<std::array<double, 2>> brdfLut()
{
    struct Disk { double x, y, rim; };
    std::array<Disk, BrdfSamples> disk{};
    for (unsigned i = 0; i < BrdfSamples; ++i)
    {
        const double r = std::sqrt((i + 0.5) / BrdfSamples), phi = 2.0 * Pi * radicalInverse(i);
        disk[i] = {r * std::cos(phi), r * std::sin(phi), std::sqrt(std::max(0.0, 1.0 - r * r * std::cos(phi) * std::cos(phi)))};
    }
    const unsigned size = IblFormat::BrdfSize;
    std::vector<std::array<double, 2>> result(size * size);
    forRows(size, [&](unsigned y)
    {
        const double roughness = (y + 0.5) / size, alpha = roughness * roughness, alpha2 = alpha * alpha;
        for (unsigned x = 0; x < size; ++x)
        {
            const double nv = (x + 0.5) / size;
            const Vec3 v{std::sqrt(1.0 - nv * nv), 0.0, nv};
            const Vec3 vh = normalized({alpha * v.x, 0.0, nv});
            const double s = 0.5 * (1.0 + vh.z);
            const double lambdaV = std::sqrt(alpha2 + (1.0 - alpha2) * nv * nv);
            double a = 0.0, b = 0.0;
            for (const auto& point : disk)
            {
                // GGX visible-normal sampling keeps the grazing-angle integral bounded and low-noise.
                const double t2 = (1.0 - s) * point.rim + s * point.y;
                const double t3 = std::sqrt(std::max(0.0, 1.0 - point.x * point.x - t2 * t2));
                const Vec3 h = normalized({alpha * (-t2 * vh.z + t3 * vh.x), alpha * point.x,
                    std::max(0.0, t2 * vh.x + t3 * vh.z)});
                const double vDotH = clamp(dot(v, h));
                const Vec3 l = h * (2.0 * vDotH) - v;
                if (l.z <= 0.0) continue;
                const double lambdaL = std::sqrt(alpha2 + (1.0 - alpha2) * l.z * l.z);
                const double visibility = l.z * (nv + lambdaV) / (l.z * lambdaV + nv * lambdaL);
                const double fresnel = std::pow(1.0 - vDotH, 5.0);
                a += (1.0 - fresnel) * visibility;
                b += fresnel * visibility;
            }
            result[y * size + x] = {a / BrdfSamples, b / BrdfSamples};
        }
    });
    return result;
}

std::uint16_t half(float value)
{
    const auto bits = std::bit_cast<std::uint32_t>(value);
    const auto sign = std::uint16_t((bits >> 16) & 0x8000u);
    const int exponent = int((bits >> 23) & 255u) - 127 + 15;
    const auto mantissa = bits & 0x7fffffu;
    if (exponent <= 0)
    {
        if (exponent < -10) return sign;
        const auto m = mantissa | 0x800000u;
        const unsigned shift = unsigned(14 - exponent);
        return sign | std::uint16_t((m + ((1u << (shift - 1)) - 1u) + ((m >> shift) & 1u)) >> shift);
    }
    return sign | std::uint16_t((unsigned(exponent) << 10) + ((mantissa + 0xfffu + ((mantissa >> 13) & 1u)) >> 13));
}

double unhalf(std::uint16_t value)
{
    const unsigned exponent = (value >> 10) & 31u, mantissa = value & 1023u;
    const double result = exponent ? std::ldexp(1.0 + mantissa / 1024.0, int(exponent) - 15) : std::ldexp(double(mantissa), -24);
    return value & 0x8000u ? -result : result;
}

struct Writer
{
    std::vector<std::uint8_t> bytes;
    bool valid{true};
    void u32(std::uint32_t value)
    {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(std::uint8_t(value >> (i * 8)));
    }
    void f16(double value)
    {
        if (!std::isfinite(value) || value < 0.0 || value > 65504.0)
        {
            valid = false;
            value = 0.0;
        }
        const auto encoded = half(float(value));
        const double decoded = unhalf(encoded);
        valid &= (encoded & 0x7c00u) != 0x7c00u && std::abs(decoded - value) <= 3.1e-8 + value * 0.0006;
        bytes.push_back(std::uint8_t(encoded)); bytes.push_back(std::uint8_t(encoded >> 8));
    }
    void cube(const CubeLevel& level)
    {
        for (Vec3 color : level.pixels)
        {
            f16(color.x); f16(color.y); f16(color.z); f16(1.0);
        }
    }
};

struct Statistics { double mean{}, peak{}, minimum{std::numeric_limits<double>::max()}; bool valid{true}; };
Statistics statistics(const CubeLevel& level)
{
    Statistics s;
    double weight = 0.0;
    for (unsigned face = 0; face < 6; ++face)
        for (unsigned y = 0; y < level.size; ++y)
            for (unsigned x = 0; x < level.size; ++x)
            {
                const Vec3 c = level.at(face, x, y);
                const double w = cubeWeight(x, y, level.size);
                s.mean += luminance(c) * w; weight += w;
                for (double channel : {c.x, c.y, c.z})
                {
                    s.valid &= std::isfinite(channel) && channel >= 0.0 && channel <= 65504.0;
                    s.minimum = std::min(s.minimum, channel); s.peak = std::max(s.peak, channel);
                }
            }
    s.mean /= weight;
    return s;
}

bool bakeEnvironment(Writer& output, bool dusk)
{
    const Cube source = sourceEnvironment(dusk);
    const auto cosineSamples = filterSamples(DiffuseSamples, 1.0, true);
    const auto diffuse = filteredLevel(source, IblFormat::DiffuseSize, cosineSamples);
    const auto diffuseStats = statistics(diffuse);
    output.cube(diffuse);
    std::array<double, IblFormat::Levels> peaks{};
    double lastMean = 0.0;
    for (unsigned level = 0, size = IblFormat::SpecularSize; level < IblFormat::Levels; ++level, size /= 2)
    {
        const double roughness = double(level) / (IblFormat::Levels - 1);
        const unsigned count = level < 2 ? 1024u : (level == 2 ? 1536u : 2048u);
        const auto samples = level ? filterSamples(count, roughness, false) : std::vector<FilterSample>{};
        const auto filtered = filteredLevel(source, size, samples);
        const auto stats = statistics(filtered);
        if (!stats.valid) return false;
        peaks[level] = stats.peak; lastMean = stats.mean;
        output.cube(filtered);
    }
    const auto raw = statistics(source.front());
    std::printf("IBL %s: source mean=%.5f diffuse(E/pi) mean=%.5f peak=%.5f; GGX peaks",
        dusk ? "dusk" : "day", raw.mean, diffuseStats.mean, diffuseStats.peak);
    for (double peak : peaks) std::printf(" %.4f", peak);
    std::printf("; roughest mean=%.5f\n", lastMean);
    std::fflush(stdout);
    return output.valid && raw.valid && diffuseStats.valid && peaks[0] > 1.0 &&
        peaks.back() < peaks.front() * 0.75 && lastMean > raw.mean * 0.70 && lastMean < raw.mean * 1.30;
}

bool selfCheck()
{
    if (half(1.0f) != 0x3c00u || half(65504.0f) != 0x7bffu || half(std::ldexp(1.0f, -24)) != 1u ||
        half(std::ldexp(1.0f, -25)) != 0u || half(1.0f + std::ldexp(1.0f, -11)) != 0x3c00u ||
        half(1.0f + 3.0f * std::ldexp(1.0f, -11)) != 0x3c02u)
        return false;
    Cube constant;
    constant.emplace_back(1);
    for (auto& p : constant[0].pixels) p = {0.37, 0.22, 0.11};
    const auto cosine = filterSamples(64, 1.0, true);
    const auto ggx = filterSamples(64, 0.65, false);
    for (unsigned face = 0; face < 6; ++face)
    {
        const auto n = cubeDirection(face, 0.0, 0.0);
        const auto address = cubeAddress(n);
        if (address.face != face || std::abs(address.u - 0.5) > 1e-12 || std::abs(address.v - 0.5) > 1e-12)
            return false;
        for (const auto* samples : {&cosine, &ggx})
        {
            const auto value = convolve(constant, n, *samples);
            if (std::abs(value.x - 0.37) + std::abs(value.y - 0.22) + std::abs(value.z - 0.11) > 1e-10)
                return false;
        }
    }
    return true;
}
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::fprintf(stderr, "Usage: IblBake <output-file>\n");
        return 2;
    }
    if (!selfCheck())
    {
        std::fprintf(stderr, "IBL ERROR: half/cube orientation/constant-radiance integral self-check failed\n");
        return 3;
    }
    const auto started = std::chrono::steady_clock::now();
    std::printf("IBL bake: deterministic linear HDR, cosine 1024, GGX 1024..2048, BRDF VNDF 2048\n");
    std::fflush(stdout);
    Writer output;
    output.bytes.reserve(2300000);
    for (auto value : {IblFormat::Magic, IblFormat::DiffuseSize, IblFormat::SpecularSize, IblFormat::Levels, IblFormat::BrdfSize})
        output.u32(value);
    if (!bakeEnvironment(output, false) || !bakeEnvironment(output, true))
    {
        std::fprintf(stderr, "IBL ERROR: environment finite/HDR/energy/filter validation failed\n");
        return 3;
    }
    const auto lut = brdfLut();
    double energyMax = 0.0;
    for (const auto& value : lut)
    {
        energyMax = std::max(energyMax, value[0] + value[1]);
        output.valid &= value[0] >= 0.0 && value[1] >= 0.0 && value[0] + value[1] <= 1.000001;
        output.f16(value[0]); output.f16(value[1]);
    }
    std::size_t specularTexels = 0;
    for (unsigned size = IblFormat::SpecularSize; size; size /= 2) specularTexels += 6ull * size * size;
    const std::size_t expected = 20 + 2 * (6ull * IblFormat::DiffuseSize * IblFormat::DiffuseSize + specularTexels) * 8 +
        4ull * IblFormat::BrdfSize * IblFormat::BrdfSize;
    if (!output.valid || output.bytes.size() != expected)
    {
        std::fprintf(stderr, "IBL ERROR: half/LUT/byte-layout validation failed\n");
        return 3;
    }
    std::ofstream file(std::filesystem::path(argv[1]), std::ios::binary | std::ios::trunc);
    if (!file)
    {
        std::fprintf(stderr, "IBL ERROR: cannot open output file: %s\n", argv[1]);
        return 4;
    }
    file.write(reinterpret_cast<const char*>(output.bytes.data()), std::streamsize(output.bytes.size()));
    file.close();
    if (!file)
    {
        std::fprintf(stderr, "IBL ERROR: output write failed: %s\n", argv[1]);
        return 4;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("IBL OK: %zu bytes; RG16F BRDF max(A+B)=%.6f; half/normalization/HDR/filter checks passed; %.2fs\n",
        output.bytes.size(), energyMax, seconds);
    return 0;
}
