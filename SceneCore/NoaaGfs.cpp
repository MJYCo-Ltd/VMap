#include "ProductLimits.h"
#include "WeatherTimePolicy.h"
#include "NoaaGfs.h"

#include <QDateTime>
#include <QTimeZone>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

namespace {
constexpr int W = GfsFrame::Width, H = GfsFrame::Height, N = W * H;
constexpr qsizetype MaximumMessage = ProductIoPolicy::GfsMessageDecode;
constexpr std::array<int, 15> ProfilePressure{1000, 975, 950, 925, 850, 800, 700, 600,
    500, 400, 300, 250, 200, 150, 100};
using Byte = unsigned char;

quint32 u32(const Byte* p)
{
    return quint32(p[0]) << 24 | quint32(p[1]) << 16 | quint32(p[2]) << 8 | p[3];
}
int u16(const Byte* p) { return int(p[0]) * 256 + p[1]; }
qint64 signMagnitude(quint64 value, int bits)
{
    const quint64 sign = quint64(1) << (bits - 1);
    return value & sign ? -qint64(value & (sign - 1)) : qint64(value);
}
struct Section { const Byte* p = nullptr; int size = 0; };

// Every section/bit access is bounded before dereferencing. GRIB bit strings are MSB first.
struct Bits {
    const Byte* p;
    quint64 size, at = 0;
    bool read(int count, quint64& result)
    {
        if (count < 0 || count > 32 || quint64(count) > size - at) return false;
        result = 0;
        while (count) {
            const int take = std::min(count, 8 - int(at % 8));
            result = (result << take) | ((p[at / 8] >> (8 - int(at % 8) - take)) & ((1u << take) - 1));
            at += take;
            count -= take;
        }
        return true;
    }
    bool align()
    {
        quint64 padding = 0;
        return read(int((8 - at % 8) % 8), padding) && padding == 0;
    }
    bool finish() { return align() && at == size; }
};

bool unpack(const Section& representation, const Section& data,
            std::vector<qint64>& values, const std::atomic_bool& cancelled)
{
    const auto* p = representation.p;
    const int packing = u16(p + 9), referenceBits = p[19];
    if (referenceBits > 32 || p[20] > 1) return false;
    Bits bits{data.p + 5, quint64(data.size - 5) * 8};
    values.resize(N);
    quint64 value = 0;
    if (packing == 0) {
        if (representation.size != 21) return false;
        for (int i = 0; i < N; ++i) {
            if ((i % 4096 == 0 && cancelled.load()) || !bits.read(referenceBits, value)) return false;
            values[i] = qint64(value);
        }
        return bits.finish();
    }
    if ((packing != 2 && packing != 3) || representation.size != (packing == 3 ? 49 : 47) ||
        p[21] != 1 || p[22] != 0 || p[36] > 32 || p[46] > 32) return false;
    const quint32 groups = u32(p + 31);
    if (!groups || groups > N) return false;
    int order = 0;
    std::array<qint64, 2> initial{};
    qint64 minimum = 0;
    if (packing == 3) {
        order = p[47];
        const int descriptorBits = p[48] * 8;
        if ((order != 1 && order != 2) || descriptorBits < 8 || descriptorBits > 32) return false;
        for (int i = 0; i < order; ++i) {
            if (!bits.read(descriptorBits, value)) return false;
            initial[i] = qint64(value);
        }
        if (!bits.read(descriptorBits, value)) return false;
        minimum = signMagnitude(value, descriptorBits);
    }
    std::vector<quint32> references(groups), widths(groups), lengths(groups);
    for (quint32 i = 0; i < groups; ++i) {
        if ((i % 4096 == 0 && cancelled.load()) || !bits.read(referenceBits, value)) return false;
        references[i] = quint32(value);
    }
    if (!bits.align()) return false;
    for (quint32 i = 0; i < groups; ++i) {
        if (!bits.read(p[36], value) || value + p[35] > 32) return false;
        widths[i] = quint32(value + p[35]);
    }
    if (!bits.align()) return false;
    quint64 total = 0;
    for (quint32 i = 0; i < groups; ++i) {
        if (!bits.read(p[46], value)) return false;
        const quint64 length = i + 1 == groups ? u32(p + 42) : quint64(u32(p + 37)) + value * p[41];
        if (!length || length > N || total + length > N) return false;
        lengths[i] = quint32(length);
        total += length;
    }
    if (total != N || !bits.align()) return false;
    int at = 0;
    for (quint32 g = 0; g < groups; ++g) {
        for (quint32 j = 0; j < lengths[g]; ++j, ++at) {
            if ((at % 4096 == 0 && cancelled.load()) || !bits.read(int(widths[g]), value)) return false;
            values[at] = qint64(value) + references[g];
        }
    }
    if (!bits.finish()) return false;
    for (int i = 0; i < order; ++i) values[i] = initial[i];
    // The bounded integer domain keeps the recurrence exact and prevents signed overflow.
    constexpr qint64 Limit = qint64(1) << 52;
    for (int i = order; order && i < N; ++i) {
        if (i % 4096 == 0 && cancelled.load()) return false;
        values[i] += minimum + values[i - 1];
        if (order == 2) values[i] += values[i - 1] - values[i - 2];
        if (values[i] < 0 || values[i] > Limit) return false;
    }
    return true;
}
}

