#include "core/theme.hpp"
#include "core/types.hpp"
#include <algorithm>
#include <cmath>
#include <charconv>

namespace checore::theme {
namespace {

constexpr Color kBlack = 0xFF000000, kWhite = 0xFFFFFFFF;
constexpr Color Mix(Color a, Color b, unsigned percent) {
    const auto channel = [&](int shift) {
        const unsigned x = (a >> shift) & 255, y = (b >> shift) & 255;
        return (x * (100 - percent) + y * percent + 50) / 100;
    };
    return (a & 0xFF000000) | channel(16) << 16 | channel(8) << 8 | channel(0);
}

double Luminance(Color c) {
    const auto linear = [](unsigned byte) {
        const double s = byte / 255.0;
        return s <= .04045 ? s / 12.92 : std::pow((s + .055) / 1.055, 2.4);
    };
    return .2126 * linear((c >> 16) & 255) + .7152 * linear((c >> 8) & 255) + .0722 * linear(c & 255);
}

// Give very pale or deep light colors a recognisable hue on the opposite
// surface. Limit the stretch near grey so a one-byte difference stays subtle.
Color Pigment(Color source) {
    const unsigned r = (source >> 16) & 255, g = (source >> 8) & 255, b = source & 255;
    const unsigned low = std::min({r, g, b}), span = std::max({r, g, b}) - low;
    if (!span) return source;
    const auto channel = [&](unsigned c) { return (c - low) * 255 / span; };
    const Color hue = kBlack | channel(r) << 16 | channel(g) << 8 | channel(b);
    return Mix(source, hue, std::min({span, 65u, (255 - span) / 2}));
}

// Only adjust a color when it would disappear against the surface. Use
// stricter limits for small text than for icons and tracks. This runs at
// palette changes, never in the pixel loop or an animation timer.
Color Fit(Color source, bool dark, double limit) {
    const auto legible = [&](Color c) {
        const double y = Luminance(c);
        return dark ? y >= limit : y <= limit;
    };
    if (legible(source)) return source;
    const Color base = Pigment(source);
    const Color end = dark ? kWhite : kBlack;
    unsigned lo = 0, hi = 100;
    while (lo < hi) {
        const unsigned mid = (lo + hi) / 2;
        if (legible(Mix(base, end, mid)))
            hi = mid;
        else
            lo = mid + 1;
    }
    return Mix(base, end, hi);
}
} // namespace

const SpectrumColors& Spectrum(bool dark) {
    static constexpr SpectrumColors night{0xFFFF8C91, 0xFFFFBB60, 0xFFA6E67F, 0xFF51EECA,
                                          0xFF56B9FB, 0xFFA396FF, 0xFFF684E7};
    static constexpr SpectrumColors day{0xFFC0364A, 0xFFA36308, 0xFF4A812E, 0xFF007970,
                                        0xFF136BAE, 0xFF6448CD, 0xFFA5349A};
    return dark ? night : day;
}

Color FromHex(const std::string& hex) {
    // Settings are already normalized. Avoid allocating or normalizing
    // strings again when checking a cached frame or an in-progress swatch.
    const auto* end = hex.data() + hex.size();
    const auto* start = hex.data() + (hex.starts_with('#') ? 1 : 0);
    if (end - start != 6) return kWhite;
    Color rgb = 0;
    const auto parsed = std::from_chars(start, end, rgb, 16);
    return parsed.ec == std::errc{} && parsed.ptr == end ? kBlack | rgb : kWhite;
}

Lights Lights::FromConfig(const AppConfig& config) {
    if (!config.lightsEnabled) return {};
    const auto multi = [](const std::string& mode) {
        if (mode == "Static") return false;
        return _stricmp(mode.c_str(), "ColorCycle") == 0 || _stricmp(mode.c_str(), "Wave") == 0 ||
               _stricmp(mode.c_str(), "Rainbow") == 0 || _stricmp(mode.c_str(), "Cycle") == 0 ||
               _stricmp(mode.c_str(), "Spectrum") == 0;
    };
    Lights lights;
    if (config.mbBrightness > 0 && _stricmp(config.mbMode.c_str(), "Off") != 0) {
        lights.board = FromHex(config.mbColorHex);
        lights.boardSpectrum = multi(config.mbMode);
    }
    if (config.ramEnabled) {
        if (config.syncRamWithMotherboard) {
            lights.ram = lights.board;
            lights.ramSpectrum = lights.boardSpectrum;
        } else if (config.ramBrightness > 0 && _stricmp(config.ramMode.c_str(), "Off") != 0) {
            lights.ram = FromHex(config.ramColorHex);
            lights.ramSpectrum = multi(config.ramMode);
        }
    }
    if (config.kbEnabled) {
        if (config.syncKbWithMotherboard) {
            lights.keyboard = lights.board;
            lights.keyboardSpectrum = lights.boardSpectrum;
        } else if (config.kbBrightness > 0 && _stricmp(config.kbMode.c_str(), "Off") != 0) {
            lights.keyboard = FromHex(config.kbColorHex);
            lights.keyboardSpectrum = multi(config.kbMode);
        }
    }
    return lights;
}

Signal MakeSignal(Color light, bool dark) {
    const Color fill = light ? Fit(light, dark, dark ? .345 : .258) : (dark ? 0xFFB1B6BF : 0xFF59616C);
    return {fill, Luminance(fill) > .179 ? kBlack : kWhite};
}

Palette MakePalette(Lights lights, bool dark) {
    Palette p{};
    p.dark = dark;
    p.lights = lights;
    const Color light = lights.Primary();
    p.main = MakeSignal(light, dark);
    p.memory = lights.ram && lights.ram != light ? MakeSignal(lights.ram, dark) : p.main;
    p.keyboard = lights.keyboard && lights.keyboard != light ? MakeSignal(lights.keyboard, dark) : p.main;
    const Color tone = p.main.fill;
    p.accent = Fit(light ? light : tone, dark, dark ? .465 : .113);
    p.onAccent = dark ? 0xFF111419 : kWhite;
    p.tint = Mix(dark ? 0xFF171A20 : kWhite, tone, dark ? 19 : 12);
    p.outline = Mix(dark ? 0xFF1D212A : kWhite, tone, dark ? 72 : 74);

    // Keep the neutral surfaces quiet. The strongest reflection belongs to
    // the device illustration, away from labels on the left of the card.
    p.backdrop = Mix(dark ? 0xFF0C0E12 : 0xFFE7EBF0, tone, 3);
    p.chassis = Mix(dark ? 0xFC14161B : 0xFEFDFDFE, tone, 1);
    p.border = dark ? 0x2CFFFFFF : 0x28111B31;
    p.divider = dark ? 0x1FFFFFFF : 0x231B223D;
    p.tile = Mix(dark ? 0xFF21242A : 0xFFF0F2F5, tone, 2);
    p.rail = Mix(dark ? 0xFF393D44 : 0xFFDBDEE4, tone, 4);
    p.field = dark ? 0xFF111419 : kWhite;
    p.hover = dark ? 0x12FFFFFF : 0x0E1B2240;
    p.press = dark ? 0x20FFFFFF : 0x181B2240;
    p.ink = dark ? 0xFFF9FAFC : 0xFF171B25;
    p.secondary = dark ? 0xFFC3C8D2 : 0xFF424C5E;
    p.muted = dark ? 0xFFA8ABBA : 0xFF626B7C;
    p.disabled = dark ? 0xFF868B98 : 0xFF798393;
    p.amber = dark ? 0xFFF2BF71 : 0xFF994E00;
    p.error = dark ? 0xFFFF859D : 0xFFB8254B;
    p.heroStart = Mix(dark ? 0xFF1C1F26 : 0xFFF6F8FB, tone, dark ? 6 : 3);
    p.heroEnd = Mix(dark ? 0xFF1C1F27 : 0xFFF5F7FB, tone, dark ? 20 : 16);
    p.heroLine = Mix(dark ? 0x61181D27 : 0x50ECF0F5, tone, 43);
    p.heroGlow = Mix(tone, kWhite, dark ? 8 : 36);
    p.fanLine = Mix(p.secondary, tone, 24);
    return p;
}
} // namespace checore::theme
