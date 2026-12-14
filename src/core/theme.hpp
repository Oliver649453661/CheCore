#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace checore {
struct AppConfig;

namespace theme {
using Color = uint32_t; // Straight ARGB. Zero denotes an unlit zone, distinct from opaque black.

struct Lights {
    Color board = 0, ram = 0;
    bool boardSpectrum = false, ramSpectrum = false;
    constexpr bool operator==(const Lights&) const = default;
    constexpr Color Primary() const { return board ? board : ram; }
    constexpr bool Spectrum() const { return board ? boardSpectrum : ramSpectrum; }
    static Lights FromConfig(const AppConfig& config);
};

struct Signal {
    Color fill, onFill;
};

struct Palette {
    Lights lights;
    bool dark;
    Color backdrop, chassis, border, divider, tile, rail, field, hover, press;
    Color ink, secondary, muted, disabled;
    Color accent, onAccent, tint, outline, amber, error;
    Color heroStart, heroEnd, heroLine, heroGlow, fanLine;
    Signal main, memory;
};

// Static stops for firmware-driven effects. A phase cannot be read back.
using SpectrumColors = std::array<Color, 7>;
const SpectrumColors& Spectrum(bool dark);
Color FromHex(const std::string& hex);
Signal MakeSignal(Color light, bool dark);
Palette MakePalette(Lights lights, bool dark);
} // namespace theme
} // namespace checore