static std::vector<GfsRange> parseIndex(const QByteArray& index, qint64 cycleUtc, qint64 validUtc,
                                       bool profile)
{
    if (index.isEmpty() || index.size() > ProductIoPolicy::GfsIndexDecode || !WeatherProductPolicy::validGfsTime(cycleUtc, validUtc))
        return {};
    const auto cycle = QDateTime::fromSecsSinceEpoch(cycleUtc, QTimeZone::UTC).toString("'d='yyyyMMddHH").toLatin1();
    const auto forecast = validUtc == cycleUtc ? QByteArray("anl") :
        QByteArray::number((validUtc - cycleUtc) / 3600) + " hour fcst";
    constexpr std::array<const char*, 11> names{"LCDC", "MCDC", "HCDC", "TCDC", "CWAT",
        "UGRD", "VGRD", "UGRD", "VGRD", "UGRD", "VGRD"};
    constexpr std::array<const char*, 11> levels{"low cloud layer", "middle cloud layer", "high cloud layer",
        "entire atmosphere", "entire atmosphere (considered as a single layer)",
        "850 mb", "850 mb", "500 mb", "500 mb", "250 mb", "250 mb"};
    const int fields = profile ? 61 : 11;
    std::vector<GfsRange> selected(fields);
    std::vector<bool> found(fields);
    qint64 previousOffset = -1, previousNumber = 0;
    int pending = -1;
    const auto lines = index.split('\n');
    for (qsizetype lineIndex = 0; lineIndex < lines.size(); ++lineIndex) {
        const auto line = lines[lineIndex].trimmed();
        if (line.isEmpty()) {
            if (lineIndex + 1 != lines.size()) return {};
            continue;
        }
        const auto parts = line.split(':');
        if (parts.size() < 7 || parts[2] != cycle) return {};
        bool numberOk = false, offsetOk = false;
        const qint64 number = parts[0].toLongLong(&numberOk), offset = parts[1].toLongLong(&offsetOk);
        if (!numberOk || !offsetOk || number <= previousNumber || offset < 0 || offset <= previousOffset)
            return {};
        if (pending >= 0) {
            if (offset - previousOffset > MaximumMessage) return {};
            selected[pending].last = offset - 1;
            pending = -1;
        }
        previousOffset = offset;
        previousNumber = number;
        if (parts[5] != forecast) continue;
        for (int field = 0; field < fields; ++field) {
            if (profile) {
                constexpr std::array<const char*, 4> profileNames{"HGT", "TCDC", "CLMR", "ICMR"};
                const int parameter = field ? (field - 1) % 4 : 0;
                if (parts[3] != profileNames[parameter] &&
                    !(parameter == 2 && parts[3] == "CLWMR")) continue;
                const auto level = field ? QByteArray::number(ProfilePressure[(field - 1) / 4]) + " mb" :
                    QByteArray("surface");
                if (parts[4] != level) continue;
            } else if (parts[3] != names[field] || parts[4] != levels[field]) continue;
            if (found[field]) return {};
            found[field] = true;
            selected[field] = {field, offset, -1};
            pending = field;
            break;
        }
    }
    if (pending >= 0 || !std::all_of(found.begin(), found.end(), [](bool value) { return value; })) return {};
    return selected;
}

