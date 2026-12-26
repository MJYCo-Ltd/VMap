#include "NoaaGfs.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTimeZone>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>

namespace {
QByteArray read(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
quint32 u32(const QByteArray& bytes, int at)
{
    return quint32(quint8(bytes[at])) << 24 | quint32(quint8(bytes[at + 1])) << 16 |
        quint32(quint8(bytes[at + 2])) << 8 | quint8(bytes[at + 3]);
}
void put(QByteArray& bytes, int at, quint32 value)
{
    for (int i = 3; i >= 0; --i) { bytes[at + i] = char(value & 255); value >>= 8; }
}
int section(const QByteArray& bytes, int number)
{
    for (int at = 16; at + 5 < bytes.size(); at += int(u32(bytes, at)))
        if (quint8(bytes[at + 4]) == number) return at;
    return -1;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    auto arguments = app.arguments();
    const bool writeProfile = arguments.removeAll("--write-profile") > 0;
    if (arguments.size() != 2 && arguments.size() != 4) {
        std::fprintf(stderr, "usage: VMapGfsCheck input-directory [cycle-unix-seconds valid-unix-seconds] [--write-profile]\n");
        return 2;
    }
    const QDir directory(arguments[1]);
    const qint64 cycle = arguments.size() == 4 ? arguments[2].toLongLong() :
        QDateTime(QDate(2026, 12, 25), QTime(12, 0), QTimeZone::UTC).toSecsSinceEpoch();
    const qint64 valid = arguments.size() == 4 ? arguments[3].toLongLong() : cycle + 6 * 3600;
    int failures = 0;
    const auto check = [&](bool success, const char* label) {
        if (!success) { ++failures; std::fprintf(stderr, "FAIL: %s\n", label); }
        return success;
    };
    const QByteArray index = read(directory.filePath("source.idx"));
    const auto ranges = ParseGfsIndex(index, cycle, valid);
    if (!check(ranges.size() == 11, "eleven instantaneous index fields")) return 1;
    check(ParseGfsIndex(index, cycle, valid + 3600).empty(), "index rejects mismatched valid time");
    auto averagedIndex = index;
    averagedIndex.replace(QByteArray::number((valid - cycle) / 3600) + " hour fcst", "0-6 hour ave fcst");
    check(ParseGfsIndex(averagedIndex, cycle, valid).empty(), "index rejects averaged products");
    check(ParseGfsIndex(index + index, cycle, valid).empty(), "index rejects malformed duplicate offsets");
    std::atomic_bool cancelled{false};
    GfsFrame frame{cycle, valid, QByteArray(GfsFrame::Width * GfsFrame::Height * 12, '\0')};
    constexpr int N = GfsFrame::Width * GfsFrame::Height;
    constexpr std::array<const char*, 11> names{"LCDC", "MCDC", "HCDC", "TCDC", "CWAT",
        "UGRD850", "VGRD850", "UGRD500", "VGRD500", "UGRD250", "VGRD250"};
    std::array<QByteArray, 11> messages;
    for (int field = 0; field < 11; ++field) {
        messages[field] = read(directory.filePath(QString::fromLatin1(names[field]) + ".grib2"));
        check(ranges[field].field == field && ranges[field].last - ranges[field].first + 1 == messages[field].size(),
              "index byte range matches raw NOAA message");
        if (!check(DecodeGfsField(messages[field], field, frame, cancelled), names[field])) continue;
        int minimum = 255, maximum = 0;
        for (int i = 0; i < N; ++i) {
            const int value = quint8(frame.cells[field / 4 * N * 4 + i * 4 + field % 4]);
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
        }
        std::printf("%s: encoded min=%d max=%d\n", names[field], minimum, maximum);
        check(minimum < maximum, "NOAA field retains spatial variation");
        if (field >= 5) check(minimum < 128 && maximum > 128, "global wind retains both signs");
    }
    for (int i = 0; i < N; ++i)
        if (frame.cells[2 * N * 4 + i * 4 + 3] != 0) { check(false, "reserved channel stays zero"); break; }
    if (failures) return 1;

    const QByteArray saved = frame.cells;
    auto rejected = [&](const QByteArray& bytes, int field, const char* label) {
        check(!DecodeGfsField(bytes, field, frame, cancelled), label);
        check(frame.cells == saved, "failed decode leaves all channels unchanged");
    };
    rejected(messages[0].chopped(1), 0, "truncated message");
    rejected(messages[0], 1, "wrong parameter/level");
    frame.validUtc += 3600;
    rejected(messages[0], 0, "wrong valid time");
    frame.validUtc = valid;
    cancelled = true;
    rejected(messages[0], 0, "cancelled decode");
    cancelled = false;
    auto broken = messages[0];
    broken[section(broken, 6) + 5] = 0;
    rejected(broken, 0, "bitmap/missing data");
    broken = messages[0];
    broken[section(broken, 4) + 8] = 8;
    rejected(broken, 0, "averaged GRIB product template");
    broken = messages[0];
    put(broken, section(broken, 5) + 11, 0x7fc00000);
    rejected(broken, 0, "nonfinite reference");
    broken = messages[0];
    put(broken, section(broken, 5) + 31, 0);
    rejected(broken, 0, "broken complex group count");

    // An independently specified simple-packed field exercises the other supported template
    // and the longitude shift: physical values are sequential source bytes modulo 101.
    const int representationAt = section(messages[0], 5);
    QByteArray simple = messages[0].first(representationAt);
    QByteArray representation = messages[0].mid(representationAt, 21);
    put(representation, 0, 21);
    representation[9] = 0;
    representation[10] = 0;
    put(representation, 11, 0);
    representation[15] = representation[16] = representation[17] = representation[18] = 0;
    representation[19] = 8;
    simple += representation;
    simple += QByteArray::fromHex("0000000606ff");
    QByteArray data(N + 5, '\0');
    put(data, 0, quint32(data.size()));
    data[4] = 7;
    for (int i = 0; i < N; ++i) data[5 + i] = char(i % 101);
    simple += data;
    simple += "7777";
    put(simple, 12, quint32(simple.size()));
    if (check(DecodeGfsField(simple, 0, frame, cancelled), "simple packing")) {
        for (const int destination : {0, 719, 720, N - 1}) {
            const int source = destination / GfsFrame::Width * GfsFrame::Width +
                (destination % GfsFrame::Width + 720) % GfsFrame::Width;
            check(quint8(frame.cells[destination * 4]) == std::lround(double(source % 101) * 255 / 100),
                  "simple packing shifts zero longitude to texture centre");
        }
    }
    const int gridAt = section(simple, 3);
    simple[gridAt + 71] = char(0xc0); // westward rows, south to north
    put(simple, gridAt + 46, 0x855d4a80); // -90 degrees, GRIB sign magnitude
    put(simple, gridAt + 50, 359750000);
    put(simple, gridAt + 55, 90000000);
    put(simple, gridAt + 59, 0);
    if (check(DecodeGfsField(simple, 0, frame, cancelled), "reverse scan directions")) {
        check(quint8(frame.cells[(N - GfsFrame::Width + 719) * 4]) == 0,
              "reverse scan maps first source cell to southern 179.75 degrees");
    }

    constexpr std::array<int, 15> pressure{1000, 975, 950, 925, 850, 800, 700, 600,
        500, 400, 300, 250, 200, 150, 100};
    constexpr std::array<const char*, 4> profileNames{"HGT", "TCDC", "CLMR", "ICMR"};
    const auto profileName = [&](int field) {
        return field == 0 ? QStringLiteral("HGT") :
            QString::fromLatin1(profileNames[(field - 1) % 4]) + QString::number(pressure[(field - 1) / 4]);
    };
    if (directory.exists("HGT.grib2")) {
        const auto profileRanges = ParseGfsProfileIndex(index, cycle, valid);
        check(profileRanges.size() == 61, "61 instantaneous pressure profile fields");
        auto aliasIndex = index;
        aliasIndex.replace(":CLMR:", ":CLWMR:");
        check(ParseGfsProfileIndex(aliasIndex, cycle, valid).size() == 61, "CLWMR index alias");
        check(ParseGfsProfileIndex(averagedIndex, cycle, valid).empty(), "profile rejects averaged index");
        check(ParseGfsProfileIndex(index, cycle, valid + 3600).empty(), "profile rejects wrong valid time");
        check(ParseGfsProfileIndex(index + index, cycle, valid).empty(), "profile rejects duplicate index");
        GfsProfileBuilder builder(cycle, valid);
        check(builder.finish(cancelled).isEmpty(), "incomplete profile cannot publish");
        for (int field = 0; field < 61; ++field) {
            const auto message = read(directory.filePath(profileName(field) + ".grib2"));
            if (profileRanges.size() == 61)
                check(profileRanges[field].field == field &&
                    profileRanges[field].last - profileRanges[field].first + 1 == message.size(),
                    "profile range matches raw NOAA message");
            if (!check(builder.append(message, field, cancelled), qPrintable(profileName(field)))) break;
        }
        cancelled = true;
        check(builder.finish(cancelled).isEmpty(), "cancelled profile publication");
        cancelled = false;
        const auto profile = builder.finish(cancelled);
        if (check(profile.size() == GfsFrame::ProfileBytes, "complete real profile size")) {
            int cloudy = 0, clear = 0, holes = 0, lowDecks = 0, highDecks = 0, unsampled = 0;
            std::array<int, GfsFrame::ProfileSlices> occupied{};
            for (int i = 0; i < N; ++i) {
                const auto* meta = reinterpret_cast<const unsigned char*>(profile.constData() + i * 4);
                bool seenCloud = false, gap = false;
                if (meta[3]) {
                    ++cloudy;
                    if (!(meta[3] == 255 && meta[0] <= meta[2] && meta[2] <= meta[1] && meta[1] <= 240)) {
                        check(false, "real profile ordered bounded bottom/peak/top"); break;
                    }
                    lowDecks += meta[0] < 40;
                    highDecks += meta[1] > 100;
                } else {
                    ++clear;
                    if (meta[0] || meta[1] || meta[2]) {
                        check(false, "clear column has zero metadata"); break;
                    }
                }
                for (int z = 0; z < GfsFrame::ProfileSlices; ++z) {
                    const bool cloudySlice = quint8(profile[N * 4 + z * N + i]) != 0;
                    if (cloudySlice) {
                        ++occupied[z];
                        if (!meta[3]) { check(false, "density requires valid column metadata"); break; }
                        if (gap) { ++holes; gap = false; }
                        seenCloud = true;
                    } else if (seenCloud) gap = true;
                }
                if (meta[3] && !seenCloud) ++unsampled;
            }
            std::printf("profile: cloudy=%d clear=%d separated-decks=%d low=%d high=%d unsampled=%d\n",
                        cloudy, clear, holes, lowDecks, highDecks, unsampled);
            for (int z = 0; z < GfsFrame::ProfileSlices; ++z)
                std::printf("profile slice %d: cloudy=%d\n", z, occupied[z]);
            check(cloudy > 0 && clear > 0 && lowDecks > 0 && highDecks > 0 && holes > 0,
                  "real profile preserves clear columns, gaps and multiple deck heights");
            check(unsampled == 0, "conservative profile sampling retains every modeled cloudy column");
            if (writeProfile) {
                QFile output(directory.filePath("profile.rgba8-r8.raw"));
                check(output.open(QIODevice::WriteOnly) && output.write(profile) == profile.size(),
                      "write raw profile for analysis");
            }
        }
        const auto terrainMessage = read(directory.filePath("HGT.grib2"));
        const auto nextMessage = read(directory.filePath("HGT1000.grib2"));
        auto failsProfile = [&](QByteArray message, int field, qint64 testCycle, qint64 testValid,
                                const char* label) {
            GfsProfileBuilder bad(testCycle, testValid);
            check(!bad.append(message, field, cancelled) && bad.finish(cancelled).isEmpty(), label);
        };
        failsProfile(terrainMessage.chopped(1), 0, cycle, valid, "profile rejects truncation");
        failsProfile(terrainMessage, 0, cycle, valid + 3600, "profile rejects wrong valid time");
        failsProfile(terrainMessage, 0, cycle - 21600, valid, "profile rejects wrong cycle");
        failsProfile(terrainMessage, 1, cycle, valid, "profile enforces streaming order");
        auto wrong = terrainMessage;
        wrong[section(wrong, 4) + 10] = 6;
        failsProfile(wrong, 0, cycle, valid, "profile rejects wrong product parameter");
        wrong = terrainMessage;
        wrong[section(wrong, 6) + 5] = 0;
        failsProfile(wrong, 0, cycle, valid, "profile rejects bitmap");
        wrong = terrainMessage;
        wrong[section(wrong, 4) + 8] = 8;
        failsProfile(wrong, 0, cycle, valid, "profile rejects averaged product template");
        wrong = terrainMessage;
        put(wrong, section(wrong, 3) + 30, 1439);
        failsProfile(wrong, 0, cycle, valid, "profile rejects wrong grid");
        GfsProfileBuilder duplicate(cycle, valid);
        check(duplicate.append(terrainMessage, 0, cancelled) &&
            !duplicate.append(terrainMessage, 0, cancelled) &&
            !duplicate.append(nextMessage, 1, cancelled) && duplicate.finish(cancelled).isEmpty(),
            "failed streaming builder stays unpublishable");
        GfsProfileBuilder wrongLevel(cycle, valid);
        wrong = nextMessage;
        put(wrong, section(wrong, 4) + 24, 97500);
        check(wrongLevel.append(terrainMessage, 0, cancelled) &&
            !wrongLevel.append(wrong, 1, cancelled) && wrongLevel.finish(cancelled).isEmpty(),
            "profile validates each pressure level");
        cancelled = true;
        failsProfile(terrainMessage, 0, cycle, valid, "profile respects cancellation");
        cancelled = false;
    }

    // Independent constant/simple-packed pressure products exercise topology and
    // orientation without depending on a particular forecast's cloud conditions.
    const auto synthetic = [&](int field, float value, bool cloudMask = false) {
        const int productAt = section(messages[0], 4), packedAt = section(messages[0], 5);
        QByteArray result = messages[0].first(packedAt);
        const int parameter = field ? (field - 1) % 4 : 0;
        constexpr std::array<int, 4> categories{3, 6, 1, 1}, parameters{5, 1, 22, 23};
        result[productAt + 9] = char(categories[parameter]);
        result[productAt + 10] = char(parameters[parameter]);
        result[productAt + 22] = field ? 100 : 1;
        result[productAt + 23] = 0;
        put(result, productAt + 24, field ? pressure[(field - 1) / 4] * 100 : 0);
        QByteArray packing = messages[0].mid(packedAt, 21);
        put(packing, 0, 21);
        packing[9] = packing[10] = 0;
        put(packing, 11, std::bit_cast<quint32>(cloudMask ? 0.0f : value));
        packing[15] = packing[16] = packing[17] = packing[18] = 0;
        packing[19] = cloudMask ? 8 : 0;
        result += packing;
        result += QByteArray::fromHex("0000000606ff");
        QByteArray packed(cloudMask ? N + 5 : 5, cloudMask ? char(value) : '\0');
        put(packed, 0, quint32(packed.size()));
        packed[4] = 7;
        if (cloudMask) {
            packed[5] = 0; // source longitude 0 -> destination x=720
            packed[7] = 1; // a weak thin layer must survive R8 quantization
        }
        result += packed;
        result += "7777";
        put(result, 12, quint32(result.size()));
        return result;
    };
    constexpr std::array<float, 15> heights{100, 1020, 1030, 1040, 2000, 3000, 4000, 5000,
        6000, 7500, 9000, 10500, 12000, 14000, 16000};
    GfsProfileBuilder syntheticBuilder(cycle, valid);
    check(syntheticBuilder.append(synthetic(0, 1020), 0, cancelled), "synthetic terrain");
    for (int field = 1; field < 61; ++field) {
        const int level = (field - 1) / 4, parameter = (field - 1) % 4;
        const bool cloudy = level == 0 || level == 2 || level == 4 || level == 10;
        const float value = parameter == 0 ? heights[level] : parameter == 1 ? (level == 10 ? 50.0f : 100.0f) :
            parameter == 2 ? (cloudy ? 1e-4f : 1e-9f) : 0.0f;
        if (!check(syntheticBuilder.append(synthetic(field, value, parameter == 1), field, cancelled),
                   "synthetic pressure product")) break;
    }
    const auto modeled = syntheticBuilder.finish(cancelled);
    if (check(modeled.size() == GfsFrame::ProfileBytes, "synthetic full profile")) {
        constexpr int clearColumn = 720, cloudColumn = 721;
        const auto density = [&](int z, int column = 721) {
            return quint8(modeled[N * 4 + z * N + column]);
        };
        bool allClear = true;
        for (int z = 0; z < 25; ++z) allClear &= density(z, clearColumn) == 0;
        check(allClear && modeled[clearColumn * 4 + 3] == 0, "clear cloud-mask column and grid orientation");
        check(density(0) == 0 && density(1) == 0 && density(2) == 0 && density(4) == 0,
              "underground pressure cloud cannot create below-terrain density");
        check(density(5) >= 4 && density(5) <= 6,
              "ten-metre deck between sample planes preserves density area without full-spacing thickening");
        check(density(5, 722) == 1,
              "very weak thin deck survives quantization at a plane above terrain");
        check(density(8) > 250 && density(18) >= 126 && density(18) <= 128,
              "sampled lower and half-cover high decks retain absolute density");
        check(density(6) == 0 && density(12) == 0 && density(16) == 0,
              "clear pressure gaps remain empty between decks");
        check(density(23) == 0 && density(24) == 0, "trace high condensate cannot create phantom cloud");
        check(quint8(modeled[cloudColumn * 4]) == 14 &&
            quint8(modeled[cloudColumn * 4 + 1]) == 130 &&
            quint8(modeled[cloudColumn * 4 + 2]) == 14 &&
            quint8(modeled[cloudColumn * 4 + 3]) == 255,
            "metadata describes supported deck extents and absolute-density peak");
    }
    std::printf("GFS checks: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
