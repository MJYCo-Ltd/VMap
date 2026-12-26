#pragma once

#include <QByteArray>
#include <QtGlobal>
#include <atomic>
#include <vector>

// Global regular 0.25-degree pixel centres: north 90 -> south -90,
// west -180 -> east 179.75. Three contiguous RGBA8 1440x721 planes:
// 0: LCDC, MCDC, HCDC, TCDC (percent * 255/100).
// 1: CWAT (255*sqrt(clamp(kg/m2 / 4))), U850, V850, U500.
// 2: V500, U250, V250, reserved zero. Wind: clamp(round(m/s)+128,0,255).
struct GfsFrame {
    static constexpr int Width = 1440, Height = 721;
    static constexpr int ProfileSlices = 25;
    static constexpr int ProfileBytes = Width * Height * (4 + ProfileSlices);
    qint64 cycleUtc = 0, validUtc = 0;
    QByteArray cells;
    // Optional complete extension for this cycle/valid pair. RGBA8 bottom/top/peak
    // altitude (75 m per byte), validity, then 25 contiguous R8 density planes.
    // Heights: 0..2 km /250 m, 2..6 km /500 m, 6..18 km /1500 m.
    QByteArray profile;
};
struct GfsRange { int field; qint64 first; qint64 last; };

// Field order: LCDC/MCDC/HCDC/TCDC/CWAT, then UGRD/VGRD at 850/500/250 mb.
// Returns exactly eleven unique instantaneous ranges (inclusive), or empty.
std::vector<GfsRange> ParseGfsIndex(const QByteArray& index, qint64 cycleUtc, qint64 validUtc);

// HGT:surface, then HGT/TCDC/CLMR (or CLWMR)/ICMR at each pressure,
// 1000/975/950/925/850/800/700/600/500/400/300/250/200/150/100 hPa.
std::vector<GfsRange> ParseGfsProfileIndex(const QByteArray& index, qint64 cycleUtc, qint64 validUtc);

class GfsProfileBuilder {
public:
    GfsProfileBuilder(qint64 cycleUtc, qint64 validUtc);
    bool append(const QByteArray& message, int field, const std::atomic_bool& cancelled);
    QByteArray finish(const std::atomic_bool& cancelled);
private:
    qint64 cycleUtc_, validUtc_;
    int nextField_ = 0;
    bool failed_ = false;
    QByteArray profile_;
    struct Deck {
        float area = 0, peakHeight = 0, peakDensity = 0;
        bool sampled = false;
    };
    std::vector<Deck> decks_;
    std::vector<float> terrain_, height_, cover_, liquid_, previousHeight_, previousDensity_, peakDensity_;
};

// Caller sets both UTC Unix timestamps and preallocates Width*Height*12 zero bytes.
// A failed/cancelled decode leaves cells unchanged; caller publishes only all 11 fields.
bool DecodeGfsField(const QByteArray& message, int field, GfsFrame& frame,
                    const std::atomic_bool& cancelled);