std::vector<GfsRange> ParseGfsIndex(const QByteArray& index, qint64 cycleUtc, qint64 validUtc)
{
    return parseIndex(index, cycleUtc, validUtc, false);
}

std::vector<GfsRange> ParseGfsProfileIndex(const QByteArray& index, qint64 cycleUtc, qint64 validUtc)
{
    return parseIndex(index, cycleUtc, validUtc, true);
}

static bool decodeValues(const QByteArray& message, int field, qint64 cycleUtc, qint64 validUtc,
                         bool profile, std::vector<double>& decoded, const std::atomic_bool& cancelled)
{
    if (cancelled.load() || field < 0 || field >= (profile ? 61 : 11) ||
        !WeatherProductPolicy::validGfsTime(cycleUtc, validUtc) ||
        message.size() < 16 + 4 || message.size() > MaximumMessage) return false;
    const auto* bytes = reinterpret_cast<const Byte*>(message.constData());
    if (message.first(4) != "GRIB" || bytes[6] != 0 || bytes[7] != 2 ||
        u32(bytes + 8) != 0 || u32(bytes + 12) != quint32(message.size()) || message.last(4) != "7777")
        return false;
    std::array<Section, 8> sections{};
    int previous = 0;
    for (qsizetype at = 16; at < message.size() - 4;) {
        if (message.size() - 4 - at < 5) return false;
        const quint32 length = u32(bytes + at);
        const int number = bytes[at + 4];
        if (length < 5 || length > quint32(message.size() - 4 - at) ||
            number <= previous || number > 7) return false;
        sections[number] = {bytes + at, int(length)};
        previous = number;
        at += length;
    }
    const auto& identification = sections[1];
    const auto& grid = sections[3];
    const auto& product = sections[4];
    const auto& representation = sections[5];
    if (identification.size != 21 || grid.size != 72 || product.size != 34 ||
        representation.size < 21 || sections[6].size != 6 || sections[6].p[5] != 255 ||
        sections[7].size < 5) return false;
    const auto* id = identification.p;
    const QDate date(u16(id + 12), id[14], id[15]);
    const QTime time(id[16], id[17], id[18]);
    if (u16(id + 5) != 7 || id[11] != 1 || !date.isValid() || !time.isValid() ||
        QDateTime(date, time, QTimeZone::UTC).toSecsSinceEpoch() != cycleUtc) return false;
    const auto* p = product.p;
    constexpr std::array<int, 5> parameters{3, 4, 5, 1, 6};
    constexpr std::array<int, 5> surfaces{214, 224, 234, 10, 200};
    if (u16(p + 5) != 0 || u16(p + 7) != 0 || p[11] != 2 || p[17] != 1 ||
        quint64(u32(p + 18)) * 3600 != quint64(validUtc - cycleUtc) || p[28] != 255)
        return false;
    if (profile) {
        constexpr std::array<int, 4> categories{3, 6, 1, 1}, parameters{5, 1, 22, 23};
        const int parameter = field ? (field - 1) % 4 : 0;
        const int scale = int(signMagnitude(p[23], 8));
        const double level = u32(p + 24) * std::pow(10.0, -scale);
        if (p[9] != categories[parameter] || p[10] != parameters[parameter] ||
            (field == 0 ? (p[22] != 1 || p[23] != 0 || u32(p + 24) != 0) :
                (p[22] != 100 || !std::isfinite(level) || level != ProfilePressure[(field - 1) / 4] * 100)))
            return false;
    } else if (field < 5) {
        if (p[9] != 6 || p[10] != parameters[field] || p[22] != surfaces[field] ||
            p[23] != 0 || u32(p + 24) != 0) return false;
    } else {
        constexpr std::array<int, 3> pressure{85000, 50000, 25000};
        const int scale = int(signMagnitude(p[23], 8));
        const double level = u32(p + 24) * std::pow(10.0, -scale);
        if (p[9] != 2 || p[10] != 2 + (field - 5) % 2 || p[22] != 100 ||
            !std::isfinite(level) || level != pressure[(field - 5) / 2]) return false;
    }
    const auto* g = grid.p;
    const int scan = g[71], iSign = scan & 128 ? -1 : 1, jSign = scan & 64 ? 1 : -1;
    if (g[5] != 0 || u32(g + 6) != N || g[10] != 0 || g[11] != 0 || u16(g + 12) != 0 ||
        u32(g + 30) != W || u32(g + 34) != H || u32(g + 38) != 0 ||
        (u32(g + 42) != 0 && u32(g + 42) != 0xffffffffu) ||
        u32(g + 63) != 250000 || u32(g + 67) != 250000 || (scan & 15) || (g[54] & 8)) return false;
    const qint64 latitude = signMagnitude(u32(g + 46), 32), longitude = u32(g + 50);
    if (latitude != (jSign > 0 ? -90000000 : 90000000) || longitude >= 360000000 || longitude % 250000)
        return false;
    const bool columnsFirst = scan & 32, alternating = scan & 16;
    const auto location = [&](int index) {
        const int innerSize = columnsFirst ? H : W;
        const int outer = index / innerSize;
        int inner = index % innerSize;
        if (alternating && outer % 2) inner = innerSize - 1 - inner;
        const int ix = columnsFirst ? outer : inner, iy = columnsFirst ? inner : outer;
        const int x = (int(longitude / 250000) + iSign * ix + 720 + 2 * W) % W;
        const int y = jSign > 0 ? H - 1 - iy : iy;
        return std::array<int, 2>{x, y};
    };
    const auto last = location(N - 1);
    const qint64 lastLongitude = ((last[0] + 720) % W) * 250000LL;
    if (signMagnitude(u32(g + 55), 32) != 90000000LL - last[1] * 250000LL ||
        u32(g + 59) != lastLongitude || u32(representation.p + 5) != N) return false;
    const float reference = std::bit_cast<float>(u32(representation.p + 11));
    const int binaryScale = int(signMagnitude(u16(representation.p + 15), 16));
    const int decimalScale = int(signMagnitude(u16(representation.p + 17), 16));
    if (!std::isfinite(reference) || std::abs(binaryScale) > 1023 || std::abs(decimalScale) > 300) return false;
    const double binary = std::ldexp(1.0, binaryScale), decimal = std::pow(10.0, -decimalScale);
    if (!std::isfinite(binary) || !std::isfinite(decimal) || binary == 0 || decimal == 0) return false;
    std::vector<qint64> values;
    if (!unpack(representation, sections[7], values, cancelled)) return false;
    decoded.resize(N);
    for (int i = 0; i < N; ++i) {
        if (i % 4096 == 0 && cancelled.load()) return false;
        double value = (reference + values[i] * binary) * decimal;
        if (!std::isfinite(value)) return false;
        if (profile) {
            const int parameter = field ? (field - 1) % 4 : 0;
            if (parameter == 0) {
                if (value < -1500 || value > 40000) return false;
            } else if (parameter == 1) {
                if (value < -0.01 || value > 100.01) return false;
                value = std::clamp(value, 0.0, 100.0);
            } else {
                if (value < -1e-10 || value > 0.1) return false;
                value = std::max(value, 0.0);
            }
        } else if (field < 4) {
            if (value < -0.01 || value > 100.01) return false;
            value = std::clamp(value, 0.0, 100.0) * 255 / 100;
        } else if (field == 4) {
            if (value < -0.0001 || value > 1000) return false;
            value = 255 * std::sqrt(std::clamp(value / 4, 0.0, 1.0));
        } else {
            if (std::abs(value) > 500) return false;
            value = std::clamp(std::round(value) + 128, 0.0, 255.0);
        }
        const auto position = location(i);
        decoded[position[1] * W + position[0]] = value;
    }
    return !cancelled.load();
}

