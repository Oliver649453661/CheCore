#include "tray/icon.hpp"
#include <algorithm>
#include <cmath>

namespace checore {
namespace {

// Rounded-box inclusion in a 24-unit viewport. Squared distances keep the
// four-by-four coverage pass inexpensive even at the smallest icon sizes.
bool Inside(float x, float y, float l, float t, float r, float b, float radius) {
    const float dx = std::max({l + radius - x, x - r + radius, 0.0f});
    const float dy = std::max({t + radius - y, y - b + radius, 0.0f});
    return dx * dx + dy * dy <= radius * radius;
}

bool Bolt(float x, float y) {
    if (y < 6 || y > 18) return false;
    if (y < 11) return x >= 13.6f - 0.87f * (y - 6) && x <= 14.1f - 0.32f * (y - 6);
    if (y <= 13) return x >= 7.2f && x <= 15.2f;
    return x >= 10 - 0.32f * (y - 13) && x <= 13.8f - 0.95f * (y - 13);
}

} // namespace

uint64_t BatteryIconKey(const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar, theme::Lights lights) {
    const int size = std::clamp(GetSystemMetrics(SM_CXSMICON), 16, 48);
    const int pct = (mouse.connected && mouse.hasBattery) ? std::clamp(mouse.batteryPercent, 0, 100) : 0;
    const int low = std::clamp(lowThreshold, 0, 100);
    const uint64_t flags = unsigned(mouse.connected) | (unsigned(mouse.hasBattery) << 1) |
                           (unsigned(lightTaskbar) << 2) | (unsigned(lights.Spectrum()) << 3);
    return flags | (uint64_t(uint8_t(pct)) << 8) | (uint64_t(uint8_t(mouse.chargingState)) << 16) |
           (uint64_t(uint8_t(low)) << 24) | (uint64_t(lights.Primary() & 0x00FFFFFFu) << 32) |
           (uint64_t(uint8_t(size)) << 56) | (uint64_t(lights.Primary() ? 1u : 0u) << 4);
}

void RasterizeBattery(uint32_t* out, int size, const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar,
                      theme::Lights lights) {
    if (!out || size <= 0) return;
    const bool known = mouse.connected && mouse.hasBattery;
    const int pct = known ? std::clamp(mouse.batteryPercent, 0, 100) : 0;
    const bool charging = known && mouse.IsCharging();
    const bool low = known && !charging && pct <= lowThreshold;
    // A red light must not look like a warning. Only a low battery colors
    // the whole outline, which remains visible even at zero percent.
    const auto accent = theme::MakeSignal(lights.Primary(), !lightTaskbar);
    const auto* band = !low && lights.Spectrum() ? &theme::Spectrum(!lightTaskbar) : nullptr;
    const uint32_t signal = low ? (lightTaskbar ? 0xFFC71F3D : 0xFFFF7086) : accent.fill;
    const uint32_t frame = low ? signal : (lightTaskbar ? 0xFF172633u : 0xFFEBF4FAu);
    const uint32_t sign = band ? (lightTaskbar ? 0xFFFFFFFF : 0xFF000000) : accent.onFill;
    const float level = std::max(2.0f, 14.75f * pct / 100);
    const float step = 24.0f / size;
    constexpr int samples = 4, count = samples * samples;
    for (int row = 0; row < size; ++row) {
        const float rowY0 = row * step;
        if (rowY0 + step < 4.0f || rowY0 > 20.0f) {
            std::fill_n(out + row * size, size, 0u);
            continue;
        }
        for (int col = 0; col < size; ++col) {
            unsigned red = 0, green = 0, blue = 0, alpha = 0;
            for (int j = 0; j < samples; ++j) {
                const float y = (row + (j + 0.5f) / samples) * step;
                if (y < 4 || y > 20) continue;
                for (int i = 0; i < samples; ++i) {
                    const float x = (col + (i + 0.5f) / samples) * step;
                    uint32_t c = 0;
                    if (Inside(x, y, 0, 4, 21, 20, 4) && !Inside(x, y, 2, 6, 19, 18, 2))
                        c = frame;
                    else if (Inside(x, y, 22, 8.6f, 24, 15.4f, 1))
                        c = frame;
                    else if (pct && Inside(x, y, 3.4f, 7.25f, 3.4f + level, 16.75f, std::min(level / 2, 1.5f))) {
                        if (band) {
                            const auto stop = size_t(std::max(0.0f, x - 3.4f) * band->size() / level);
                            c = (*band)[std::min(stop, band->size() - 1)];
                        } else
                            c = signal;
                    }
                    if (charging && Bolt(x, y))
                        c = pct && x <= 3.4f + level && y >= 7.25f && y <= 16.75f ? sign : frame;
                    if (!known && y >= 8 && y <= 16) {
                        if (mouse.connected) {
                            if (Inside(x, y, 6.8f, 10.2f, 14.7f, 14.7f, 1) ||
                                ((std::abs(x - 8.7f) < 0.85f || std::abs(x - 12.8f) < 0.85f) && y <= 11) ||
                                (std::abs(x - 10.75f) < 0.85f && y >= 14))
                                c = frame;
                        } else if (std::abs(x - 10.75f + (y - 12) * 1.15f) < 1.35f)
                            c = frame;
                    }
                    red += (c >> 16) & 255;
                    green += (c >> 8) & 255;
                    blue += c & 255;
                    alpha += c >> 24;
                }
            }
            auto mean = [](uint32_t v) { return (v + count / 2) / count; };
            out[row * size + col] = (mean(alpha) << 24) | (mean(red) << 16) | (mean(green) << 8) | mean(blue);
        }
    }
}

HICON CreateBatteryTrayIcon(const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar, theme::Lights lights) {
    const int size = std::clamp(GetSystemMetrics(SM_CXSMICON), 16, 48);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* data = nullptr;
    HBITMAP bmp = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!bmp || !data) {
        if (bmp) DeleteObject(bmp);
        return nullptr;
    }
    RasterizeBattery(static_cast<uint32_t*>(data), size, mouse, lowThreshold, lightTaskbar, lights);
    uint16_t maskBits[48 * 3]{}; // Zero-initialized WORD-aligned 1bpp AND mask (max 48x48)
    ICONINFO icon{};
    icon.fIcon = TRUE;
    icon.hbmColor = bmp;
    icon.hbmMask = CreateBitmap(size, size, 1, 1, maskBits);
    HICON result = icon.hbmMask ? CreateIconIndirect(&icon) : nullptr;
    DeleteObject(bmp);
    if (icon.hbmMask) DeleteObject(icon.hbmMask);
    return result;
}

} // namespace checore
