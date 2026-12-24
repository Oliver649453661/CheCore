#include "panel/painter.hpp"

namespace checore {
using namespace panel;

void D2dPanelApp::Painter::Box(float l, float t, float w, float h, float r, Color fill, Color edge, float stroke) {
    if (w <= 0 || h <= 0 || !Visible(l - stroke, t - stroke, w + 2 * stroke, h + 2 * stroke)) return;
    r = std::min({r, w * 0.5f, h * 0.5f});
    const auto box = D2D1::RoundedRect({l, t, l + w, t + h}, r, r);
    if (fill) rt->FillRoundedRectangle(box, Ink(fill));
    if (edge) rt->DrawRoundedRectangle(box, Ink(edge), stroke);
}

void D2dPanelApp::Painter::Line(float l, float t, float r, float b, Color color, float width) {
    rt->DrawLine({l, t}, {r, b}, Ink(color), width, app._roundStroke);
}

void D2dPanelApp::Painter::Dot(float cx, float cy, float radius, Color color, float stroke) {
    auto e = D2D1::Ellipse({cx, cy}, radius, radius);
    if (stroke > 0)
        rt->DrawEllipse(e, Ink(color), stroke);
    else
        rt->FillEllipse(e, Ink(color));
}

void D2dPanelApp::Painter::Icon(Glyph glyph, float l, float t, float size, Color color, float stroke) {
    if (glyph == Glyph::Count || !Visible(l - 1, t - 1, size + 2, size + 2)) return;
    auto* path = (*app._iconCache)[glyph];
    if (!path) return;
    D2D1_MATRIX_3X2_F before;
    rt->GetTransform(&before);
    rt->SetTransform(D2D1::Matrix3x2F::Scale(size / 24, size / 24) * D2D1::Matrix3x2F::Translation(l, t) * before);
    if (stroke == 0 || glyph == Glyph::Bolt || glyph == Glyph::Brand || glyph == Glyph::Core)
        rt->FillGeometry(path, Ink(color));
    else
        rt->DrawGeometry(path, Ink(color), stroke, app._roundStroke);
    rt->SetTransform(before);
}

void D2dPanelApp::Painter::Text(std::wstring_view s, IDWriteTextFormat* font, float l, float t, float w, float h,
                                Color color, Align align) {
    if (s.empty() || !Visible(l, t, w, h)) return;
    Ink(color);
    if (app.TryDrawMonoNumber(s, font, l, t, w, h, align)) return;
    if (auto* layout = app.GetCachedTextLayout(s, font, w, h, align))
        rt->DrawTextLayout({l, t}, layout, brush,
                           D2D1_DRAW_TEXT_OPTIONS(D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_NO_SNAP));
}

void D2dPanelApp::Painter::Track(ControlId id, float l, float t, float w, float h, bool enabled,
                                 std::wstring_view tip, bool scroll) {
    if (!record) return;
    app._hitIndex[id] = static_cast<int>(app._hits.size());
    app._hits.push_back({id, l, t, w, h, enabled, scroll, tip});
}

void D2dPanelApp::Painter::InMotion(float l, float t, float w, float h) {
    float scale = app._dpi / 96;
    RECT rect{LONG(std::floor((l - 2) * scale)), LONG(std::floor((t - 2) * scale)),
              LONG(std::ceil((l + w + 2) * scale)), LONG(std::ceil((t + h + 2) * scale))};
    UnionRect(&motion, &motion, &rect);
}

void D2dPanelApp::Painter::Button(ControlId id, float l, float t, float w, float h, std::wstring_view label,
                                  Glyph glyph, bool primary, bool enabled, std::wstring_view tip) {
    Track(id, l, t, w, h, enabled, tip);
    if (!Visible(l - 2, t - 2, w + 4, h + 4)) return;
    const bool hot = enabled && app._hoverId == id, down = enabled && app._pressedId == id;
    const Color fg = !enabled ? p.disabled : primary ? p.onAccent : hot ? p.accent : p.ink;
    Box(l, t, w, h, 8, primary && enabled ? p.accent : p.tile, hot && !primary ? p.outline : 0);
    if (down || hot) Box(l, t, w, h, 8, down ? p.press : p.hover);
    float dy = down ? 1 : 0;
    if (glyph != Glyph::Count) {
        float left = label.empty() ? (w - 16) / 2 : 10;
        Icon(glyph, l + left, t + (h - 16) / 2 + dy, 16, fg);
        l += 21;
        w -= 20;
    }
    Text(label, app._tfSmall, l, t + dy, w, h, fg, Center);
}

void D2dPanelApp::Painter::Switch(ControlId id, ToggleAnim& anim, float l, float t, bool on, bool enabled,
                                  std::wstring_view tip) {
    Track(id, l - 3, t - 4, 42, 28, enabled, tip, id != CID_AUTOSTART_TOGGLE);
    if (!Visible(l - 3, t - 4, 42, 28)) return;
    bool moving = false;
    anim.Step(on, enabled && app._pressedId == id, dt, animate && enabled, moving, app._paintSeq);
    if (moving) InMotion(l - 2, t - 2, 40, 24);
    const float f = ClampF(anim.pos.x, 0, 1);
    const auto& signal = id == CID_RAM_ENABLE_TOGGLE ? p.memory
                         : (id == CID_KB_ENABLE_TOGGLE || id == CID_LIGHT_KB_ENABLE_TOGGLE) ? p.keyboard
                                                                                            : p.main;
    Box(l, t, 36, 20, 10, p.rail);
    if (f > 0) Box(l, t, 36, 20, 10, Alpha(signal.fill, unsigned((enabled ? 255 : 90) * f)));
    if (enabled && app._hoverId == id) Box(l, t, 36, 20, 10, p.hover, p.outline);
    const float center = l + 10 + 16 * f, lens = ClampF(anim.lens.x, 0, 1);
    Box(center - 7 - lens, t + 3, 14 + 2 * lens, 14, 7, app._isDark && f > 0.5f ? p.onAccent : 0xFFFFFFFF);
}

void D2dPanelApp::Painter::Segments(ControlId first, float l, float t, float w, float h,
                                    std::span<const Option> options, int selected, IDWriteTextFormat* font,
                                    SegmentSelection* anim) {
    const int n = int(options.size());
    const float gap = n == 2 ? 0 : 5, step = (w + gap) / n, width = step - gap;
    if (record)
        for (int i = 0; i < n; ++i)
            Track(ControlId(first + i), l + i * step, t, width, h, options[i].enabled, options[i].tip);
    if (!Visible(l - 2, t - 2, w + 4, h + 4)) return;
    const bool active = selected >= 0 && selected < n && options[selected].enabled;
    float position = float(selected), stretch = 0, glow = 0;
    if (anim) {
        bool moving = false;
        position = anim->Position(selected, dt, animate && active, moving, stretch, glow, app._paintSeq);
        if (moving) InMotion(l - 1, t - 1, w + 2, h + 2);
    }
    if (n == 2)
        Box(l, t, w, h, 8, p.tile);
    else
        for (int i = 0; i < n; ++i) Box(l + i * step, t, width, h, 8, p.tile);
    if (active) {
        const float pad = n == 2 ? 2.5f : 0.5f;
        const float sw = width * (1 + stretch) - 2 * pad;
        const float sx = ClampF(l + position * step + pad - stretch * width / 2, l + pad, l + w - pad - sw);
        Box(sx, t + pad, sw, h - 2 * pad, n == 2 ? 6 : 7.5f, p.tint, p.outline);
        if (glow > 0.01f) Box(sx, t + pad, sw, h - 2 * pad, 7, Alpha(p.accent, unsigned(30 * glow)));
    }
    for (int i = 0; i < n; ++i) {
        const auto& opt = options[i];
        const float sx = l + i * step;
        if (!Visible(sx - 1, t - 1, width + 2, h + 2)) continue;
        const bool down = opt.enabled && app._pressedId == first + i;
        const bool hot = opt.enabled && app._hoverId == first + i;
        if (hot || down) Box(sx, t, width, h, 8, down ? p.press : p.hover);
        const Color color = !opt.enabled ? p.disabled : i == selected ? p.accent : hot ? p.ink : p.secondary;
        Text(opt.label, font, sx, t + (down ? 1 : 0), width, h, color, Center);
    }
}

void D2dPanelApp::Painter::Slider(ControlId id, float l, float t, float w, float fraction, bool enabled) {
    Track(id, l, t, w, 24, enabled);
    if (!Visible(l - 3, t - 2, w + 6, 28)) return;
    const float left = l + kSliderInset, right = l + w - kSliderInset;
    const float thumb = left + ClampF(fraction, 0, 1) * (right - left);
    const bool hot = enabled && (app._hoverId == id || app._draggingSlider == id);
    const float lens = app._sliderAnimId == id ? ClampF(app._sliderLensSpring.x, 0, 1) : 0;
    const float radius = 7.2f + (hot ? 0.7f : 0) + lens;
    const auto& signal = id == CID_RAM_BRI_SLIDER ? p.memory
                         : (id == CID_KB_BRI_SLIDER || id == CID_KB_SPD_SLIDER || id == CID_LIGHT_KB_BRI_SLIDER)
                               ? p.keyboard
                               : p.main;
    Box(left - 1, t + 10, right - left + 2, 4, 2, p.rail);
    Box(left - 1, t + 10, thumb - left + 1, 4, 2, enabled ? signal.fill : p.disabled);
    if (hot || lens > 0.05f) Dot(thumb, t + 12, 11, Alpha(signal.fill, 38));
    Dot(thumb, t + 13.4f, radius + 0.6f, 0x26030A11);
    Dot(thumb, t + 12, radius, enabled ? signal.fill : p.disabled);
    Dot(thumb, t + 12, radius - 2.6f, enabled ? p.onAccent : 0xFFFFFFFF);
}

void D2dPanelApp::Painter::Input(ControlId id, float l, float t, float w) {
    bool hex = id == CID_LIGHT_HEX_INPUT;
    Track(id, l, t, w, 30, true, hex ? L"输入 #RRGGBB，回车应用" : L"100–25600 DPI，步进 50");
    if (!Visible(l - 2, t - 2, w + 4, 34)) return;
    bool focused = app._focusedInput == id;
    Box(l, t, w, 30, 8, p.field, focused ? p.accent : app._hoverId == id ? p.outline : p.border);
    if (focused && app._replaceInput) Box(l + 5, t + 5, w - 10, 20, 4, p.tint);
    if (hex) {
        // Preview only complete values. Editing never changes the panel theme
        // until the user presses Enter or clicks the apply button.
        const auto& color = focused ? app._hexEditText : app._config.mbColorHex;
        wchar_t label[7];
        const size_t count = std::min(color.size(), std::size(label));
        std::copy_n(color.data(), count, label);
        Text({label, count}, app._tfMonoSm, l + 10, t, w - 22, 30, p.ink);
        const bool complete = color.size() == (color.starts_with('#') ? 7u : 6u);
        const Color chip = complete ? theme::FromHex(color) : p.field;
        if (complete) Dot(l + w - 10, t + 15, 4, chip);
        // Only outline an empty chip or one close to the input background.
        auto nearField = [&](int shift) {
            return std::abs(int((chip >> shift) & 255) - int((p.field >> shift) & 255)) < 64;
        };
        if (nearField(0) && nearField(8) && nearField(16))
            Dot(l + w - 10, t + 15, 4.35f, Alpha(p.secondary, 120), .75f);
    } else {
        if (focused) {
            wchar_t label[16];
            const size_t count = std::min(app._dpiEditText.size(), std::size(label));
            std::copy_n(app._dpiEditText.data(), count, label);
            Text({label, count}, app._tfMonoMd, l, t, w, 30, p.ink, Center);
        } else {
            wchar_t num[16];
            Text(FormatInt(num, app._pendingDpi), app._tfMonoMd, l, t, w, 30, p.ink, Center);
        }
    }
    // Caret is composited once on the final DIB, never baked into a tile.
}

void D2dPanelApp::Painter::Caption(Glyph glyph, std::wstring_view text, float top) {
    Icon(glyph, x, top + 4, 18, p.secondary);
    Text(text, app._tfTitle, x + 25, top, 168, 26, p.ink);
}

void D2dPanelApp::Painter::Swatches(ControlId first, float l, float top, float w, const std::string& selected,
                                    bool enabled) {
    if (!record && !Visible(l - 2, top - 1, w + 4, 32)) return;
    constexpr Color colors[] = {0xFFDCEEFF, 0xFFFFFFFF, 0xFF38BDF8, 0xFF2563EB,
                                0xFF22C55E, 0xFFF59E0B, 0xFFEF4444, 0xFFA855F7};
    static_assert(std::size(colors) == std::size(kSwatchHexes));
    for (int i = 0; i < 8; ++i) {
        float cx = l + 13 + (w - 26) * i / 7;
        auto id = ControlId(first + i);
        if (record) Track(id, cx - 13, top, 26, 30, enabled, kSwatchNamesW[i]);
        if (!Visible(cx - 14, top, 28, 30)) continue;
        const bool active = selected == kSwatchHexes[i];
        const bool hot = enabled && app._hoverId == id;
        const float r = active ? 9 : hot ? 11.5f : 10.5f;
        if (active) Dot(cx, top + 15, 12, p.ink, 1.5f);
        Dot(cx, top + 15, r, enabled ? colors[i] : Alpha(colors[i], 88));
        Dot(cx, top + 15, r, 0x290C1724, 0.8f);
        if (active) Icon(Glyph::Check, cx - 6.5f, top + 8.5f, 13, i == 3 || i >= 6 ? 0xFFFFFFFF : 0xFF10202C, 2.6f);
    }
}

} // namespace checore