bool DecodeGfsField(const QByteArray& message, int field, GfsFrame& frame, const std::atomic_bool& cancelled)
{
    if (frame.cells.size() != N * 12) return false;
    std::vector<double> decoded;
    if (!decodeValues(message, field, frame.cycleUtc, frame.validUtc, false, decoded, cancelled)) return false;
    const int plane = field / 4, channel = field % 4;
    char* target = frame.cells.data() + plane * N * 4 + channel;
    // Commit only after full validation; cancellation is checked once more by the frame publisher.
    for (int i = 0; i < N; ++i) target[i * 4] = char(std::lround(decoded[i]));
    return true;
}

GfsProfileBuilder::GfsProfileBuilder(qint64 cycleUtc, qint64 validUtc)
    : cycleUtc_(cycleUtc), validUtc_(validUtc)
{
}

bool GfsProfileBuilder::append(const QByteArray& message, int field, const std::atomic_bool& cancelled)
{
    std::vector<double> values;
    if (failed_ || field != nextField_ ||
        !decodeValues(message, field, cycleUtc_, validUtc_, true, values, cancelled)) {
        failed_ = true;
        return false;
    }
    if (field == 0) {
        terrain_.assign(values.begin(), values.end());
        profile_ = QByteArray(GfsFrame::ProfileBytes, '\0');
        peakDensity_.resize(N, 0);
        decks_.resize(N);
    } else {
        const int parameter = (field - 1) % 4;
        if (parameter == 0) height_.assign(values.begin(), values.end());
        else if (parameter == 1) cover_.assign(values.begin(), values.end());
        else if (parameter == 2) liquid_.assign(values.begin(), values.end());
        else {
            char* output = profile_.data();
            const auto heightByte = [](float metres) {
                return quint8(std::lround(std::clamp(metres, 0.0f, 18000.0f) / 75.0f));
            };
            const auto sliceHeight = [](int z) {
                return z <= 8 ? float(z * 250) :
                    z <= 16 ? float(2000 + (z - 8) * 500) : float(6000 + (z - 16) * 1500);
            };
            const auto finishDeck = [&](int i) {
                auto& deck = decks_[i];
                if (deck.area > 0 && !deck.sampled) {
                    int nearest = -1;
                    float distance = std::numeric_limits<float>::max();
                    for (int z = 0; z < GfsFrame::ProfileSlices; ++z) {
                        const float altitude = sliceHeight(z);
                        if (altitude < terrain_[i]) continue;
                        const float delta = std::abs(altitude - deck.peakHeight);
                        if (delta < distance) { nearest = z; distance = delta; }
                    }
                    if (nearest >= 0) {
                        const float lower = sliceHeight(std::max(nearest - 1, 0));
                        const float upper = sliceHeight(std::min(nearest + 1, GfsFrame::ProfileSlices - 1));
                        const float spacing = (upper - lower) / (nearest == 0 || nearest == 24 ? 1 : 2);
                        // Preserve a missed layer's integrated density in one cell,
                        // never its full peak over the entire vertical grid spacing.
                        const float density = std::min(deck.peakDensity, deck.area / spacing);
                        const auto encoded = quint8(std::clamp(std::lround(density * 255), 1L, 255L));
                        char& cell = output[N * 4 + nearest * N + i];
                        cell = char(std::max(quint8(cell), encoded));
                    }
                }
                deck = {};
            };
            // Only adjacent pressure samples contribute: clear samples retain clear
            // gaps, while isolated cloudy samples occupy half the adjacent intervals.
            const auto segment = [&](int i, float bottom, float top, float low, float high) {
                if (top <= bottom || (low <= 0 && high <= 0)) return;
                const float from = std::max({bottom, terrain_[i], 0.0f});
                const float to = std::min(top, 18000.0f);
                if (to <= from) return;
                const float lowClipped = std::lerp(low, high, (from - bottom) / (top - bottom));
                const float highClipped = std::lerp(low, high, (to - bottom) / (top - bottom));
                if (std::max(lowClipped, highClipped) < 1.0f / 255.0f) return;
                auto* metadata = reinterpret_cast<Byte*>(output + i * 4);
                const auto first = heightByte(from), last = heightByte(to);
                metadata[0] = metadata[3] ? std::min(metadata[0], first) : first;
                metadata[1] = std::max(metadata[1], last);
                metadata[3] = 255;
                const float peak = std::max(lowClipped, highClipped);
                auto& deck = decks_[i];
                deck.area += (to - from) * (lowClipped + highClipped) * 0.5f;
                if (peak > deck.peakDensity) {
                    deck.peakDensity = peak;
                    deck.peakHeight = highClipped > lowClipped ? to : from;
                }
                if (peak > peakDensity_[i]) {
                    peakDensity_[i] = peak;
                    metadata[2] = heightByte(highClipped > lowClipped ? to : from);
                }
                for (int z = 0; z < GfsFrame::ProfileSlices; ++z) {
                    const float altitude = sliceHeight(z);
                    if (altitude < from) continue;
                    if (altitude > to) break;
                    const float density = std::lerp(low, high, (altitude - bottom) / (top - bottom));
                    const auto encoded = quint8(std::lround(std::clamp(density, 0.0f, 1.0f) * 255));
                    deck.sampled |= encoded != 0;
                    char& cell = output[N * 4 + z * N + i];
                    cell = char(std::max(quint8(cell), encoded));
                }
            };
            for (int i = 0; i < N; ++i) {
                if (i % 4096 == 0 && cancelled.load()) { failed_ = true; return false; }
                // Suppress trace condensate, not per-column normalized brightness.
                // 0.1 g/kg is dense; concentrations <= 0.0002 g/kg are clear.
                const float mixing = liquid_[i] + float(values[i]);
                float density = cover_[i] / 100.0f *
                    std::sqrt(std::clamp((mixing - 2e-7f) / 1e-4f, 0.0f, 1.0f));
                if (height_[i] < terrain_[i] || density < 1.0f / 255.0f) density = 0;
                cover_[i] = density;
                if (previousHeight_.empty()) continue;
                const float bottom = previousHeight_[i], top = height_[i];
                if (top <= bottom) { failed_ = true; return false; }
                const float low = previousDensity_[i], high = density;
                const float midpoint = (bottom + top) * 0.5f;
                if (field == 8) segment(i, bottom - (top - bottom) * 0.5f, bottom, low, low);
                if (low > 0 && high > 0) segment(i, bottom, top, low, high);
                else if (low > 0) segment(i, bottom, midpoint, low, 0);
                else if (high > 0) segment(i, midpoint, top, 0, high);
                if (high <= 0) finishDeck(i);
                if (field == 60) {
                    segment(i, top, top + (top - bottom) * 0.5f, high, high);
                    finishDeck(i);
                }
            }
            previousHeight_.swap(height_);
            previousDensity_.swap(cover_);
        }
    }
    ++nextField_;
    if (cancelled.load()) { failed_ = true; return false; }
    return true;
}

QByteArray GfsProfileBuilder::finish(const std::atomic_bool& cancelled)
{
    if (failed_ || nextField_ != 61 || cancelled.load()) return {};
    return std::move(profile_);
}
