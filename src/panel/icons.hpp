#pragma once

#include <d2d1.h>
#include <array>
#include <cmath>

namespace checore::d2d_icons {

// All UI symbols share a 24-unit grid. The larger device drawings use a 100-unit grid.
// Path resources belong to the factory, so a soft trim can keep the artwork.
enum class Glyph {
    Mouse,
    Keyboard,
    Fan,
    Light,
    Refresh,
    Sun,
    Moon,
    Power,
    Target,
    Tune,
    Pulse,
    Chip,
    Save,
    Close,
    Check,
    Wireless,
    Usb,
    Bolt,
    Ram,
    Shield,
    Link,
    Unlink,
    Brand,
    Core,
    Shell,
    Buttons,
    Seam,
    Wheel,
    Blade,
    MouseBadge,
    Guides,
    FanScale,
    PcbTraces,
    PcbPads,
    PcbPorts,
    PcbChokes,
    PcbHeaders,
    PcbHatching,
    PcbVents,
    PcbPins,
    PcbPlates,
    PcbSockets,
    PcbLatch,
    KbRow0,
    KbRow1,
    KbRow2,
    KbRow3,
    KbRow4,
    KbRow5,
    Count
};

class Path {
    ID2D1GeometrySink* sink;

public:
    explicit Path(ID2D1GeometrySink* out) : sink(out) {}
    void M(float x, float y) { sink->BeginFigure({x, y}, D2D1_FIGURE_BEGIN_FILLED); }
    void L(float x, float y) { sink->AddLine({x, y}); }
    void C(float x1, float y1, float x2, float y2, float x, float y) {
        sink->AddBezier(D2D1::BezierSegment({x1, y1}, {x2, y2}, {x, y}));
    }
    void Arc(float x, float y, float r, bool large = false, bool clockwise = true) {
        sink->AddArc(D2D1::ArcSegment(
            {x, y}, {r, r}, 0, clockwise ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
            large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    }
    void End() { sink->EndFigure(D2D1_FIGURE_END_OPEN); }
    void Z() { sink->EndFigure(D2D1_FIGURE_END_CLOSED); }
    void Line(float x, float y, float bx, float by) {
        M(x, y);
        L(bx, by);
        End();
    }
    void Ring(float x, float y, float r) {
        M(x - r, y);
        Arc(x + r, y, r);
        Arc(x - r, y, r);
        Z();
    }
    void Block(float x, float y, float w, float h) {
        M(x, y);
        L(x + w, y);
        L(x + w, y + h);
        L(x, y + h);
        Z();
    }
    void Rect(float x, float y, float w, float h, float r) {
        M(x + r, y);
        L(x + w - r, y);
        Arc(x + w, y + r, r);
        L(x + w, y + h - r);
        Arc(x + w - r, y + h, r);
        L(x + r, y + h);
        Arc(x, y + h - r, r);
        L(x, y + r);
        Arc(x + r, y, r);
        Z();
    }
};

struct IconGeometryCache {
    std::array<ID2D1PathGeometry*, static_cast<size_t>(Glyph::Count)> paths{};

    ID2D1Factory* factory = nullptr; // Non-owning. The panel tears this cache down first.

    void Init(ID2D1Factory* source) { factory = source; }

    ID2D1PathGeometry* operator[](Glyph glyph) {
        if (glyph == Glyph::Count) return nullptr;
        const size_t i = static_cast<size_t>(glyph);
        if (!paths[i]) paths[i] = Build(glyph);
        return paths[i];
    }

    ID2D1PathGeometry* Build(Glyph glyph) const {
        using enum Glyph;
        ID2D1PathGeometry* result = nullptr;
        if (!factory || FAILED(factory->CreatePathGeometry(&result))) return nullptr;
        ID2D1GeometrySink* sink = nullptr;
        if (FAILED(result->Open(&sink))) {
            result->Release();
            return nullptr;
        }
        Path p(sink);
        switch (glyph) {
        case Mouse:
            p.Rect(5, 2, 14, 20, 7);
            p.Line(12, 6, 12, 9.5f);
            break;
        case Keyboard:
            p.Rect(2, 5, 20, 14, 2.5f);
            for (float kx : {6.f, 10.f, 14.f, 18.f}) {
                p.Line(kx, 9.0f, kx + 0.1f, 9.0f);
                p.Line(kx, 12.2f, kx + 0.1f, 12.2f);
            }
            p.Line(7.5f, 15.5f, 16.5f, 15.5f);
            break;
        case Fan:
            for (int blade = 0; blade < 4; ++blade) {
                const float a = blade * 1.57079633f, co = std::cos(a), si = std::sin(a);
                auto pt = [&](float x, float y) {
                    return D2D1::Point2F(12 + x * co - y * si, 12 + x * si + y * co);
                };
                sink->BeginFigure(pt(-1, -2.4f), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddBezier(D2D1::BezierSegment(pt(-3, -9), pt(3, -12), pt(5, -8)));
                sink->AddBezier(D2D1::BezierSegment(pt(6, -5), pt(3, -5), pt(1.7f, -2)));
                p.Z();
            }
            p.Ring(12, 12, 1.7f);
            break;
        case Light:
            p.M(9, 17);
            p.C(9, 14, 5, 13, 5, 9);
            p.Arc(19, 9, 7);
            p.C(19, 13, 15, 14, 15, 17);
            p.Z();
            p.Line(10, 21, 14, 21);
            p.Line(12, 16, 12, 12);
            break;
        case Refresh:
            p.M(20, 10);
            p.Arc(19.4f, 15.5f, 8.2f, true, false);
            p.End();
            p.M(15, 10);
            p.L(20, 10);
            p.L(20, 5);
            p.End();
            break;
        case Sun:
            p.Ring(12, 12, 4.4f);
            for (int j = 0; j < 8; ++j) {
                const float t = j * 0.78539816f, c = std::cos(t), s = std::sin(t);
                p.Line(12 + 7.6f * c, 12 + 7.6f * s, 12 + 10 * c, 12 + 10 * s);
            }
            break;
        case Moon:
            p.M(10, 3);
            p.Arc(21, 14, 9.1f, true, false);
            p.Arc(10, 3, 8);
            p.Z();
            break;
        case Power:
            p.M(7, 5);
            p.Arc(17, 5, 8.8f, true, false);
            p.End();
            p.Line(12, 2, 12, 12);
            break;
        case Target:
            p.Ring(12, 12, 7.4f);
            p.Ring(12, 12, 2);
            p.Line(12, 1.5f, 12, 6);
            p.Line(12, 18, 12, 22.5f);
            p.Line(1.5f, 12, 6, 12);
            p.Line(18, 12, 22.5f, 12);
            break;
        case Tune:
            p.Line(3, 7, 11, 7);
            p.Line(17, 7, 21, 7);
            p.Ring(14, 7, 2.8f);
            p.Line(3, 17, 7, 17);
            p.Line(13, 17, 21, 17);
            p.Ring(10, 17, 2.8f);
            break;
        case Pulse:
            p.M(2, 12);
            p.L(6.5f, 12);
            p.L(10, 3.5f);
            p.L(14.5f, 20.5f);
            p.L(18, 12);
            p.L(22, 12);
            p.End();
            break;
        case Chip:
            p.Rect(5, 5, 14, 14, 3);
            p.Rect(9, 9, 6, 6, 1);
            for (int j = 8; j <= 16; j += 4) {
                p.Line(j, 2, j, 5);
                p.Line(j, 19, j, 22);
                p.Line(2, j, 5, j);
                p.Line(19, j, 22, j);
            }
            break;
        case Save:
            p.Line(12, 3, 12, 15);
            p.M(7, 10);
            p.L(12, 15);
            p.L(17, 10);
            p.End();
            p.M(3, 14);
            p.L(3, 18);
            p.Arc(5, 20, 2, false, false);
            p.L(19, 20);
            p.Arc(21, 18, 2, false, false);
            p.L(21, 14);
            p.End();
            break;
        case Close:
            p.Line(6, 6, 18, 18);
            p.Line(6, 18, 18, 6);
            break;
        case Check:
            p.M(4, 12);
            p.L(10, 18);
            p.L(20, 6);
            p.End();
            break;
        case Wireless:
            p.M(2, 8);
            p.Arc(22, 8, 16);
            p.End();
            p.M(5.5f, 12);
            p.Arc(18.5f, 12, 10.5f);
            p.End();
            p.M(9, 16);
            p.Arc(15, 16, 5);
            p.End();
            p.Line(12, 19, 12, 19.3f);
            break;
        case Usb:
            p.Rect(6, 8, 12, 9, 3);
            p.Line(9, 3, 9, 8);
            p.Line(15, 3, 15, 8);
            p.Line(12, 17, 12, 22);
            break;
        case Bolt:
            p.M(14, 1);
            p.L(4, 14);
            p.L(11, 14);
            p.L(10, 23);
            p.L(20, 10);
            p.L(13, 10);
            p.Z();
            break;
        case Ram:
            p.Rect(2, 5, 20, 11, 2);
            for (int j = 5; j <= 19; j += 3) p.Line(j, 16, j, 19);
            for (int j = 7; j <= 17; j += 5) p.Line(j, 9, j, 12);
            break;
        case Shield:
            p.M(12, 2);
            p.L(20, 5);
            p.L(20, 11);
            p.C(20, 16, 17, 19, 12, 22);
            p.C(7, 19, 4, 16, 4, 11);
            p.L(4, 5);
            p.Z();
            p.M(8, 11);
            p.L(11, 14);
            p.L(16, 9);
            p.End();
            break;
        case Link:
        case Unlink:
            p.M(9, 12);
            p.C(10, 15, 13, 15, 15, 13);
            p.L(20, 8);
            p.Arc(14, 2, 4.3f, true, false);
            p.L(11, 5);
            p.End();
            p.M(15, 12);
            p.C(14, 9, 11, 9, 9, 11);
            p.L(4, 16);
            p.Arc(10, 22, 4.3f, true, false);
            p.L(13, 19);
            p.End();
            if (glyph == Unlink) p.Line(3, 3, 21, 21);
            break;
        case Brand:
            p.M(22, 9.5f);
            p.L(17, 9.5f);
            p.L(17, 8.3f);
            p.L(12, 5.4f);
            p.L(6.3f, 8.7f);
            p.L(6.3f, 15.3f);
            p.L(12, 18.6f);
            p.L(17, 15.7f);
            p.L(17, 14.5f);
            p.L(22, 14.5f);
            p.L(22, 17);
            p.C(22, 17.8f, 21.7f, 18.3f, 21, 18.7f);
            p.L(13, 23.3f);
            p.C(12.4f, 23.7f, 11.6f, 23.7f, 11, 23.3f);
            p.L(2.6f, 18.5f);
            p.C(1.9f, 18.1f, 1.6f, 17.6f, 1.6f, 16.8f);
            p.L(1.6f, 7.2f);
            p.C(1.6f, 6.4f, 1.9f, 5.9f, 2.6f, 5.5f);
            p.L(11, 0.7f);
            p.C(11.6f, 0.3f, 12.4f, 0.3f, 13, 0.7f);
            p.L(21, 5.3f);
            p.C(21.7f, 5.7f, 22, 6.2f, 22, 7);
            p.Z();
            break;
        case Core:
            p.M(12, 8.8f);
            p.L(14.8f, 10.4f);
            p.L(14.8f, 13.6f);
            p.L(12, 15.2f);
            p.L(9.2f, 13.6f);
            p.L(9.2f, 10.4f);
            p.Z();
            break;
        case Shell:
            p.M(50, 2);
            p.C(55.8f, 2, 66.5f, 4.1f, 70.8f, 11.5f);
            p.C(75.9f, 17.4f, 72.8f, 36, 73.2f, 52.2f);
            p.C(73.7f, 63.0f, 76.7f, 74.4f, 71.5f, 84.4f);
            p.C(67.2f, 92.6f, 59.7f, 98, 50, 98);
            p.C(40.3f, 98, 32.8f, 92.6f, 28.5f, 84.4f);
            p.C(23.3f, 74.4f, 26.3f, 63.0f, 26.8f, 52.2f);
            p.C(27.2f, 36, 24.1f, 17.4f, 29.2f, 11.5f);
            p.C(33.5f, 4.1f, 44.2f, 2, 50, 2);
            p.Z();
            break;
        case Buttons:
            p.M(50, 2);
            p.C(55.8f, 2, 66.5f, 4.1f, 70.8f, 11.5f);
            p.C(71.3f, 20, 70.4f, 32.3f, 69.2f, 43.2f);
            p.C(69, 44.6f, 68.5f, 45.1f, 67.3f, 45.1f);
            p.L(32.7f, 45.1f);
            p.C(31.5f, 45.1f, 31.0f, 44.6f, 30.8f, 43.2f);
            p.C(29.6f, 32.3f, 28.7f, 20, 29.2f, 11.5f);
            p.C(33.5f, 4.1f, 44.2f, 2, 50, 2);
            p.Z();
            break;
        case Seam:
            p.M(29.2f, 11.5f);
            p.C(28.7f, 20, 29.6f, 32.3f, 30.8f, 43.2f);
            p.C(31.0f, 44.6f, 31.5f, 45.1f, 32.7f, 45.1f);
            p.L(67.3f, 45.1f);
            p.C(68.5f, 45.1f, 69, 44.6f, 69.2f, 43.2f);
            p.C(70.4f, 32.3f, 71.3f, 20, 70.8f, 11.5f);
            p.End();
            p.Line(50, 2.5f, 50, 45.1f);
            break;
        case Wheel:
            p.Rect(47.9f, 13.7f, 4.2f, 14.8f, 1.6f);
            break;
        case MouseBadge:
            p.M(49.95f, 67.65f);
            p.C(42.15f, 67.65f, 42.15f, 79.35f, 49.95f, 79.35f);
            p.L(49.95f, 76.7f);
            p.C(45.75f, 76.7f, 45.75f, 70.3f, 49.95f, 70.3f);
            p.Z();
            p.M(50.1f, 72.2f);
            p.L(55.3f, 72.2f);
            p.L(55.3f, 77.5f);
            p.L(52.9f, 77.5f);
            p.L(52.9f, 74.75f);
            p.L(50.1f, 74.75f);
            p.Z();
            break;
        case Blade:
            p.M(44, 39);
            p.C(35, 32, 33, 17, 44, 8);
            p.C(54, 5, 64, 8, 72, 14);
            p.C(58, 16, 53, 29, 54, 38);
            p.C(52, 41, 48, 42, 44, 39);
            p.Z();
            break;
        case Guides:
            for (int col = -7; col <= 5; ++col)
                for (int row = -4; row <= 4; ++row) {
                    if (col * col + row * row < 17 || (col == 5 && std::abs(row) == 4)) continue;
                    p.Block(col * 12 - .65f, row * 12 - .65f, 1.3f, 1.3f);
                }
            break;
        case FanScale:
            for (int tick = 0; tick < 56; ++tick) {
                const float a = tick * 6.2831853f / 56;
                p.Line(38.6f * std::cos(a), 38.6f * std::sin(a), 40.7f * std::cos(a), 40.7f * std::sin(a));
            }
            break;
        // The board has many subpixel details. Group them by material
        // so that the software rasterizer only submits one path per layer.
        case PcbTraces:
            for (int j = 0; j < 8; ++j) {
                float q = j * 2.5f;
                p.M(44 + q, 35);
                p.L(44 + q, 42 + q / 3);
                p.L(56 + q, 54 + q / 3);
                p.L(56 + q, 86);
                p.End();
                p.M(14 + q, 80);
                p.L(24 + q, 91);
                p.L(47 + q, 91);
                p.End();
            }
            break;
        case PcbPads:
            for (float y : {3.f, 57.f, 97.f})
                for (float x : {3.f, 63.f, 96.f}) p.Ring(x, y, 1.65f);
            for (int j = 0; j < 5; ++j) p.Ring(5, 68 + 4.5f * j, 1.8f);
            break;
        case PcbPorts:
            for (float y : {3.f, 57.f, 97.f})
                for (float x : {3.f, 63.f, 96.f}) p.Ring(x, y, 1);
            p.Block(6, 1, 12, 3.8f);
            p.Block(93, 17, 5, 25);
            p.Block(13, 70, 12, 9);
            p.Block(11, 84, 54, 4.4f);
            for (int j = 0; j < 3; ++j) p.Block(94, 63 + j * 6, 5, 4);
            for (int j = 0; j < 8; ++j)
                if (j % 3) p.Block(10 + j * 10.5f, 95, 7.7f, 2.9f);
            break;
        case PcbChokes:
            for (int j = 0; j < 10; ++j) p.Block(26, 7 + j * 3.45f, 3.5f, 2.7f);
            for (int j = 0; j < 7; ++j) p.Block(35 + j * 3.7f, 13, 2.55f, 2.5f);
            for (int j = 0; j < 6; ++j) p.Block(7 + j * 1.8f, 1.9f, 1, 1.9f);
            for (int j = 0; j < 8; j += 3) p.Block(10 + j * 10.5f, 95, 7.7f, 2.9f);
            break;
        case PcbHeaders:
            for (int j = 0; j < 10; ++j) p.Block(31, 7 + j * 3.45f, 2.2f, 2.2f);
            for (int j = 0; j < 4; ++j) p.Block(67 + j * 5.8f, 3, 4, 53);
            break;
        case PcbHatching:
            for (int j = 0; j < 7; ++j) p.Line(29 + j * 4, 3.5f, 26 + j * 4, 8.5f);
            for (int j = 0; j < 6; ++j) p.Line(4, 20 + j * 3.1f, 19, 10 + j * 3.1f);
            for (int j = 0; j < 4; ++j) p.Line(20 + j * 4, 52, 24 + j * 4, 48.5f);
            break;
        case PcbVents:
            for (int j = 0; j < 3; ++j) p.Line(9 + j * 4, 38, 14 + j * 4, 33);
            for (int j = 0; j < 4; ++j) p.Line(71 + j * 4.2f, 79, 76 + j * 4.2f, 70);
            for (int j = 0; j < 4; ++j) p.Line(69 + j * 5.8f, 4, 69 + j * 5.8f, 55);
            break;
        case PcbPins:
            for (int j = 0; j < 12; ++j) p.Line(94, 18.5f + j * 1.9f, 97, 18.5f + j * 1.9f);
            for (int j = 0; j < 3; ++j) p.Line(40, 32 + j * 1.5f, 48, 32 + j * 1.5f);
            p.Line(12, 86, 60, 86);
            break;
        case PcbPlates:
            p.Rect(1, 6, 23, 38, 1.2f);
            p.Rect(24, 1, 35, 10, 1.2f);
            p.Rect(38, 21, 19, 17, 1.2f);
            p.Rect(14, 46, 45, 9, 1.2f);
            p.Rect(68, 63, 24, 24, 1.2f);
            break;
        case PcbSockets:
            p.Rect(34, 18, 27, 25, 1.4f);
            p.Rect(11, 59, 55, 5.5f, .7f);
            p.Ring(46.4f, 74.7f, 6.8f);
            break;
        case PcbLatch:
            p.M(60, 20);
            p.L(60, 42);
            p.L(64, 42);
            p.End();
            p.Line(13, 61.5f, 59, 61.5f);
            break;
        // ilovbee B87 TKL keycap rows grouped by gradient shade (100x100 space, centered around y=44).
        // Matches physical B87 layout: Esc + F1..F12 + CAL + PS/SL + knob, 60% main block (3 mods right of Space),
        // nav 2x3 cluster above the recessed status bar, and inverted-T arrows.
        case KbRow0: {
            constexpr float u = 4.75f, g = 0.65f, y0 = 24.4f, h = 4.5f;
            auto key = [&](float x0, float w) { p.Rect(x0, y0, w - g, h, 0.7f); };
            key(5.0f, u); // Esc
            for (int k = 0; k < 4; ++k) key(5.0f + (1.25f + k) * u, u);  // F1..F4
            for (int k = 0; k < 4; ++k) key(5.0f + (5.50f + k) * u, u);  // F5..F8
            for (int k = 0; k < 4; ++k) key(5.0f + (9.75f + k) * u, u);  // F9..F12
            key(5.0f + 14.0f * u, u);                                     // CAL (flush with right edge of main block)
            // Nav top 2 keys (PS, SL); 3rd slot holds the CNC rotary knob
            key(79.4f, u);
            key(79.4f + u, u);
            break;
        }
        case KbRow1: {
            constexpr float u = 4.75f, g = 0.65f, y0 = 31.4f, h = 4.5f;
            auto key = [&](float x0, float w) { p.Rect(x0, y0, w - g, h, 0.7f); };
            for (int k = 0; k < 13; ++k) key(5.0f + k * u, u);
            key(5.0f + 13 * u, 2.0f * u); // Backspace
            for (int k = 0; k < 3; ++k) key(79.4f + k * u, u); // INS, HM, PU
            break;
        }
        case KbRow2: {
            constexpr float u = 4.75f, g = 0.65f, y0 = 37.3f, h = 4.5f;
            auto key = [&](float x0, float w) { p.Rect(x0, y0, w - g, h, 0.7f); };
            key(5.0f, 1.5f * u); // Tab
            for (int k = 0; k < 12; ++k) key(5.0f + (1.5f + k) * u, u);
            key(5.0f + 13.5f * u, 1.5f * u); // Backslash
            for (int k = 0; k < 3; ++k) key(79.4f + k * u, u); // DEL, END, PD
            break;
        }
        case KbRow3: {
            constexpr float u = 4.75f, g = 0.65f, y0 = 43.2f, h = 4.5f;
            auto key = [&](float x0, float w) { p.Rect(x0, y0, w - g, h, 0.7f); };
            key(5.0f, 1.75f * u); // Caps
            for (int k = 0; k < 11; ++k) key(5.0f + (1.75f + k) * u, u);
            key(5.0f + 12.75f * u, 2.25f * u); // Enter
            break;
        }
        case KbRow4: {
            constexpr float u = 4.75f, g = 0.65f, y0 = 49.1f, h = 4.5f;
            auto key = [&](float x0, float w) { p.Rect(x0, y0, w - g, h, 0.7f); };
            key(5.0f, 2.25f * u); // LShift
            for (int k = 0; k < 10; ++k) key(5.0f + (2.25f + k) * u, u);
            key(5.0f + 12.25f * u, 2.75f * u); // RShift
            key(79.4f + u, u);                 // Up arrow
            break;
        }
        case KbRow5: {
            constexpr float u = 4.75f, g = 0.65f, y0 = 55.0f, h = 4.5f;
            auto key = [&](float x0, float w) { p.Rect(x0, y0, w - g, h, 0.7f); };
            float cx = 5.0f;
            // B87 bottom row: Ctrl/Win/Alt (1.25u x3) + Space (6.25u) + Alt/Fn/Ctrl (3 mods)
            for (float w : {1.25f, 1.25f, 1.25f, 6.25f, 1.65f, 1.65f, 1.70f}) {
                key(cx, w * u);
                cx += w * u;
            }
            for (int k = 0; k < 3; ++k) key(79.4f + k * u, u); // Left, Down, Right
            break;
        }
        case Count:
            break;
        }
        const HRESULT hr = sink->Close();
        sink->Release();
        if (FAILED(hr)) {
            result->Release();
            return nullptr;
        }
        return result;
    }

    void Release() {
        for (auto*& g : paths)
            if (g) {
                g->Release();
                g = nullptr;
            }
    }
};

} // namespace checore::d2d_icons
