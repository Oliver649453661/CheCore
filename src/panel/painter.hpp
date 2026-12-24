#pragma once

#include "panel/app.hpp"
#include "panel/icons.hpp"
#include <dwrite.h>
#include <span>

namespace checore {

// The painter is a non-owning view of a single frame. Only its first pass records
// hits, including controls outside the viewport that the next scroll can expose.
struct D2dPanelApp::Painter {
    using Color = panel::Color;
    using Glyph = d2d_icons::Glyph;
    enum Align {
        Left = DWRITE_TEXT_ALIGNMENT_LEADING,
        Right = DWRITE_TEXT_ALIGNMENT_TRAILING,
        Center = DWRITE_TEXT_ALIGNMENT_CENTER
    };
    struct Option {
        std::wstring_view label;
        bool enabled = true;
        std::wstring_view tip{};
    };

    D2dPanelApp& app;
    const theme::Palette& p;
    const panel::Layout& bounds;
    ID2D1RenderTarget* rt;
    ID2D1SolidColorBrush* brush;
    float x, y, dt;
    bool animate, record = false;
    RECT motion{};
    D2D1_RECT_F clip{};

    explicit Painter(D2dPanelApp& a, float seconds, bool animated)
        : app(a), p(a.GetPalette()), bounds(a._layout), rt(a._rt), brush(a._br), x(bounds.left + panel::kPadX),
          y(bounds.ViewTop() - a._scrollOffset), dt(seconds), animate(animated) {}

    static D2D1_COLOR_F Rgba(Color c) { return D2D1::ColorF(c & 0xffffff, float(c >> 24) / 255); }
    static Color Alpha(Color c, unsigned alpha) { return (c & 0xffffff) | (alpha << 24); }
    static std::wstring_view FormatInt(wchar_t (&buf)[16], int value, std::wstring_view prefix = {},
                                       std::wstring_view suffix = {}) {
        size_t pos = 0;
        auto put = [&](std::wstring_view s) {
            for (wchar_t c : s)
                if (pos < 16) buf[pos++] = c;
        };
        put(prefix);
        unsigned u = value < 0 ? static_cast<unsigned>(-(value + 1)) + 1u : static_cast<unsigned>(value);
        if (value < 0 && pos < 16) buf[pos++] = L'-';
        wchar_t digits[12];
        size_t dn = 0;
        do {
            digits[dn++] = static_cast<wchar_t>(L'0' + (u % 10));
            u /= 10;
        } while (u);
        while (dn && pos < 16) buf[pos++] = digits[--dn];
        put(suffix);
        return {buf, pos};
    }
    bool Visible(float l, float t, float w, float h) const {
        return l < clip.right && t < clip.bottom && l + w > clip.left && t + h > clip.top;
    }
    bool Row(float t, float h) const { return Visible(x - 4, t - 3, panel::kContentW + 8, h + 6); }
    ID2D1SolidColorBrush* Ink(Color color) {
        brush->SetColor(Rgba(color));
        return brush;
    }
    void Box(float l, float t, float w, float h, float r, Color fill, Color edge = 0, float stroke = 1);
    void Line(float l, float t, float r, float b, Color color, float width = 1);
    void Dot(float cx, float cy, float radius, Color color, float stroke = 0);
    void Icon(Glyph glyph, float l, float t, float size, Color color, float stroke = 1.85f);
    void Text(std::wstring_view s, IDWriteTextFormat* font, float l, float t, float w, float h, Color color,
              Align align = Left);
    void Track(ControlId id, float l, float t, float w, float h, bool enabled = true, std::wstring_view tip = {},
               bool scroll = true);
    void InMotion(float l, float t, float w, float h);
    void Button(ControlId id, float l, float t, float w, float h, std::wstring_view label,
                Glyph glyph = Glyph::Count, bool primary = false, bool enabled = true, std::wstring_view tip = {});
    void Switch(ControlId id, ToggleAnim& anim, float l, float t, bool on, bool enabled, std::wstring_view tip);
    void Segments(ControlId first, float l, float t, float w, float h, std::span<const Option> options,
                  int selected, IDWriteTextFormat* font, SegmentSelection* anim = nullptr);
    void Slider(ControlId id, float l, float t, float w, float fraction, bool enabled = true);
    void Input(ControlId id, float l, float t, float w);
    void Caption(Glyph glyph, std::wstring_view text, float top);
    void Swatches(ControlId first, float l, float top, float w, const std::string& selected, bool enabled);
    void Confirm(float top, bool mouse);
    void Paint(bool interior, bool live);
    void Header();
    void Footer();
    void Overlays();
    void Hero();
    void MouseArt(float centerX, float centerY);
    void KeyboardArt(float centerX, float centerY);
    void FanArt(float centerX, float centerY, Color color);
    void LightArt(float centerX, float centerY);
    void MousePage();
    void KeyboardPage();
    void CoolingPage();
    void FanDrawer(float top);
    void LightingPage();
};

} // namespace checore
