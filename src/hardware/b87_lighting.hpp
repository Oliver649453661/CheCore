#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace checore::b87 {

using Rgb = std::array<uint8_t, 3>;
using Frame = std::array<Rgb, 126>; // B87 LED matrix, 21 columns of six slots

struct Scene {
    int effect = 0;
    Rgb color{}; // already scaled to one of the four hardware brightness levels
    int speed = 0;
    bool operator==(const Scene&) const = default;
};

bool IsSpectrum(int effect);
bool IsDarkIdle(int effect);
bool IsAnimated(int effect);
bool SameOutput(const Scene& a, const Scene& b);
bool NeedsWrite(const Scene& scene, bool explicitSave);
uint32_t Pack(const Scene& scene);
bool Unpack(uint64_t word, uint64_t speed, Scene& out);
uint32_t FrameInterval(const Scene& scene, bool wired);
Scene MakeScene(int effect, Rgb color, int brightness, int speed);
Frame Render(const Scene& scene, uint64_t elapsedMs);
Frame Blend(const Frame& from, const Frame& to, double progress);
bool IsSolid(const Frame& frame);

// A complete wireless frame fits in a single message. Unnamed LEDs are dark.
constexpr size_t kMaxGroups = 16;
struct GroupedFrame {
    std::array<uint8_t, Frame{}.size() + 4 * kMaxGroups> bytes{};
    size_t size = 0;
};
GroupedFrame EncodeGroups(const Frame& frame, Frame* encoded = nullptr);

// Timings are guards inferred from related firmware, not LED feedback.
// Never refresh a RAM frame while waiting to persist the last selection.
constexpr uint64_t kRamSettleMs = 2080;
constexpr uint64_t WriteReadyAt(uint64_t lastRam, uint64_t lastWrite, bool wired) {
    const auto ram = lastRam ? lastRam + kRamSettleMs : 0;
    const auto flash = lastWrite ? lastWrite + (wired ? 240 : 660) : 0;
    return ram > flash ? ram : flash;
}

} // namespace checore::b87
