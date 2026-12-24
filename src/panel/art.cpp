#include "panel/painter.hpp"

namespace checore {
using namespace panel;
using D2D1::Matrix3x2F;

// Illustration transforms are local to the hero. Keep scene coordinates (and
// gradients) independent of the slice currently bound to the render target.
namespace {
// Matrix3x2F::Rotation imports d2d1.dll into the tray process. Construct
// the affine transform here so only the temporary panel loads Direct2D.
Matrix3x2F Rotate(float degrees, D2D1_POINT_2F center = {0, 0}) {
    const float rad = degrees * 0.01745329252f;
    const float c = std::cos(rad), s = std::sin(rad);
    return {c, s, -s, c, center.x * (1 - c) + center.y * s, center.y * (1 - c) - center.x * s};
}
struct Transform {
    ID2D1RenderTarget* rt;
    D2D1_MATRIX_3X2_F old{};
    Transform(ID2D1RenderTarget* target, const Matrix3x2F& transform) : rt(target) {
        rt->GetTransform(&old);
        rt->SetTransform(transform * old);
    }
    ~Transform() { rt->SetTransform(old); }
};
} // namespace

void D2dPanelApp::Painter::MouseArt(float cx, float cy) {
    using enum Glyph;
    auto& g = *app._iconCache;
    if (!g[Shell] || !g[Buttons] || !g[Wheel] || !g[Seam]) return;
    Transform pose(rt, Matrix3x2F::Translation(-50, -50) * Matrix3x2F::Scale(1.01f, 1.01f) * Rotate(22) *
                           Matrix3x2F::Translation(cx, cy));
    const auto finish = app._brushes.finish;
    if (finish == ShellFinish::Unknown || !app._brushes.mouseBody || !app._brushes.mouseKeys) {
        // An outline indicates an offline mouse or a finish we cannot identify.
        rt->FillGeometry(g[Shell], Ink(Alpha(p.chassis, 145)));
        rt->DrawGeometry(g[Shell], Ink(p.secondary), 1.7f);
        rt->DrawGeometry(g[Seam], Ink(p.muted), 1.1f);
        rt->DrawGeometry(g[Wheel], Ink(p.secondary), 1.2f);
        return;
    }
    const bool red = finish == ShellFinish::Red, pale = finish == ShellFinish::White;
    const Color edge = red ? 0xFF540415 : 0xFF30323D;
    const Color button = red                              ? 0xFFE1233F
                         : finish == ShellFinish::Magenta ? 0xFFF5318F
                         : pale                           ? 0xFFF5F7FA
                                                          : 0xFF222328;
    for (int i = 6; i >= 1; --i) {
        Transform shade(rt, Matrix3x2F::Scale(1 + i * .03f, 1 + i * .015f, {50, 50}) *
                                Matrix3x2F::Translation(1.2f + i * .55f, 1.6f + i * .52f));
        rt->FillGeometry(g[Shell], Ink(app._isDark ? 0x180A0C10 : 0x0E141720));
    }
    {
        Transform base(rt, Matrix3x2F::Translation(.3f, 1.15f));
        rt->FillGeometry(g[Shell], Ink(red ? 0xFF3A1521 : 0xFF18191D));
    }
    auto* shell = app._brushes.mouseBody;
    shell->SetStartPoint({25, 51});
    shell->SetEndPoint({74, 57});
    rt->FillGeometry(g[Shell], shell);
    rt->DrawGeometry(g[Shell], Ink(Alpha(edge, 145)), .55f);
    auto* keys = app._brushes.mouseKeys;
    keys->SetStartPoint({29, 25});
    keys->SetEndPoint({70.9f, 30});
    rt->FillGeometry(g[Buttons], keys);
    {
        Transform highlight(rt, Matrix3x2F::Translation(0, .65f));
        rt->DrawGeometry(g[Seam], Ink(red ? 0x84FF9C9D : 0x66FFFFFF), .58f);
    }
    rt->DrawGeometry(g[Seam], Ink(edge), .69f);
    Line(50, 3.2f, 50, 13.4f, edge, .76f);
    rt->FillRoundedRectangle(D2D1::RoundedRect({46.15f, 12.8f, 53.85f, 29.2f}, 2.55f, 2.55f), Ink(edge));
    rt->FillRoundedRectangle(D2D1::RoundedRect({46.8f, 13.7f, 53.2f, 28.75f}, 2, 2), Ink(0xFF18151B));
    rt->FillRoundedRectangle(D2D1::RoundedRect({47.25f, 14.4f, 52.75f, 28.2f}, 1.55f, 1.55f), Ink(0xFFF1ECEB));
    rt->FillGeometry(g[Wheel], Ink(0xFF1D1A1D));
    for (float yy = 15; yy < 28; yy += 1.18f) Line(48.5f, yy, 51.5f, yy, 0xFF5F555A, .48f);
    for (float yy : {34.f, 48.f}) {
        Transform side(rt, Rotate(yy < 40 ? -1.f : 2.f, {27, yy}));
        rt->FillRoundedRectangle(D2D1::RoundedRect({25.8f, yy, 27.8f, yy + 12.4f}, .9f, .9f), Ink(edge));
        rt->FillRoundedRectangle(D2D1::RoundedRect({25.25f, yy, 27.1f, yy + 11.9f}, .85f, .85f), Ink(button));
        Line(25.5f, yy + 1, 25.5f, yy + 10.55f, red ? 0x9DFF8181 : 0x66FFFFFF, .6f);
    }
    Dot(50, 50.75f, 1.6f, 0x1EFFEBEC);
    Dot(50, 50.75f, .64f, 0xFFCFEDFE);
    if (g[MouseBadge]) {
        auto* logo = app._brushes.ceramic;
        if (pale)
            rt->FillGeometry(g[MouseBadge], Ink(0xFF8B94A5));
        else if (logo) {
            logo->SetStartPoint({41, 70});
            logo->SetEndPoint({56, 77});
            rt->FillGeometry(g[MouseBadge], logo);
        } else
            rt->FillGeometry(g[MouseBadge], Ink(0xFFE7E9E9));
    }
}

void D2dPanelApp::Painter::FanArt(float cx, float cy, Color color) {
    // A technical diagram only. RPM and duty carry the measured information.
    auto& g = *app._iconCache;
    auto* blade = g[Glyph::Blade];
    const Color ink = p.fanLine;
    const Color muted = Alpha(ink, 112);
    const float l = cx - 44, t = cy - 44;
    Box(l, t, 88, 88, 13, Alpha(p.chassis, 135), muted, 1.3f);
    for (int xsign : {-1, 1})
        for (int ysign : {-1, 1}) {
            float px = cx + 36 * xsign, py = cy + 36 * ysign;
            Dot(px, py, 3.2f, muted, 1.1f);
            Dot(px, py, 1.1f, Alpha(ink, 136));
        }
    Dot(cx, cy, 40.5f, p.heroStart);
    Dot(cx, cy, 41.2f, ink, 1.15f);
    Dot(cx, cy, 38.2f, muted, .8f);
    if (auto* ticks = g[Glyph::FanScale]) {
        Transform local(rt, Matrix3x2F::Translation(cx, cy));
        rt->DrawGeometry(ticks, Ink(muted), .75f, app._roundStroke);
    }
    if (blade)
        for (int i = 0; i < 7; ++i) {
            Transform rot(rt, Matrix3x2F::Translation(-50, -50) * Matrix3x2F::Scale(.82f, .82f) *
                                  Rotate(i * 360.f / 7 + 12) * Matrix3x2F::Translation(cx, cy));
            rt->FillGeometry(blade, Ink(Alpha(color, 23)));
            rt->DrawGeometry(blade, Ink(Alpha(ink, 216)), 1.27f);
        }
    Dot(cx, cy, 13, p.heroStart);
    Dot(cx, cy, 13, ink, 1);
    Icon(Glyph::Brand, cx - 7, cy - 7, 14, color);
    Icon(Glyph::Core, cx - 7, cy - 7, 14, p.ink);
}

void D2dPanelApp::Painter::LightArt(float cx, float cy) {
    const auto& c = app._config;
    const auto& s = app._snap;
    const bool boardOn = s.motherboardRgb.connected && p.lights.board;
    const bool sync = c.syncRamWithMotherboard;
    const bool ramOn = s.ramRgb.available && s.isAdmin && p.lights.ram && (!sync || boardOn);
    const Color boardColor = boardOn ? p.lights.board : 0xFF979FB1;
    const Color dimmColor = ramOn ? p.lights.ram : 0xFF979FB1;
    auto strip = [&](float x1, float y1, float x2, float y2, float stroke, bool ram) {
        auto* spectrum = app._brushes.spectrum;
        if (spectrum && (ram ? ramOn : boardOn) && (ram ? p.lights.ramSpectrum : p.lights.boardSpectrum)) {
            spectrum->SetStartPoint({x1, y1});
            spectrum->SetEndPoint({x2, y2});
            rt->DrawLine({x1, y1}, {x2, y2}, spectrum, stroke, app._roundStroke);
        } else
            Line(x1, y1, x2, y2, ram ? dimmColor : boardColor, stroke);
    };
    if (!app._platform.aorusIce) {
        // Do not show the ICE board's physical layout on an unknown platform.
        Icon(Glyph::Chip, cx - 37, cy - 44, 74, p.secondary, 1.1f);
        strip(cx - 33, cy + 35, cx + 33, cy + 35, 4, false);
        if (s.ramRgb.available) strip(cx - 33, cy + 43, cx + 33, cy + 43, 3, true);
        return;
    }
    // B650M AORUS ELITE AX ICE. A stylised mATX layout in white and brushed silver.
    Transform face(rt, Matrix3x2F::Translation(-50, -50) * Matrix3x2F(.98f, -.245f, .16f, .74f, cx - 1, cy - 2));
    constexpr Color steel = 0xFF6D7993, ink = 0xFF364057, trace = 0xFFBBC6D4;
    rt->FillRoundedRectangle(D2D1::RoundedRect({1, 5, 101, 105}, 3, 3), Ink(0x36061431));
    rt->FillRoundedRectangle(D2D1::RoundedRect({0, 2, 100, 102}, 2, 2), Ink(steel));
    auto pcb = D2D1::RoundedRect({0, 0, 100, 100}, 2, 2);
    rt->FillRoundedRectangle(pcb, Ink(0xFFF3F6FA));
    rt->DrawRoundedRectangle(pcb, Ink(0xFF8C98AD), .8f);
    auto& shapes = *app._iconCache;
    auto layer = [&](Glyph glyph, Color tint, float stroke = 0.f) {
        if (auto* path = shapes[glyph]) {
            if (stroke > 0)
                rt->DrawGeometry(path, Ink(tint), stroke, app._roundStroke);
            else
                rt->FillGeometry(path, Ink(tint));
        }
    };
    layer(Glyph::PcbTraces, trace, .6f);
    layer(Glyph::PcbPads, 0xFFD0BF9D);
    layer(Glyph::PcbPorts, ink);
    layer(Glyph::PcbChokes, steel);
    layer(Glyph::PcbHeaders, 0xFFB0B8CC);
    layer(Glyph::PcbSockets, ink);
    rt->FillRectangle({35, 19, 60, 42}, Ink(trace));
    rt->FillRectangle({12, 60, 62, 63.5f}, Ink(0xFFFBFBFF));
    layer(Glyph::PcbLatch, 0xFF262F40, 1.3f);
    Dot(46.4f, 74.7f, 5.7f, 0xFFDAE3EF);
    if (auto* plates = shapes[Glyph::PcbPlates]) {
        {
            Transform depth(rt, Matrix3x2F::Translation(0.3f, 2));
            rt->FillGeometry(plates, Ink(steel));
        }
        if (auto* metal = app._brushes.ceramic) {
            metal->SetStartPoint({0, 0});
            metal->SetEndPoint({89, 19});
            rt->FillGeometry(plates, metal);
        } else
            rt->FillGeometry(plates, Ink(0xFFE6EBF5));
        rt->DrawGeometry(plates, Ink(0xFFB3BACD), .9f);
    }
    layer(Glyph::PcbHatching, 0xFFADB8CB, .95f);
    layer(Glyph::PcbVents, steel, 1.55f);
    layer(Glyph::PcbPins, trace, .65f);
    strip(71, 85, 90, 85, 1.5f, false);

    // Actual module count, illustrated in the board's preferred slot order.
    constexpr int slotOrder[] = {1, 3, 0, 2};
    const auto count = std::min<unsigned>(4, app._platform.dimmCount);
    for (unsigned i = 0; i < count; ++i) {
        const float x = 67.45f + slotOrder[i] * 5.8f;
        Line(x + 1, 4, x + 1, 53, steel, 5.0f);
        Line(x, 3, x, 51, 0xFFF5F3FF, 4.6f);
        Line(x, 3, x, 51, Alpha(dimmColor, 137), 3.1f);
        strip(x, 3, x, 51, 1.35f, true);
    }
}

void D2dPanelApp::Painter::KeyboardArt(float cx, float cy) {
    const auto& kb = app._snap.keyboard;
    const bool known = (kb.connected || kb.asleep) && kb.identity.family == KeyboardFamily::IlovbeeB87;
    const bool lit = kb.connected && !kb.isBluetooth && p.lights.keyboard != 0;
    const Color glow = lit ? p.lights.keyboard : 0xFF979FB1;

    // Slight isometric tilt matching LightArt, keeping the full TKL footprint crisp inside the hero.
    Transform pose(rt, Matrix3x2F::Translation(-50, -43) * Matrix3x2F(1.06f, -0.115f, 0.085f, 0.96f, cx - 2, cy + 2));

    auto& g = *app._iconCache;
    constexpr Glyph rows[6] = {Glyph::KbRow0, Glyph::KbRow1, Glyph::KbRow2,
                               Glyph::KbRow3, Glyph::KbRow4, Glyph::KbRow5};

    if (!known) {
        // Offline or unverified receiver: show clean architectural outline only.
        auto body = D2D1::RoundedRect({1.5f, 19.5f, 98.5f, 64.0f}, 3.6f, 3.6f);
        rt->FillRoundedRectangle(body, Ink(Alpha(p.chassis, 145)));
        rt->DrawRoundedRectangle(body, Ink(p.secondary), 1.45f);
        for (auto r : rows)
            if (auto* path = g[r]) rt->DrawGeometry(path, Ink(Alpha(p.muted, 155)), 0.7f);
        Dot(91.4f, 26.8f, 3.0f, p.secondary, 1.1f);
        return;
    }

    // Soft drop shadow
    for (int i = 4; i >= 1; --i) {
        auto sh = D2D1::RoundedRect({1.5f + i * 0.6f, 21.5f + i * 1.15f, 98.5f + i * 0.6f, 65.2f + i * 1.15f},
                                    4.0f, 4.0f);
        rt->FillRoundedRectangle(sh, Ink(app._isDark ? 0x1A080C0B : 0x0E12201A));
    }

    // All-white ilovbee B87 matte shell with subtle warm-gray lower bevel depth.
    rt->FillRoundedRectangle(D2D1::RoundedRect({1.5f, 21.8f, 98.5f, 65.4f}, 3.8f, 3.8f), Ink(0xFFCDD4DD));
    auto topCase = D2D1::RoundedRect({1.2f, 19.2f, 98.8f, 63.0f}, 3.6f, 3.6f);
    rt->FillRoundedRectangle(topCase, Ink(0xFFF3F5F7));
    rt->DrawRoundedRectangle(topCase, Ink(0xFFA7B1BE), 0.75f);

    // Top-left "ilovbee" micro-badge above ESC
    rt->FillRoundedRectangle(D2D1::RoundedRect({4.9f, 20.95f, 10.2f, 22.55f}, 0.75f, 0.75f), Ink(0xFF919AA4));
    Line(5.65f, 21.75f, 9.45f, 21.75f, 0xFF282E35, 0.55f);

    // Separate recessed key-wells on the solid white deck so bezel bridges stay crisp white
    // and south-facing RGB light never leaks across the solid bezel or status-bar region.
    auto* spectrum = app._brushes.spectrum;
    const bool multi = lit && p.lights.keyboardSpectrum && spectrum != nullptr;
    if (multi) {
        spectrum->SetStartPoint({4.5f, 42.0f});
        spectrum->SetEndPoint({94.5f, 42.0f});
    }
    const Color wellBase = lit ? 0xFFE8ECEF : 0xFFD9E0E7;
    auto drawWell = [&](float l, float top, float r, float bot) {
        auto rect = D2D1::RoundedRect({l, top, r, bot}, 1.3f, 1.3f);
        rt->FillRoundedRectangle(rect, Ink(wellBase));
        if (lit) {
            if (multi) {
                spectrum->SetOpacity(0.32f);
                rt->FillRoundedRectangle(rect, spectrum);
                spectrum->SetOpacity(1.0f);
            } else {
                rt->FillRoundedRectangle(rect, Ink(Alpha(glow, 78)));
            }
        }
    };
    drawWell(4.5f, 23.8f, 76.2f, 30.4f);  // Esc..F12..CAL well
    drawWell(78.8f, 23.8f, 88.8f, 30.4f); // PS, SL well
    drawWell(4.5f, 30.9f, 76.2f, 60.9f);  // Main 5-row alpha + modifiers well
    drawWell(78.8f, 30.9f, 93.7f, 43.2f); // INS/HM/PU + DEL/END/PD well
    drawWell(83.6f, 48.6f, 88.9f, 55.0f); // Up arrow well
    drawWell(78.8f, 54.5f, 93.7f, 60.9f); // Left, Down, Right arrows well

    // Recessed horizontal diffuser bar & right-side charging/status LED above the arrow cluster
    auto bar = D2D1::RoundedRect({79.4f, 44.6f, 93.0f, 46.6f}, 0.9f, 0.9f);
    rt->FillRoundedRectangle(bar, Ink(0xFFD2D9E1));
    rt->DrawRoundedRectangle(bar, Ink(0xFFA6B1BD), 0.38f);
    const Color statusLed = kb.connected ? 0xFF22C55E : kb.asleep ? 0xFFF59E0B : 0xFF97A1AD;
    if (kb.connected) Dot(91.3f, 45.6f, 1.4f, Alpha(statusLed, 80));
    rt->FillRoundedRectangle(D2D1::RoundedRect({90.55f, 45.0f, 92.05f, 46.2f}, 0.3f, 0.3f), Ink(statusLed));

    // Bee Forest ("蜂林侧刻") misty sage-to-deep-pine keycaps with authentic south-facing
    // under-keycap glow & side-print shine-through along the bottom rim of every key row.
    constexpr Color keyFill[6] = {0xFFDCEAE2, 0xFFA4C0B4, 0xFF89AA9E, 0xFF6F9287, 0xFF587C72, 0xFF486A62};
    constexpr Color keySkirt[6] = {0xFF9EB3A9, 0xFF738F84, 0xFF5C7C71, 0xFF496A60, 0xFF37574E, 0xFF2C4740};
    for (int i = 0; i < 6; ++i) {
        auto* path = g[rows[i]];
        if (!path) continue;
        if (lit) {
            // 1. Soft south-facing light bloom onto the white switch plate right under each keycap
            {
                Transform bloom(rt, Matrix3x2F::Translation(0.0f, 1.25f));
                if (multi) {
                    spectrum->SetOpacity(0.72f);
                    rt->FillGeometry(path, spectrum);
                    spectrum->SetOpacity(1.0f);
                } else {
                    rt->FillGeometry(path, Ink(Alpha(glow, 175)));
                }
            }
            // 2. Bright LED core + south-edge side-print glow directly along the bottom rim
            {
                Transform core(rt, Matrix3x2F::Translation(0.0f, 0.82f));
                if (multi) {
                    rt->FillGeometry(path, spectrum);
                    rt->DrawGeometry(path, spectrum, 0.58f);
                } else {
                    rt->FillGeometry(path, Ink(Alpha(glow, 255)));
                    rt->DrawGeometry(path, Ink(Alpha(0xFFFFFFFF, 135)), 0.42f);
                }
            }
        }
        // 3. Keycap front/south skirt depth
        {
            Transform skirt(rt, Matrix3x2F::Translation(0.0f, 0.32f));
            rt->FillGeometry(path, Ink(keySkirt[i]));
        }
        // 4. Opaque matte keycap top face
        rt->FillGeometry(path, Ink(keyFill[i]));
        rt->DrawGeometry(path, Ink(Alpha(keySkirt[i], 210)), 0.36f);
    }

    // Top-right CNC rotary knob: bright silver chamfered outer ring + dark matte slate-green center cap.
    const float kx = 91.15f, ky = 26.75f;
    Dot(kx + 0.35f, ky + 0.85f, 2.85f, 0xFF9EA8B4);
    if (auto* metal = app._brushes.ceramic) {
        metal->SetStartPoint({kx - 2.75f, ky - 2.75f});
        metal->SetEndPoint({kx + 2.75f, ky + 2.75f});
        rt->FillEllipse(D2D1::Ellipse({kx, ky}, 2.75f, 2.75f), metal);
    } else {
        Dot(kx, ky, 2.75f, 0xFFE8EDF3);
    }
    Dot(kx, ky, 2.75f, 0xFF7B8694, 0.42f);
    Dot(kx, ky, 2.0f, 0xFF475752);
    Dot(kx, ky, 2.0f, 0x80DDE5EC, 0.32f);
}

void D2dPanelApp::Painter::Hero() {
    const float t = y + kHeroTop, l = x + 17;
    const float cx = x + kContentW - 76, cy = t + kHeroH / 2;
    const auto& c = app._config;
    const bool cooling = app._page == Page::Cooling, lighting = app._page == Page::Lighting,
               keyboard = app._page == Page::Keyboard;
    const auto& f = app._snap.fans;
    const bool thermal = app._snap.isAdmin && f.connected;
    if (lighting) Track(CID_LIGHT_MASTER_TOGGLE, l - 3, t + 70, 42, 28, true, L"同时关闭或恢复主板、内存与键盘灯光");
    if (!Row(t, kHeroH)) return;
    auto panel = D2D1::RoundedRect({x, t, x + kContentW, t + kHeroH}, 14, 14);
    if (auto* b = app._brushes.hero) {
        b->SetStartPoint({x, t});
        b->SetEndPoint({x + kContentW, t + kHeroH * 0.4f});
        rt->FillRoundedRectangle(panel, b);
    } else
        rt->FillRoundedRectangle(panel, Ink(p.heroStart));
    if (auto* b = app._brushes.glow) {
        b->SetCenter({cx, cy});
        b->SetRadiusX(104);
        b->SetRadiusY(88);
        b->SetOpacity(app._isDark ? 0.31f : 0.21f);
        rt->FillRoundedRectangle(panel, b);
    }
    if (auto* band = app._brushes.spectrum; p.lights.Spectrum() && band) {
        band->SetStartPoint({x, cy});
        band->SetEndPoint({x + kContentW, cy});
        band->SetOpacity(.10f);
        rt->FillRoundedRectangle(panel, band);
        band->SetOpacity(1);
    }
    rt->DrawRoundedRectangle(panel, Ink(p.heroLine), 0.85f);
    if (Visible(cx - 106, t, 178, kHeroH)) {
        // Fiducials and fine concentric guides, clipped to the inset artwork.
        rt->PushAxisAlignedClip({cx - 106, t + 1, x + kContentW - 2, t + kHeroH - 1}, D2D1_ANTIALIAS_MODE_ALIASED);
        Color guide = Alpha(p.main.fill, app._isDark ? 53 : 46);
        if (auto* dots = (*app._iconCache)[Glyph::Guides]) {
            Transform local(rt, Matrix3x2F::Translation(cx, cy));
            rt->FillGeometry(dots, Ink(guide));
        }
        if (!lighting) {
            Dot(cx, cy, 49, guide, .8f);
            Dot(cx, cy, 62, guide, .6f);
        } else
            for (int i = 0; i < 3; ++i) {
                float lineX = cx - 99 + i * 5;
                Line(lineX, cy + 50, lineX + 18, cy + 16, guide, 1);
                Line(lineX + 18, cy + 16, lineX + 64, cy + 16, guide, 1);
            }
        for (int dir : {-1, 1}) {
            const float a = cx + dir * 55;
            Line(a - 3, cy, a + 3, cy, guide);
            Line(a, cy - 3, a, cy + 3, guide);
        }
        if (cooling)
            FanArt(cx, cy, thermal ? p.main.fill : p.muted);
        else if (lighting)
            LightArt(cx, cy);
        else if (keyboard)
            KeyboardArt(cx, cy);
        else
            MouseArt(cx, cy - 1);
        rt->PopAxisAlignedClip();
    }

    if (keyboard) {
        const auto& kb = app._snap.keyboard;
        const bool present = kb.connected || kb.asleep;
        auto name = present ? Utf8ToWide(kb.deviceName) : L"键盘未连接";
        if (name.size() > 22) name = name.substr(0, 21) + L"…";
        Text(name, name.size() > 18 ? app._tfTitle : app._tfBrand, l, t + 12, 200, 31, p.ink);
        if (kb.connected) {
            Icon(kb.isWired ? Glyph::Usb : Glyph::Wireless, l, t + 47, 16, p.accent);
            std::wstring link = kb.isWired ? L"USB 有线" : kb.isBluetooth ? L"蓝牙无线" : L"2.4G 无线";
            if (kb.identity.finish == KeyboardFinish::BeeForest) link += L"   ·   蜂林侧刻";
            Text(link, app._tfSmall, l + 21, t + 43, 182, 24, p.secondary);
        } else if (kb.asleep) {
            Dot(l + 3, t + 54, 3, p.amber);
            Text(L"2.4G 休眠  ·  按任意键唤醒", app._tfSmall, l + 13, t + 42, 188, 24, p.secondary);
        } else {
            Dot(l + 3, t + 54, 3, p.muted);
            Text(L"未检测到兼容键盘或接收器", app._tfSmall, l + 13, t + 42, 188, 24, p.secondary);
        }
        if (kb.connected && kb.hasBattery) {
            int percent = std::clamp(kb.batteryPercent, 0, 100);
            bool charging = kb.IsCharging();
            Color battery = percent <= c.lowBatteryThreshold && !charging ? p.error : p.accent;
            Box(l, t + 78, 26, 13, 3, 0, battery, 1.25f);
            Box(l + 27.6f, t + 82, 2, 5, 1, battery);
            if (percent) Box(l + 2.6f, t + 80.6f, std::max(2.0f, 20.8f * percent / 100), 7.8f, 1.6f, battery);
            wchar_t pctBuf[16];
            Text(FormatInt(pctBuf, percent, {}, L"%"), app._tfMonoMd, l + 37, t + 72, 42, 24, battery);
            if (charging) {
                Icon(Glyph::Bolt, l + 80, t + 77, 14, battery);
                Text(L"充电中", app._tfSmall, l + 97, t + 72, 66, 24, p.secondary);
            } else if (percent <= c.lowBatteryThreshold)
                Text(L"电量低", app._tfSmall, l + 79, t + 72, 66, 24, battery);
        } else if (kb.connected) {
            Dot(l + 3, t + 84, 3, p.main.fill);
            std::wstring info;
            if (kb.isWired) {
                info = kb.identity.firmwareVersion.empty()
                           ? L"USB 供电  ·  实时同步"
                           : L"USB 供电  ·  固件 v" + Utf8ToWide(kb.identity.firmwareVersion);
            } else {
                info = kb.identity.firmwareVersion.empty()
                           ? L"2.4G 在线  ·  Fn+Enter 看电"
                           : L"2.4G  ·  v" + Utf8ToWide(kb.identity.firmwareVersion) + L"  ·  Fn+Enter 看电";
            }
            Text(info, app._tfSmall, l + 13, t + 72, 188, 24, p.secondary);
        } else {
            Text(kb.asleep ? L"唤醒后按 F5 同步当前状态" : L"当前离线  ·  连接后按 F5 刷新", app._tfSmall, l, t + 72,
                 198, 24, p.muted);
        }
        return;
    }

    if (lighting) {
        const bool ice = app._platform.aorusIce;
        Text(ice ? L"B650M AORUS" : L"灯光总控", app._tfHeading, l, t + 11, 202, 30, p.ink);
        bool online = app._snap.motherboardRgb.connected;
        Dot(l + 3, t + 56, 3, online ? p.main.fill : p.muted);
        Text(online ? (ice ? L"ELITE AX ICE   ·   IT5701" : L"主板灯控   ·   USB HID") : L"未检测到主板灯控",
             app._tfSmall, l + 13, t + 44, 198, 23, p.secondary);
        const bool wasRecording = record;
        record = false;
        Switch(CID_LIGHT_MASTER_TOGGLE, app._lightToggleAnim, l, t + 74, c.lightsEnabled, true, {});
        record = wasRecording;
        const bool sync =
            c.syncRamWithMotherboard && c.ramEnabled && app._snap.ramRgb.available && app._snap.isAdmin;
        std::wstring effect = !c.lightsEnabled ? L"灯光已关闭" : sync ? L"同步灯效" : L"灯光已开启";
        if (c.lightsEnabled) {
            for (int i = 0; i < 5; ++i)
                if (_stricmp(c.mbMode.c_str(), kMbModeIds[i]) == 0)
                    effect += std::wstring(L"  ·  ") + kMbModeLabelsW[i];
        }
        Text(effect, app._tfSmall, l + 46, t + 72, 155, 24, p.ink);
    } else if (cooling) {
        Color temperature = !thermal ? p.muted : f.cpuTempC >= 85 ? p.error : f.cpuTempC >= 75 ? p.amber : p.ink;
        const auto cpu = app._platform.cpuLabel.empty() ? std::wstring(L"CPU") : Utf8ToWide(app._platform.cpuLabel);
        Text(cpu, cpu.size() <= 12 ? app._tfBrand : app._tfBody, l, t + 10, 135, 32, p.ink);
        wchar_t tempBuf[16];
        Text(thermal ? FormatInt(tempBuf, f.cpuTempC, {}, L"°C") : std::wstring_view(L"--°C"), app._tfMonoLg, l + 120,
             t + 8, 85, 36, temperature, Right);
        const int temps[] = {f.systemTempC, f.vrmTempC, f.pchTempC};
        const wchar_t* labels[] = {L"主板", L"VRM", L"PCH"};
        for (int i = 0; i < 3; ++i) {
            float a = l + i * 68;
            Text(labels[i], app._tfSmall, a, t + 53, 52, 18, p.secondary);
            Text(thermal ? FormatInt(tempBuf, temps[i], {}, L"°C") : std::wstring_view(L"--°C"), app._tfMonoMd, a,
                 t + 73, 60, 24, thermal ? p.ink : p.muted);
            if (i) Line(a - 13, t + 59, a - 13, t + 91, p.divider);
        }
    } else {
        const auto& m = app._snap.mouse;
        auto name = m.connected ? Utf8ToWide(m.deviceName) : L"鼠标未连接";
        if (name.size() > 22) name = name.substr(0, 21) + L"…";
        Text(name, name.size() > 18 ? app._tfTitle : app._tfBrand, l, t + 12, 210, 31, p.ink);
        if (m.connected) {
            Icon(m.isWired ? Glyph::Usb : Glyph::Wireless, l, t + 47, 16, p.accent);
            const wchar_t* link = m.isWired ? L"USB 有线" : L"LIGHTSPEED 无线";
            wchar_t linkBuf[48];
            std::wstring_view linkText = link;
            if (!m.protocolVersion.empty()) {
                int n = std::swprintf(linkBuf, 48, L"%ls   ·   HID++ %.*hs", link,
                                      static_cast<int>(std::min<size_t>(m.protocolVersion.size(), 12)),
                                      m.protocolVersion.c_str());
                if (n > 0) linkText = {linkBuf, static_cast<size_t>(std::min(n, 47))};
            }
            Text(linkText, app._tfSmall, l + 21, t + 43, 187, 24, p.secondary);
        } else {
            Dot(l + 3, t + 54, 3, p.muted);
            Text(L"鼠标休眠或接收器离线", app._tfSmall, l + 13, t + 42, 197, 24, p.secondary);
        }
        if (m.connected && m.hasBattery) {
            int percent = std::clamp(m.batteryPercent, 0, 100);
            bool charging = m.IsCharging();
            Color battery = percent <= c.lowBatteryThreshold && !charging ? p.error : p.accent;
            Box(l, t + 78, 26, 13, 3, 0, battery, 1.25f);
            Box(l + 27.6f, t + 82, 2, 5, 1, battery);
            if (percent) Box(l + 2.6f, t + 80.6f, std::max(2.0f, 20.8f * percent / 100), 7.8f, 1.6f, battery);
            wchar_t pctBuf[16];
            Text(FormatInt(pctBuf, percent, {}, L"%"), app._tfMonoMd, l + 37, t + 72, 42, 24, battery);
            if (charging) {
                Icon(Glyph::Bolt, l + 80, t + 77, 14, battery);
                Text(L"充电中", app._tfSmall, l + 97, t + 72, 66, 24, p.secondary);
            } else if (percent <= c.lowBatteryThreshold)
                Text(L"电量低", app._tfSmall, l + 79, t + 72, 66, 24, battery);
        } else
            Text(m.connected ? L"电量不可用" : L"当前离线  ·  唤醒后按 F5 刷新", app._tfSmall, l, t + 72, 212, 24,
                 p.muted);
    }
}

} // namespace checore
