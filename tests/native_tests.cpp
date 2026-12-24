#include "panel/app.hpp"
#include "panel/state.hpp"
#include "tray/icon.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <thread>

namespace checore {
using namespace panel;

namespace {
void Print(const std::string& text) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text.data(), DWORD(text.size()), &written, nullptr);
}

int Difference(const uint32_t* first, const uint32_t* second, int stride, RECT area) {
    int changed = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        for (int x = area.left; x < area.right; ++x) {
            int i = y * stride + x;
            if (first[i] == second[i]) continue;
            for (int shift : {0, 8, 16, 24}) {
                int a = (first[i] >> shift) & 255, b = (second[i] >> shift) & 255;
                if (std::abs(a - b) > 24) {
                    ++changed;
                    break;
                }
            }
        }
    }
    return changed;
}
} // namespace

bool D2dPanelApp::SelfTest(std::string& report) {
    int assertions = 0, frames = 0, maxSliceDiff = 0, maxScrollDiff = 0;
    std::string context;
    auto check = [&](bool pass, const char* expression, int line) {
        ++assertions;
        if (pass) return true;
        report = "FAIL " + context + " at line " + std::to_string(line) + ": " + expression + "\r\n";
        return false;
    };
#define REQUIRE(test)                                                                                              \
    do {                                                                                                           \
        if (!check((test), #test, __LINE__)) return false;                                                         \
    } while (false)
    // No production IPC, config, hardware workers, or firmware APIs in these tests.
    context = "HID++ transport IDs, feature versions and shell variants";
    std::array<uint8_t, 16> info{};
    info[6] = 0x0C;
    info[7] = 0x40;
    info[8] = 0x93;
    info[9] = 0xC0;
    info[10] = 0x94;
    constexpr ShellFinish variants[] = {ShellFinish::Black, ShellFinish::White,   ShellFinish::Magenta,
                                        ShellFinish::Red,   ShellFinish::Unknown, ShellFinish::Unknown};
    for (unsigned ext = 0; ext < std::size(variants); ++ext) {
        info[13] = static_cast<uint8_t>(ext);
        REQUIRE(HidppClient::DecodeIdentity(3, info).Finish() == variants[ext]);
    }
    info[13] = 3;
    REQUIRE(HidppClient::DecodeIdentity(0, info).family == MouseFamily::Unknown);
    REQUIRE(HidppClient::DecodeIdentity(1, info).Finish() == ShellFinish::Unknown);
    for (size_t n = 0; n < 14; ++n)
        REQUIRE(HidppClient::DecodeIdentity(3, std::span(info).first(n)).Finish() == ShellFinish::Unknown);
    std::swap(info[7], info[9]);
    std::swap(info[8], info[10]);
    REQUIRE(HidppClient::DecodeIdentity(2, info).Finish() == ShellFinish::Red);
    info[7] = 0xC5;
    info[8] = 0x47;
    REQUIRE(HidppClient::DecodeIdentity(3, info).family == MouseFamily::Unknown);

    context = "BY keyboard protocol framing, identity and safety guards";
    {
        auto idPkt = ByKeyboardClient::BuildPacket(0x05, 1, 0, 0, {});
        REQUIRE(idPkt[0] == 0x13 && idPkt[1] == 0x05 && idPkt[2] == 1 && idPkt[19] == 0x19);
        const std::array<uint8_t, 20> b87Reply = {0x13, 0x05, 0x01, 0x00, 0x0A, 0x03, 0x00, 0x00, 0x00, 0x01,
                                                  0x54, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8B};
        auto kbId = ByKeyboardClient::DecodeIdentityReply(b87Reply);
        REQUIRE(kbId.family == KeyboardFamily::IlovbeeB87 && kbId.finish == KeyboardFinish::BeeForest);
        REQUIRE(kbId.firmwareVersion == "1.0");
        auto badCsum = b87Reply;
        badCsum[19] ^= 1;
        REQUIRE(ByKeyboardClient::DecodeIdentityReply(badCsum).family == KeyboardFamily::Unknown);
        auto otherModel = b87Reply;
        otherModel[10] = 0x99;
        otherModel[19] = ByKeyboardClient::Checksum(std::span<const uint8_t>(otherModel.data(), 19));
        REQUIRE(ByKeyboardClient::DecodeIdentityReply(otherModel).family == KeyboardFamily::Unknown);

        const std::array<uint8_t, 6> wiredPsd = {0x03, 0x00, 0x00, 0x00, 0x01, 0x54};
        const std::array<uint8_t, 4> wiredFw = {0x00, 0x10, 0x00, 0x00};
        auto wiredId = ByKeyboardClient::DecodeWiredIdentity(wiredPsd, wiredFw);
        REQUIRE(wiredId.family == KeyboardFamily::IlovbeeB87 && wiredId.finish == KeyboardFinish::BeeForest &&
                wiredId.firmwareVersion == "1.0");
        const std::array<uint8_t, 6> wrongPsd = {0x03, 0x00, 0x00, 0x00, 0x01, 0x0B};
        REQUIRE(ByKeyboardClient::DecodeWiredIdentity(wrongPsd, wiredFw).family == KeyboardFamily::Unknown);

        // Masked firmware effects (6, 9, 14, 18) must never be considered supported or written.
        REQUIRE(!ByKeyboardClient::IsEffectSupported(6) && !ByKeyboardClient::IsEffectSupported(9) &&
                !ByKeyboardClient::IsEffectSupported(14) && !ByKeyboardClient::IsEffectSupported(18));
        REQUIRE(ByKeyboardClient::IsEffectSupported(1) && ByKeyboardClient::IsEffectSupported(2) &&
                ByKeyboardClient::IsEffectSupported(3) && ByKeyboardClient::IsEffectSupported(7) &&
                ByKeyboardClient::IsEffectSupported(8) && ByKeyboardClient::IsEffectSupported(11) &&
                ByKeyboardClient::IsEffectSupported(12));
        REQUIRE(ByKeyboardClient::ParseModeToEffectId("Wave") == 11 &&
                ByKeyboardClient::ParseModeToEffectId("Ripple") == 7 &&
                ByKeyboardClient::ParseModeToEffectId("Twinkle") == 8 &&
                ByKeyboardClient::ParseModeToEffectId("Flash") == 8);
        REQUIRE(ByKeyboardClient::EffectIdToModeName(7) == "Ripple" &&
                ByKeyboardClient::EffectIdToModeName(8) == "Twinkle");

        // CancelToken generation check (zero-allocation cooperative cancellation)
        std::atomic<uint64_t> cancelGen{7};
        REQUIRE(!ByKeyboardClient::CancelToken{}.Cancelled());
        REQUIRE(!(ByKeyboardClient::CancelToken{&cancelGen, 7}).Cancelled());
        cancelGen.store(8);
        REQUIRE((ByKeyboardClient::CancelToken{&cancelGen, 7}).Cancelled());

        // Guard both active previews and already-released last frames, including across clients.
        REQUIRE(b87::WriteReadyAt(0, 0, false) == 0);
        REQUIRE(b87::WriteReadyAt(100, 0, false) >= 2110);
        REQUIRE(b87::WriteReadyAt(100, 0, true) == b87::WriteReadyAt(100, 0, false));
        REQUIRE(b87::WriteReadyAt(100, 2700, false) == 3360);
        REQUIRE(b87::WriteReadyAt(100, 2700, true) == 2940);

        context = "B87 preview hue, per-key framing and interrupted transitions";
        const auto red = b87::MakeScene(1, {239, 68, 68}, 4, 3);
        const auto blue = b87::MakeScene(1, {37, 99, 235}, 4, 3);
        const auto wave = b87::MakeScene(11, {}, 3, 3);
        const auto stars = b87::MakeScene(8, {168, 85, 247}, 4, 3);
        const auto r = b87::Render(red, 0), b = b87::Render(blue, 0);
        const auto w = b87::Render(wave, 0), s = b87::Render(stars, 120);
        REQUIRE(b87::IsSolid(r) && b87::IsSolid(b));
        REQUIRE(!b87::IsSolid(w) && !b87::IsSolid(s));
        REQUIRE(w != b87::Render(wave, 500) && s != b87::Render(stars, 500));
        REQUIRE(b87::Render(b87::MakeScene(7, red.color, 4, 3), 100) == b87::Frame{});
        REQUIRE(b87::Render(b87::MakeScene(12, red.color, 4, 3), 100) == b87::Frame{});
        REQUIRE(b87::Render(b87::MakeScene(11, {}, 0, 3), 0) == b87::Frame{});
        REQUIRE(b87::Blend(r, w, 0) == r && b87::Blend(r, w, 1) == w);
        const auto mid = b87::Blend(r, w, 0.55);
        REQUIRE(b87::Blend(mid, s, 0) == mid && b87::Blend(mid, s, 1) == s);
        auto previous = r;
        for (int step = 1; step <= 64; ++step) {
            const double progress = double(step) / 64;
            const auto mix = b87::Blend(r, b, progress);
            REQUIRE(b87::IsSolid(mix) && mix.front() != b87::Rgb{});
            REQUIRE(mix[0][0] <= previous[0][0] && mix[0][1] >= previous[0][1] && mix[0][2] >= previous[0][2]);
            previous = mix;
            const auto patterned = b87::Blend(w, s, progress);
            REQUIRE(patterned != b87::Frame{} && !b87::IsSolid(patterned));
            b87::Frame encoded{};
            const auto message = b87::EncodeGroups(patterned, &encoded);
            REQUIRE(message.size <= 190 && message.size > 0);
            std::array<bool, 126> seen{};
            b87::Frame unpacked{};
            size_t groups = 0;
            for (size_t pos = 0; pos < message.size;) {
                REQUIRE(pos + 4 <= message.size);
                const b87::Rgb value{message.bytes[pos], message.bytes[pos+1], message.bytes[pos+2]};
                const auto count = message.bytes[pos+3];
                pos += 4;
                REQUIRE(value != b87::Rgb{} && count && pos + count <= message.size);
                for (unsigned k = 0; k < count; ++k) {
                    const auto slot = message.bytes[pos++];
                    REQUIRE(slot < seen.size() && !seen[slot]);
                    seen[slot] = true;
                    unpacked[slot] = value;
                }
                ++groups;
            }
            REQUIRE(groups <= b87::kMaxGroups && unpacked == encoded);
            for (size_t k = 0; k < patterned.size(); ++k)
                REQUIRE((patterned[k] == b87::Rgb{}) == !seen[k]);
        }

        // SeedFromSnapshot hydrates fresh ephemeral panel instances without touching USB HID
        ByKeyboardClient seededClient;
        KeyboardSnapshot seedSnap;
        seedSnap.connected = true;
        seedSnap.hasLighting = true;
        seedSnap.effectId = 1;
        seedSnap.brightness = 4;
        seedSnap.activeColorHex = "#EF4444";
        seededClient.SeedFromSnapshot(seedSnap, "#EF4444", 100, "Static");
        KeyboardSnapshot readBackSeed;
        REQUIRE(seededClient.LastKnownSnapshot(readBackSeed) && readBackSeed.activeColorHex == "#EF4444");

        // Volatile RAM solid & per-key packet encoding (0x88 sub=2 / sub=1)
        auto ramSolid = ByKeyboardClient::BuildRamSolidPacket(0x38, 0xBD, 0xF8);
        REQUIRE(ramSolid[0] == 0x13 && ramSolid[1] == 0x88 && ramSolid[2] == 1 && ramSolid[3] == 0 &&
                ramSolid[4] == 0x23 && ramSolid[5] == 0x38 && ramSolid[6] == 0xBD && ramSolid[7] == 0xF8 &&
                ramSolid[19] == ByKeyboardClient::Checksum(std::span<const uint8_t>(ramSolid.data(), 19)));
        const std::array<uint8_t, 10> row10 = {7, 13, 19, 25, 31, 37, 43, 49, 55, 61};
        b87::Frame alert{}, encoded{};
        for (auto slot : row10) alert[slot] = {0xEF, 0x44, 0x44};
        const auto alertMsg = ByKeyboardClient::BuildRamMessage(alert, encoded);
        const auto& ap = alertMsg.packets[0];
        REQUIRE(encoded == alert && alertMsg.count == 1 && ap[1] == 0x88 && ap[4] == 0x1E);
        REQUIRE(ap[5] == 0xEF && ap[8] == 10 && ap[9] == 7 && ap[18] == 61);
        for (const auto& frame : {r, w, s, mid, alert, b87::Frame{}}) {
            const auto msg = ByKeyboardClient::BuildRamMessage(frame, encoded);
            const auto usb = ByKeyboardClient::BuildWiredRamFrame(frame);
            const bool solid = b87::IsSolid(frame);
            REQUIRE(usb[0] == 6 && usb[1] == 8 && usb[2] == (solid ? 2 : 0) && usb[4] == 1);
            REQUIRE((usb[6] + 256 * usb[7]) == (solid ? 3 : 378));
            REQUIRE(!std::memcmp(usb.data()+8, frame.data(), solid ? 3 : 378));
            REQUIRE(msg.count && msg.count <= msg.packets.size());
            REQUIRE(encoded == frame);
            for (size_t i = 0; i < msg.count; ++i) {
                const auto& pkt = msg.packets[i];
                REQUIRE(pkt[0] == 0x13 && pkt[1] == 0x88 && pkt[2] == msg.count && pkt[3] == i);
                REQUIRE((pkt[4] >> 4) == (solid ? 2 : 1) && (pkt[4] & 15) <= 14);
                REQUIRE(pkt[19] == ByKeyboardClient::Checksum(std::span(pkt).first(19)));
            }
        }

        std::array<uint8_t, ByKeyboardClient::kLedConfigLen> cfg{};
        cfg[3] = 3;    // debounce level 4
        cfg[9] = 0x05; // sentinel: PatchLedAndPalette must never overwrite cfg[9]
        cfg[10] = 12;
        cfg[14] = 0x01; // wireless
        cfg[15] = 0;
        cfg[24] = 10; // 5 min
        cfg[26] = 0;
        cfg[80] = 4;    // effect 12 brightness
        cfg[81] = 0x45; // speed 4, color slot 5
        cfg[126] = 0x5A;
        cfg[127] = 0xA5;
        REQUIRE(ByKeyboardClient::ValidateLedConfig(cfg, true));
        REQUIRE(!ByKeyboardClient::ValidateLedConfig(cfg, false)); // cross-transport rejected!

        std::array<uint8_t, ByKeyboardClient::kWiredPaletteLen> wiredPal{};
        std::copy(ByKeyboardClient::kIlovbeeB87Model.begin(), ByKeyboardClient::kIlovbeeB87Model.end(),
                  wiredPal.begin() + 483);
        wiredPal[509] = 0x10;
        REQUIRE(ByKeyboardClient::ValidatePalette(wiredPal, true));
        REQUIRE(ByKeyboardClient::ValidatePalette(std::span<const uint8_t>(wiredPal.data(), ByKeyboardClient::kPaletteLen),
                                                  false));
        REQUIRE(!ByKeyboardClient::ValidatePalette(std::span<const uint8_t>(wiredPal.data(), ByKeyboardClient::kPaletteLen),
                                                   true));

        wiredPal[12 * 21 + 5 * 3 + 0] = 0x00;
        wiredPal[12 * 21 + 5 * 3 + 1] = 0xFF;
        wiredPal[12 * 21 + 5 * 3 + 2] = 0xFF;
        KeyboardSnapshot decodedKb;
        REQUIRE(ByKeyboardClient::DecodeLedConfig(cfg, wiredPal, decodedKb));
        REQUIRE(decodedKb.effectId == 12 && decodedKb.brightness == 4 && decodedKb.speed == 4 &&
                decodedKb.colorSlot == 5 && decodedKb.activeColorHex == "#00FFFF" && decodedKb.sleepMinutes == 5 &&
                decodedKb.debounceLevel == 4 && !decodedKb.winKeyLocked && !decodedKb.knobLightingMode);

        bool palChanged = false;
        auto palSpan = std::span<uint8_t>(wiredPal.data(), ByKeyboardClient::kWiredPaletteLen);
        // Custom violet routes to slot 6 and seeds pinned slots 0..5 across shared effects while preserving metadata.
        REQUIRE(ByKeyboardClient::PatchLedAndPalette(cfg, palSpan, true, "Static", 0xA8, 0x55, 0xF7, 75, 3, palChanged));
        REQUIRE(palChanged && cfg[9] == 0x05 && cfg[10] == 1 && cfg[58] == 3 && cfg[59] == 0x26 && cfg[14] == 0x01);
        for (int eff : {1, 2, 7, 8, 11, 12, 13}) {
            const size_t off6 = static_cast<size_t>(eff) * 21u + 6u * 3u;
            const size_t off2 = static_cast<size_t>(eff) * 21u + 2u * 3u;
            REQUIRE(wiredPal[off6] == 0xA8 && wiredPal[off6 + 1] == 0x55 && wiredPal[off6 + 2] == 0xF7);
            REQUIRE(wiredPal[off2] == 0x38 && wiredPal[off2 + 1] == 0xBD && wiredPal[off2 + 2] == 0xF8);
        }
        REQUIRE(wiredPal[483] == 0x03 && wiredPal[488] == 0x54 && wiredPal[509] == 0x10);

        // Switching to a pinned swatch (Sky Blue #38BDF8 -> slot 2) or another single-color mode skips palette write!
        REQUIRE(ByKeyboardClient::PatchLedAndPalette(cfg, palSpan, true, "Ripple", 0x38, 0xBD, 0xF8, 100, 4, palChanged));
        REQUIRE(!palChanged && cfg[10] == 7 && cfg[56 + 14] == 4 && cfg[57 + 14] == 0x32);
        REQUIRE(ByKeyboardClient::PatchLedAndPalette(cfg, palSpan, true, "Twinkle", 0x22, 0xC5, 0x5E, 50, 3, palChanged));
        REQUIRE(!palChanged && cfg[10] == 8 && cfg[56 + 16] == 2 && cfg[57 + 16] == 0x24);
        REQUIRE(ByKeyboardClient::PatchLedAndPalette(cfg, palSpan, true, "Pulse", 0xA8, 0x55, 0xF7, 50, 3, palChanged));
        REQUIRE(!palChanged && cfg[10] == 2 && cfg[60] == 2 && cfg[61] == 0x26);

        // Turning off keeps valid effect slot with brightness 0 (and escapes masked effects)
        cfg[10] = 6;
        REQUIRE(ByKeyboardClient::PatchLedAndPalette(cfg, palSpan, false, "Off", 0xA8, 0x55, 0xF7, 100, 3, palChanged));
        REQUIRE(!palChanged && cfg[10] == 1 && cfg[58] == 0);

        // Wave maps to supported Neon Stream (11) with multicolor slot 7 and never writes effect 6
        REQUIRE(ByKeyboardClient::PatchLedAndPalette(cfg, palSpan, true, "Wave", 0x11, 0x22, 0x33, 100, 5, palChanged));
        REQUIRE(!palChanged && cfg[10] == 11 && cfg[56 + 22] == 4 && cfg[57 + 22] == 0x47);

        context = "B87 live IPC, native write policy and colour slots";
        for (int effect : {0, 1, 2, 3, 7, 8, 11, 12}) {
            const auto scene = b87::MakeScene(effect, {91, 173, 249}, 4, 3);
            b87::Scene decoded{};
            REQUIRE(b87::Unpack(b87::Pack(scene), scene.speed, decoded) && decoded == scene);
            REQUIRE(!b87::Unpack(b87::Pack(scene), 5, decoded));
            REQUIRE(b87::NeedsWrite(scene, true));
            REQUIRE(b87::NeedsWrite(scene, false) == (effect == 7 || effect == 12));
        }
        b87::Scene invalid{};
        REQUIRE(!b87::Unpack(0x06000000, 4, invalid) && !b87::Unpack(1ull << 32, 1, invalid));
        b87::Scene offNorm{};
        REQUIRE(b87::Unpack(0x00112233, 3, offNorm) && offNorm.effect == 0 && offNorm.color == b87::Rgb{} &&
                offNorm.speed == 0);
        const auto bluePeakWave = b87::Render({11, {0, 0, 200}, 3}, 99999);
        REQUIRE(bluePeakWave != b87::Frame{});
        REQUIRE(b87::SameOutput(red, b87::MakeScene(1, red.color, 4, 0)));
        REQUIRE(!b87::SameOutput(wave, b87::MakeScene(11, {}, 3, 1)));
        REQUIRE(b87::FrameInterval(red, false) >= 750 && b87::FrameInterval(red, false) < 1000);
        REQUIRE(b87::FrameInterval(wave, false) >= 80);
        auto alt = wiredPal;
        const size_t amber = 8 * 21 + 4 * 3;
        alt[amber] = 0xF5; alt[amber+1] = 0x9E; alt[amber+2] = 0x0B;
        const auto originalPal = alt;
        REQUIRE(ByKeyboardClient::PatchLedAndPalette(cfg, alt, true, "Twinkle", 0xF5, 0x9E, 0x0B, 100, 4, palChanged));
        REQUIRE(!palChanged && alt == originalPal && cfg[10] == 8 && (cfg[73] & 15) == 4);

        bool knownCol = true;
        KeyboardSnapshot noPalKb;
        REQUIRE(ByKeyboardClient::DecodeLedConfig(cfg, {}, noPalKb, &knownCol) && !knownCol &&
                noPalKb.activeColorHex.empty());
        REQUIRE(ByKeyboardClient::DecodeLedConfig(cfg, alt, noPalKb, &knownCol) && knownCol &&
                !noPalKb.activeColorHex.empty());

        // Waking a sleeping B87 via panel snapshot must hydrate daemon's cached snapshot
        ByKeyboardClient wakeClient;
        KeyboardSnapshot wakeSnap;
        wakeSnap.connected = true;
        wakeSnap.identity.family = KeyboardFamily::IlovbeeB87;
        wakeSnap.identity.finish = KeyboardFinish::BeeForest;
        wakeSnap.hasLighting = true;
        wakeSnap.effectId = 1;
        wakeSnap.brightness = 4;
        wakeSnap.speed = 3;
        wakeSnap.colorSlot = 4;
        wakeSnap.activeColorHex = "#22C55E";
        wakeClient.SyncPanelSnapshot(wakeSnap);
        KeyboardSnapshot afterWake;
        REQUIRE(wakeClient.LastKnownSnapshot(afterWake) && afterWake.connected &&
                afterWake.identity.family == KeyboardFamily::IlovbeeB87 && afterWake.activeColorHex == "#22C55E");
        // Partial sync on same effect+slot without palette preserves known color, while slot change clears it
        KeyboardSnapshot partialSameSlot = wakeSnap;
        partialSameSlot.activeColorHex.clear();
        wakeClient.SyncPanelSnapshot(partialSameSlot);
        REQUIRE(wakeClient.LastKnownSnapshot(afterWake) && afterWake.activeColorHex == "#22C55E");
        KeyboardSnapshot slotChangedNoPal = partialSameSlot;
        slotChangedNoPal.colorSlot = 6;
        wakeClient.SyncPanelSnapshot(slotChangedNoPal);
        REQUIRE(wakeClient.LastKnownSnapshot(afterWake) && afterWake.activeColorHex.empty());

        // Bus-targeted lighting requests and status summaries
        AppConfig lcfg;
        auto kbOnly = LightingRequest::FromConfig(lcfg, false, false, false, true);
        REQUIRE(!kbOnly.touchMb && !kbOnly.touchRam && kbOnly.touchKb);
        LightingApplyResult kbRes;
        kbRes.kbAttempted = true;
        kbRes.kbOk = true;
        REQUIRE(kbRes.AllSucceeded() && kbRes.BuildStatusSummary("键盘已应用") == "键盘已应用");
        LightingApplyResult ramFailKbOk;
        ramFailKbOk.ramAttempted = true;
        ramFailKbOk.ramOk = false;
        ramFailKbOk.ramError = "需要管理员权限控制内存灯";
        ramFailKbOk.kbAttempted = true;
        ramFailKbOk.kbOk = true;
        REQUIRE(!ramFailKbOk.AllSucceeded() &&
                ramFailKbOk.BuildStatusSummary("已应用").find("主板失败") == std::string::npos &&
                ramFailKbOk.BuildStatusSummary("已应用").find("内存灯") != std::string::npos);
        LightingApplyResult asleepRes;
        asleepRes.mbAttempted = true;
        asleepRes.mbOk = true;
        asleepRes.kbAttempted = true;
        asleepRes.kbOk = false;
        asleepRes.kbError = "键盘休眠";
        REQUIRE(!asleepRes.AllSucceeded() && asleepRes.BuildStatusSummary("冰蓝").find("键盘休眠") != std::string::npos);
    }

    context = "firmware inventory, mixed memory and truncated tables";
    std::vector<uint8_t> firmware;
    auto append = [&](unsigned type, std::vector<uint8_t> record, std::initializer_list<std::string_view> values) {
        record[0] = uint8_t(type);
        record[1] = uint8_t(record.size());
        firmware.insert(firmware.end(), record.begin(), record.end());
        for (auto value : values) {
            firmware.insert(firmware.end(), value.begin(), value.end());
            firmware.push_back(0);
        }
        firmware.push_back(0);
    };
    append(2, {0, 0, 0, 0, 1, 2}, {"Gigabyte Technology Co., Ltd.", "B650M AORUS ELITE AX ICE "});
    std::vector<uint8_t> cpu(17);
    cpu[16] = 1;
    append(4, cpu, {"AMD Ryzen 7 7700 8-Core Processor"});
    std::vector<uint8_t> dimm(32);
    dimm[0x12] = 0x22;
    dimm[0x17] = 1;
    append(17, dimm, {"Unknown"});
    dimm[13] = 0x40;
    append(17, dimm, {"Asgard"});
    append(17, dimm, {"Asgard"});
    auto platform = PlatformInfo::Parse(firmware);
    REQUIRE(platform.aorusIce && platform.cpuLabel == "Ryzen 7 7700");
    REQUIRE(platform.asgardDdr5 && platform.dimmCount == 2 && platform.moduleGiB == 16);
    dimm[12] = 0xff;
    dimm[13] = 0x7f;
    dimm[29] = 0x80; // extended 32 GiB
    append(17, dimm, {"Other"});
    platform = PlatformInfo::Parse(firmware);
    REQUIRE(!platform.asgardDdr5 && platform.dimmCount == 3 && !platform.moduleGiB);
    firmware.pop_back();
    REQUIRE(!PlatformInfo::Parse(firmware).aorusIce);
    firmware.clear();
    append(2, {0, 0, 0, 0, 1, 8}, {"Gigabyte", "B650M AORUS ELITE AX ICE"});
    REQUIRE(!PlatformInfo::Parse(firmware).aorusIce);
    append(17, dimm, {"Asgard"});
    REQUIRE(PlatformInfo::Parse(firmware).moduleGiB == 32);
    firmware[1] = 0;
    REQUIRE(!PlatformInfo::Parse(firmware).dimmCount);

    context = "light selection, off state and brightness independence";
    {
        AppConfig lights;
        lights.mbColorHex = "#A855F7";
        lights.ramColorHex = "#38BDF8";
        lights.mbBrightness = 10;
        const auto selected = theme::Lights::FromConfig(lights);
        REQUIRE(selected.Primary() == 0xFFA855F7 && selected.ram == selected.board);
        for (const char* mode : {"Cycle", "ColorCycle", "Wave", "Rainbow"}) {
            lights.mbMode = mode;
            const auto cycle = theme::Lights::FromConfig(lights);
            REQUIRE(cycle.Spectrum() && cycle.ramSpectrum && cycle.Primary() == selected.board);
        }
        lights.mbMode = "Static";
        lights.mbBrightness = 100;
        REQUIRE(theme::Lights::FromConfig(lights) == selected);
        lights.mbBrightness = 0;
        REQUIRE(theme::Lights::FromConfig(lights).Primary() == 0);
        lights.syncRamWithMotherboard = false;
        REQUIRE(theme::Lights::FromConfig(lights).Primary() == 0xFF38BDF8);
        lights.ramEnabled = false;
        REQUIRE(theme::Lights::FromConfig(lights).Primary() == 0);
        lights.ramEnabled = true;
        lights.mbBrightness = 10;
        auto separate = theme::Lights::FromConfig(lights);
        REQUIRE(separate.Primary() == selected.board && separate.ram == 0xFF38BDF8);
        lights.SetLightsEnabled(false);
        REQUIRE(theme::Lights::FromConfig(lights) == theme::Lights{});
        lights.SetLightsEnabled(true);
        REQUIRE(theme::Lights::FromConfig(lights) == separate);
        lights.mbMode = "Off";
        REQUIRE(theme::Lights::FromConfig(lights).Primary() == separate.ram);
        lights.ramMode = "off";
        REQUIRE(theme::Lights::FromConfig(lights).Primary() == 0);
        lights.mbMode = "Static";
        lights.mbColorHex = "#000000";
        REQUIRE(theme::Lights::FromConfig(lights).Primary() == 0xFF000000);
        REQUIRE(theme::FromHex("a1b2c3") == 0xFFA1B2C3);
    }

    // Independently check the actual 8-bit colors, including nearly white,
    // nearly black and strongly saturated lights. Text and indicators have
    // different contrast requirements and only the strip gets the raw hue.
    auto contrast = [](uint32_t a, uint32_t b) {
        auto brightness = [](uint32_t c) {
            auto channel = [c](int shift) {
                double x = double((c >> shift) & 255) / 255;
                return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
            };
            return 0.05 + 0.2126 * channel(16) + 0.7152 * channel(8) + 0.0722 * channel(0);
        };
        const auto x = brightness(a), y = brightness(b);
        return std::max(x, y) / std::min(x, y);
    };
    for (bool dark : {false, true}) {
        const auto reference = theme::MakePalette({}, dark);
        constexpr unsigned levels[] = {0, 1, 32, 64, 96, 128, 160, 192, 224, 254, 255};
        for (auto r : levels)
            for (auto g : levels)
                for (auto b : levels) {
                    const auto light = 0xFF000000u | (r << 16) | (g << 8) | b;
                    context = std::string(dark ? "dark " : "light ") + "RGB " + std::to_string(light & 0xFFFFFF);
                    const auto p = theme::MakePalette({light, light}, dark);
                    REQUIRE(p.lights.board == light && p.lights.ram == light);
                    REQUIRE(p.main.fill == p.memory.fill);
                    REQUIRE(p.amber == reference.amber && p.error == reference.error);
                    REQUIRE(contrast(p.accent, p.chassis) >= 4.5);
                    REQUIRE(contrast(p.accent, p.tint) >= 4.5);
                    REQUIRE(contrast(p.accent, p.heroStart) >= 4.5);
                    REQUIRE(contrast(p.accent, p.onAccent) >= 4.5);
                    REQUIRE(contrast(p.main.fill, p.chassis) >= 3.0);
                    REQUIRE(contrast(p.main.fill, p.onAccent) >= 3.0);
                    REQUIRE(contrast(p.main.fill, p.main.onFill) >= 4.5);
                }
    }

    context = "whole panel recolor after partial damage and sleep";
    {
        D2dPanelApp view(0, 0, true);
        view._useDwmAcrylic = true;
        view.PopulateSample();
        view._workAreaPx = {0, 0, 1920, 730};
        view.SyncLiveSlidersFromState();
        REQUIRE(view.LayoutAndPaint(false));
        const auto first = view.GetPalette();
        const auto redShell = view._snap.mouse.identity.Finish();
        REQUIRE(redShell == ShellFinish::Red);
        const auto artPixel = [&] {
            const float top = view._layout.ViewTop() + kHeroTop;
            const int y = int((top + 11) * view._dpi / 96);
            const int x = int((kPadX + 100) * view._dpi / 96);
            return static_cast<uint32_t*>(view._dibBits)[y * view._surfPxW + x];
        };
        const auto original = artPixel();
        REQUIRE(view.TryFastScroll(0, 34, false));
        REQUIRE(view.TryFastScroll(view._scrollOffset, 0, false));
        REQUIRE(!view._heroPixels.empty());
        const RECT tiny{0, 0, 2, 2};
        const auto shell = view._brushes.mouseBody;
        view._config.mbColorHex = "#22C55E";
        REQUIRE(!view.TryFastScroll(0, 34, false));
        REQUIRE(view.LayoutAndPaint(false, &tiny));
        REQUIRE(view._heroPixels.empty() && view._brushes.mouseBody == shell);
        REQUIRE(view._brushes.finish == redShell && view._brushes.hero && view._brushes.glow);
        REQUIRE(view.GetPalette().main.fill != first.main.fill && artPixel() != original);
        REQUIRE(view.GetPalette().lights.Primary() == 0xFF22C55E);
        const auto* frame = static_cast<const uint32_t*>(view._dibBits);
        std::vector<uint32_t> recolored(frame, frame + view._surfPxW * view._surfPxH);
        REQUIRE(view.LayoutAndPaint(false));
        REQUIRE(Difference(recolored.data(), frame, view._surfPxW, RECT{0, 0, view._surfPxW, view._surfPxH}) < 64);
        view.HibernateGraphics();
        view._isDark = !view._isDark;
        view._config.mbColorHex = "#A855F7";
        REQUIRE(view.LayoutAndPaint(false, &tiny));
        REQUIRE(view.GetPalette().dark == view._isDark && view.GetPalette().accent != first.accent);
        view._isDark = first.dark;
        REQUIRE(view.LayoutAndPaint(false, &tiny) && artPixel() == original);
        REQUIRE(view._brushes.finish == redShell);
        view._workAreaPx = {};
        view.SelectPage(Page::Lighting);
        REQUIRE(view.LayoutAndPaint(false));
        for (int i = 0; i < 8; ++i) {
            view.HandleClick(ControlId(CID_LIGHT_SWATCH_0 + i));
            REQUIRE(view.LayoutAndPaint(false));
            REQUIRE(view.GetPalette().lights.board == theme::FromHex(kSwatchHexes[i]));
        }
        view.HandleClick(CID_LIGHT_MASTER_TOGGLE);
        REQUIRE(view.LayoutAndPaint(false) && !view.GetPalette().lights.Primary());
        view.HandleClick(CID_LIGHT_MASTER_TOGGLE);
        REQUIRE(view.LayoutAndPaint(false) && view.GetPalette().lights.board == first.lights.board);
        view.HandleClick(CID_LIGHT_HEX_INPUT);
        view.HandleChar('a');
        view.ApplyTypedHex();
        REQUIRE(view.LayoutAndPaint(false) && view.GetPalette().lights.board == first.lights.board);
        REQUIRE(view._focusedInput == CID_LIGHT_HEX_INPUT && view._hexEditText == "A");
        auto saved = view._config;
        saved.mbColorHex = "#F59E0B";
        saved.theme = "auto";
        saved.fanProfile = "Silent";
        const auto generation = view._lightWriteGen.load();
        view.AcceptSavedLighting(saved, generation + 1);
        REQUIRE(view._config.mbColorHex == "#A855F7");
        view.AcceptSavedLighting(saved, generation);
        REQUIRE(view.LayoutAndPaint(false) && view.GetPalette().lights.board == 0xFFF59E0B);
        REQUIRE(view._config.fanProfile == "Standard" && view._hexEditText == "A");
        view.HandleKeyDown(VK_ESCAPE);
        view.HandleClick(CID_RAM_SYNC_BTN);
        REQUIRE(view.LayoutAndPaint(false) && view.Hit(CID_RAM_SWATCH_3));
        view.HandleClick(CID_RAM_SWATCH_3);
        REQUIRE(view.LayoutAndPaint(false) && view.GetPalette().lights.ram == 0xFF2563EB);
        REQUIRE(view.GetPalette().main.fill != view.GetPalette().memory.fill);
        REQUIRE(view.GetPalette().lights.Primary() == 0xFFF59E0B);
        view.SelectPage(Page::Cooling);
        REQUIRE(view.LayoutAndPaint(false) && view.GetPalette().lights.Primary() == 0xFFF59E0B);
        view.SelectPage(Page::Mouse);
        REQUIRE(view.LayoutAndPaint(false) && view.GetPalette().lights.Primary() == 0xFFF59E0B);
        REQUIRE(view._brushes.finish == redShell);
    }

    context = "keyboard panel queues previews independently of board persistence";
    {
        // Use only a private message-only window and an unserviced queue. No daemon,
        // HID session, settings file, or external notification is involved.
        D2dPanelApp ui(0, 0, true);
        ui.PopulateSample();
        ui._config.syncKbWithMotherboard = false;
        ui._config.kbEnabled = ui._config.lightsEnabled = true;
        ui._config.kbBrightness = 100;
        ui._page = Page::Keyboard;
        ui.SyncLiveSlidersFromState();
        REQUIRE(ui.InitGraphics() && ui.LayoutAndPaint(false));
        ui._mbQSignal.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        ui._hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        REQUIRE(ui._hwnd && ui._mbQSignal.Valid());
        ui._demo = false;
        REQUIRE(ui.CanKbLivePreview());
        ui.HandleClick(CID_KB_MODE_3);
        REQUIRE(ui._hasCoalescedKbPreview && !ui._hasCoalescedLight && !ui._kbCommitPending);
        REQUIRE(ui._coalescedKbPreview.scene.effect == 11);
        const auto waveGen = ui._kbLightGen.load();
        ui.HandleClick(CID_KB_MODE_2);
        REQUIRE(ui._coalescedKbPreview.scene.effect == 8 && ui._kbLightGen.load() != waveGen);
        ui.HandleClick(CID_KB_SWATCH_4);
        REQUIRE(ui._coalescedKbPreview.scene.effect == 8);
        REQUIRE((ui._coalescedKbPreview.scene.color == b87::Rgb{0x22, 0xC5, 0x5E}));
        ui.FlushPendingKbCommit();
        ui.HandOffKbCommitToDaemon();
        REQUIRE(!ui._kbCommitPending && !ui._hasCoalescedLight && ui._mbQ.empty());
        ui.HandleClick(CID_KB_MODE_1);
        REQUIRE(ui._kbCommitPending && ui._coalescedKbPreview.scene.effect == 7);
        ui.FlushPendingKbCommit();
        REQUIRE(ui._kbCommitPending && !ui._hasCoalescedLight);
        ui._kbCommitDue = 0;
        ui.FlushPendingKbCommit();
        REQUIRE(!ui._kbCommitPending && ui._hasCoalescedLight && ui._coalescedLightReq.touchKb);
        REQUIRE(!ui._hasCoalescedKbPreview && ui._coalescedLightReq.kbMode == "Ripple");
        ui.HandleClick(CID_KB_MODE_3);
        ui.HandleClick(CID_KB_SWATCH_6);
        REQUIRE(!ui._hasCoalescedLight && ui._coalescedKbPreview.scene.effect == 1);
        REQUIRE((ui._coalescedKbPreview.scene.color == b87::Rgb{0xEF, 0x44, 0x44}));
        ui._config.syncKbWithMotherboard = true;
        ui._config.mbMode = "Wave";
        ui._config.mbBrightness = 50;
        ui._hexEditText = "123456";
        ui.ApplyTypedHex();
        REQUIRE(ui._config.mbMode == "Static" && ui._coalescedKbPreview.scene.effect == 1);
        REQUIRE(!ui._kbCommitPending && ui._coalescedLightReq.touchMb && !ui._coalescedLightReq.touchKb);
        REQUIRE((ui._coalescedKbPreview.scene.color == b87::Rgb{9, 26, 43}));
        ui._kbCommitDue = 0;
        ui.FlushPendingKbCommit();
        REQUIRE(!ui._kbCommitPending && !ui._coalescedLightReq.touchKb);
        ui.PreviewKbBrightness(25);
        REQUIRE(ui._coalescedLightReq.touchMb && !ui._coalescedLightReq.touchKb);
        REQUIRE((ui._coalescedKbPreview.scene.color == b87::Rgb{5, 13, 22}));
        REQUIRE(ui.Hit(CID_KB_SAVE_FLASH) && ui.Hit(CID_KB_SAVE_FLASH)->enabled);
        ui.HandleClick(CID_KB_SAVE_FLASH);
        REQUIRE(ui._kbSaving && !ui._kbCommitPending && ui._mbQ.size() == 1);
        REQUIRE(!ui._hasCoalescedKbPreview && ui._hasCoalescedLight && !ui._coalescedLightReq.touchKb);
        // Independent keyboard preview must not orphan pending board/RAM coalesced generation
        ui.QueueKbRamPreview(b87::MakeScene(1, {0x38, 0xBD, 0xF8}, 4, 3));
        REQUIRE(ui._hasCoalescedKbPreview && ui._hasCoalescedLight &&
                ui._coalescedLightGen == ui._lightWriteGen.load());
        // Hydrated 2.4G keyboard tab switch must NOT trigger cold HID refresh; wired schedules off-thread presence check
        ui._mouseQSignal.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        ui._kbRefreshPending = false;
        ui._kbWiredCheckPending = false;
        ui._snap.keyboard.connected = true;
        ui._snap.keyboard.isWired = false;
        ui._snap.keyboard.isBluetooth = false;
        ui.SelectPage(Page::Lighting);
        REQUIRE(!ui._kbRefreshPending && !ui._kbWiredCheckPending);
        ui._snap.keyboard.isWired = true;
        ui.SelectPage(Page::Keyboard);
        REQUIRE(!ui._kbRefreshPending && ui._kbWiredCheckPending);
        ui._snap.keyboard.isWired = false;
        ui.HandleClick(CID_KB_SAVE_FLASH);
        REQUIRE(ui._mbQ.size() == 1);
        // External CLI reload cancels pending Ripple/Reactive delayed commit timer
        ui._snap.keyboard.isBluetooth = false;
        ui.HandleClick(CID_KB_MODE_1);
        REQUIRE(ui._kbCommitPending);
        auto cliSaved = ui._config;
        cliSaved.kbMode = "Static";
        cliSaved.kbColorHex = "#38BDF8";
        ui.AcceptSavedLighting(cliSaved, ui._lightWriteGen.load());
        REQUIRE(!ui._kbCommitPending && ui._kbCommitLabel.empty());

        ui._snap.keyboard.isBluetooth = true;
        REQUIRE(!ui.CanKbLivePreview());
        ui._demo = true;
        DestroyWindow(ui._hwnd);
        ui._hwnd = nullptr;
        ui._pendingConfig.reset();
    }

    context = "device-dependent artwork and reconnect";
    {
        D2dPanelApp panel(0, 0, true);
        panel.PopulateSample();
        panel._useDwmAcrylic = true;
        REQUIRE(panel.InitGraphics());
        auto sample = panel._snap.mouse;
        REQUIRE(sample.identity.Finish() == ShellFinish::Red);
        panel._snap.mouse = {};
        REQUIRE(panel.LayoutAndPaint(false) && panel._brushes.finish == ShellFinish::Unknown);
        REQUIRE(!panel.Hit(CID_DPI_SLIDER)->enabled);
        panel._snap.mouse = sample;
        REQUIRE(panel.LayoutAndPaint(false) && panel._brushes.finish == ShellFinish::Red);
        REQUIRE(panel.Hit(CID_DPI_SLIDER)->enabled);
        for (unsigned i = 0; i < std::size(variants); ++i) {
            panel._snap.mouse.identity.extension = static_cast<uint8_t>(i);
            REQUIRE(MouseVisualEquals(sample, panel._snap.mouse) == (i == 3));
            REQUIRE(panel.LayoutAndPaint(false) && panel._brushes.finish == variants[i]);
        }
        // An independent DIMM light must change the board illustration, not
        // only the swatch selector or footer. Turning it off must hide that hue.
        panel._page = Page::Lighting;
        panel._config.syncRamWithMotherboard = true;
        REQUIRE(panel.LayoutAndPaint(false));
        auto art = [&] {
            const int first = int((panel._layout.ViewTop() + kHeroTop) * panel._dpi / 96);
            const int last = int((panel._layout.ViewTop() + kHeroTop + kHeroH) * panel._dpi / 96);
            auto* bits = static_cast<const uint32_t*>(panel._dibBits);
            uint64_t hash = 14695981039346656037ULL;
            for (int y = first; y < last; ++y)
                for (int x = panel._surfPxW * 2 / 3; x < panel._surfPxW; ++x) {
                    hash ^= bits[y * panel._surfPxW + x];
                    hash *= 1099511628211ULL;
                }
            return hash;
        };
        const auto synced = art();
        panel._config.syncRamWithMotherboard = false;
        REQUIRE(panel.LayoutAndPaint(false) && art() != synced);
        const auto independent = art();
        panel._config.ramEnabled = false;
        REQUIRE(panel.LayoutAndPaint(false) && art() != independent);
        const auto disabled = art();
        panel._config.ramColorHex = "#FFFFFF";
        REQUIRE(panel.LayoutAndPaint(false) && art() == disabled);
        panel._config.mbMode = "Wave";
        REQUIRE(panel.LayoutAndPaint(false) && art() != disabled);
        panel._config.mbMode = "Static";
        panel._config.ramEnabled = true;
        panel._config.syncRamWithMotherboard = true;
        REQUIRE(panel.LayoutAndPaint(false) && art() == synced);
        panel._platform = {};
        panel._page = Page::Lighting;
        REQUIRE(panel.LayoutAndPaint(false));
        REQUIRE(panel.Hit(CID_LIGHT_MASTER_TOGGLE));
        panel._page = Page::Keyboard;
        panel._config.syncKbWithMotherboard = true;
        panel._config.mbMode = "Pulse";
        panel._config.mbColorHex = "#38BDF8";
        panel._config.mbBrightness = 75;
        panel._config.mbSpeed = 5;
        panel._config.kbMode = "Static";
        panel._config.kbColorHex = "#EF4444";
        panel._config.kbBrightness = 0;
        panel.SyncLiveSlidersFromState();
        REQUIRE(panel.LayoutAndPaint(false));
        // Detaching from sync via a single control inherits visible synced state instead of jumping to 0%.
        panel.HandleClick(CID_KB_SWATCH_4); // #22C55E
        REQUIRE(!panel._config.syncKbWithMotherboard && panel._config.kbMode == "Pulse" &&
                panel._config.kbColorHex == "#22C55E" && panel._config.kbBrightness == 75 && panel._config.kbEnabled);
        REQUIRE(panel.LayoutAndPaint(false));
        const auto kbGreen = art();
        panel._config.kbColorHex = "#A855F7";
        REQUIRE(panel.LayoutAndPaint(false) && art() != kbGreen);
        panel._config.kbEnabled = false;
        REQUIRE(panel.LayoutAndPaint(false) && art() != kbGreen);
        panel._snap.keyboard = {};
        REQUIRE(panel.LayoutAndPaint(false));
        panel._page = Page::Cooling;
        REQUIRE(panel.LayoutAndPaint(false));
    }

    for (int dpi : {96, 120, 144, 168, 192, 240}) {
        for (bool dark : {false, true}) {
            D2dPanelApp a(0, 0, true);
            a._useDwmAcrylic = true;
            a._dpi = float(dpi);
            a._isDark = dark;
            a.PopulateSample();
            a.SyncLiveSlidersFromState();
            REQUIRE(a.InitGraphics());
            const float sc = dpi / 96.0f;
            for (auto page : {Page::Mouse, Page::Keyboard, Page::Cooling, Page::Lighting}) {
                for (int state : {0, 1, 2, 3}) {
                    context = std::to_string(dpi) + " DPI " + (dark ? "dark" : "light") + " page " +
                              std::to_string(int(page)) + " state " + std::to_string(state);
                    a.PopulateSample(state == 3);
                    a._page = page;
                    a._dpiFineTuneOpen = state == 1;
                    a._showAllFans = state == 2;
                    a._fanDrawerOpen = (state == 1 || state == 2) && state != 3;
                    a._selectedFanIndex = state == 2 ? 1 : 0;
                    a._confirmFlashVisible = a._confirmLightVisible = state == 2;
                    a._config.syncRamWithMotherboard = state == 0;
                    a._config.syncKbWithMotherboard = state != 1;
                    if (state != 3) a._snap.fans.channels[1].isAuto = state != 2;
                    a._workAreaPx = {};
                    a._scrollOffset = 0;
                    a.SyncLiveSlidersFromState();
                    REQUIRE(a.LayoutAndPaint(false));
                    ++frames;
                    REQUIRE(a._layout.MaxScroll() == 0);
                    REQUIRE(a._heroPixels.capacity() == 0);
                    REQUIRE(a.Hit(CID_PAGE_MOUSE) && a.Hit(CID_PAGE_KEYBOARD) && a.Hit(CID_PAGE_COOLING) &&
                            a.Hit(CID_PAGE_LIGHTING));
                    REQUIRE(bool(a.Hit(CID_DPI_SLIDER)) == (page == Page::Mouse));
                    REQUIRE(bool(a.Hit(CID_KB_BRI_SLIDER)) == (page == Page::Keyboard));
                    REQUIRE(bool(a.Hit(CID_FAN_PROFILE_0)) == (page == Page::Cooling));
                    REQUIRE(bool(a.Hit(CID_LIGHT_BRI_SLIDER)) == (page == Page::Lighting));
                    std::array<bool, CID_COUNT> registered{};
                    for (const auto& h : a._hits) {
                        REQUIRE(h.id > CID_NONE && h.id < CID_COUNT && !registered[h.id]);
                        registered[h.id] = true;
                        REQUIRE(h.x >= 0 && h.x + h.w <= kChassisW && h.w >= 20 && h.h >= 20);
                        REQUIRE(!h.inScrollArea ||
                                (h.y >= a._layout.ViewTop() && h.y + h.h <= a._layout.FooterY()));
                        REQUIRE(a.HitTest(h.x + h.w / 2, h.y + h.h / 2) == h.id);
                    }
                    if (state == 3) {
                        if (page == Page::Mouse)
                            REQUIRE(!a.Hit(CID_FLASH_SLOT1)->enabled && !a.Hit(CID_DPI_SLIDER)->enabled);
                        if (page == Page::Keyboard)
                            REQUIRE(!a.Hit(CID_KB_BRI_SLIDER)->enabled && !a.Hit(CID_KB_SLEEP_0)->enabled);
                        if (page == Page::Cooling)
                            REQUIRE(!a.Hit(CID_FAN_PROFILE_1)->enabled && a.Hit(CID_ADMIN_ELEVATE));
                        if (page == Page::Lighting)
                            REQUIRE(!a.Hit(CID_LIGHT_SAVE_FLASH)->enabled && !a.Hit(CID_RAM_ENABLE_TOGGLE) &&
                                    !a.Hit(CID_LIGHT_KB_ENABLE_TOGGLE)->enabled);
                    }
                    // Repaint on displaced tile boundaries. This catches a text row
                    // incorrectly culled when it spans two tiles at just one DPI.
                    auto* px = static_cast<uint32_t*>(a._dibBits);
                    std::vector<uint32_t> original(px, px + a._surfPxW * a._surfPxH);
                    RECT body{LONG(10 * sc), LONG(a._layout.ViewTop() * sc) + 2, a._surfPxW - LONG(10 * sc),
                              LONG(a._layout.FooterY() * sc) - 2};
                    REQUIRE(a.LayoutAndPaint(false, &body));
                    int diff = Difference(original.data(), px, a._surfPxW, body);
                    maxSliceDiff = std::max(diff, maxSliceDiff);
                    context += " sliceDiff " + std::to_string(diff);
                    // Small coverage differences on antialiased edges are expected.
                    REQUIRE(diff < 64);

                    a._workAreaPx = {0, 0, LONG(1000 * sc), LONG(430 * sc)};
                    REQUIRE(a.LayoutAndPaint(false));
                    REQUIRE(a._layout.MaxScroll() > 100);
                    int baseY = int(std::lround(a._layout.ViewTop() * sc));
                    int endY = int(std::lround(a._layout.FooterY() * sc));
                    px = static_cast<uint32_t*>(a._dibBits);
                    original.assign(px, px + a._surfPxW * a._surfPxH);
                    REQUIRE(a.TryFastScroll(0, 34, false));
                    REQUIRE(std::abs(a._scrollOffset - 34) < 0.51f);
                    REQUIRE(std::memcmp(px, original.data(), sizeof(uint32_t) * a._surfPxW * baseY) == 0);
                    REQUIRE(std::memcmp(px + endY * a._surfPxW, original.data() + endY * a._surfPxW,
                                        sizeof(uint32_t) * a._surfPxW * (a._surfPxH - endY)) == 0);
                    const ControlId bottomId =
                        page == Page::Mouse      ? CID_FLASH_SLOT1
                        : page == Page::Keyboard ? CID_KB_DEBOUNCE_0
                        : page == Page::Cooling  ? (state == 3 ? CID_ADMIN_ELEVATE
                                                    : a._fanDrawerOpen && !a.FanManual() ? CID_FAN_CURVE_FULL_TEMP
                                                                                         : CID_FAN_TILE_4)
                                                 : CID_LIGHT_KB_ENABLE_TOGGLE;
                    const auto* bottom = a.Hit(bottomId);
                    REQUIRE(bottom);
                    if (bottom->y >= a._layout.FooterY())
                        REQUIRE(a.HitTest(bottom->x + 3, bottom->y + 5) != bottom->id);
                    RECT view{LONG(10 * sc), baseY, a._surfPxW - LONG(10 * sc), endY};
                    REQUIRE(!a._heroPixels.empty() && a._heroPixels.size() * sizeof(uint32_t) <= 512 * 1024);
                    REQUIRE(a.TryFastScroll(a._scrollOffset, 0, false));
                    REQUIRE(Difference(original.data(), px, a._surfPxW, view) < 64);
                    REQUIRE(a.TryFastScroll(a._scrollOffset, 34, false));
                    original.assign(px, px + a._surfPxW * a._surfPxH);
                    REQUIRE(a.LayoutAndPaint(false));
                    REQUIRE(a._heroPixels.empty());
                    int scrollDiff = Difference(original.data(), px, a._surfPxW, view);
                    maxScrollDiff = std::max(scrollDiff, maxScrollDiff);
                    context += " scrollDiff " + std::to_string(scrollDiff);
                    REQUIRE(scrollDiff < 64);
                    if (state != 3) {
                        auto last = page == Page::Mouse      ? CID_FLASH_SLOT1
                                    : page == Page::Keyboard ? CID_KB_DEBOUNCE_2
                                    : page == Page::Cooling  ? CID_FAN_TILE_4
                                                             : CID_LIGHT_KB_ENABLE_TOGGLE;
                        a.Reveal(last);
                        REQUIRE(a.LayoutAndPaint(false));
                        auto* hit = a.Hit(last);
                        REQUIRE(hit && a.HitTest(hit->x + hit->w / 2, hit->y + hit->h / 2) == last);
                    }
                }
            }
        }
    }
    context = "keyboard, input and command guards";
    D2dPanelApp a(0, 0, true);
    a._useDwmAcrylic = true;
    a.PopulateSample();
    a.SyncLiveSlidersFromState();
    auto click = [&](ControlId id) {
        const auto* hit = a.Hit(id);
        if (!hit || !hit->enabled) return false;
        a.HandleClick(id);
        return a.LayoutAndPaint(false);
    };
    REQUIRE(a.LayoutAndPaint(false));
    REQUIRE(click(CID_DPI_FINETUNE_TOGGLE));
    REQUIRE(click(CID_DPI_CUSTOM_INPUT));
    for (wchar_t c : std::wstring_view(L"3124")) a.HandleChar(c);
    REQUIRE(a._dpiEditText == "3124");
    a.HandleKeyDown(VK_RETURN);
    REQUIRE(a._pendingDpi == 3100 && a._focusedInput == CID_NONE);
    REQUIRE(click(CID_DPI_PRESET_2) && a._pendingDpi == 3000);
    REQUIRE(click(CID_RATE_0) && a._snap.mouse.currentReportRateHz == 125);
    REQUIRE(click(CID_FLASH_SLOT1) && a.Hit(CID_CONFIRM_NO));
    REQUIRE(click(CID_CONFIRM_NO) && !a.Hit(CID_CONFIRM_YES));
    REQUIRE(click(CID_PAGE_KEYBOARD));
    REQUIRE(click(CID_KB_SYNC_BTN) && !a._config.syncKbWithMotherboard);
    REQUIRE(click(CID_KB_MODE_1) && a._config.kbMode == "Ripple");
    REQUIRE(click(CID_KB_MODE_2) && a._config.kbMode == "Twinkle");
    REQUIRE(click(CID_KB_MODE_4) && a._config.kbMode == "Reactive");
    REQUIRE(click(CID_KB_SWATCH_2) && a._config.kbColorHex == "#38BDF8");
    REQUIRE(click(CID_KB_SLEEP_3) && a._snap.keyboard.sleepMinutes == 10);
    REQUIRE(click(CID_KB_KNOB_LIGHT) && a._snap.keyboard.knobLightingMode);
    REQUIRE(click(CID_KB_WINLOCK_TOGGLE) && a._snap.keyboard.winKeyLocked);
    REQUIRE(click(CID_KB_DEBOUNCE_0) && a._snap.keyboard.debounceLevel == 1);
    REQUIRE(click(CID_KB_DEBOUNCE_2) && a._snap.keyboard.debounceLevel == 8);
    REQUIRE(click(CID_PAGE_COOLING));
    REQUIRE(click(CID_FAN_TILE_0));
    REQUIRE(a.Hit(CID_FAN_DRAWER_MANUAL) && !a.Hit(CID_FAN_DRAWER_MANUAL)->enabled);
    REQUIRE(click(CID_FAN_ALL_TOGGLE));
    for (int i : {0, 4, 5}) {
        if (a._selectedFanIndex != i) REQUIRE(click(ControlId(CID_FAN_TILE_0 + i)));
        REQUIRE(!a.Hit(CID_FAN_DRAWER_MANUAL)->enabled);
        a._keyFocus = CID_FAN_CURVE_FULL_TEMP;
        a._liveCurveFullTemp = 80;
        a.HandleKeyDown(VK_RIGHT);
        REQUIRE(a._liveCurveFullTemp == 80);
    }
    a._snap.fans.hasTrustedBiosBaseline = false;
    REQUIRE(a.LayoutAndPaint(false) && !a.Hit(CID_FAN_PROFILE_0)->enabled);
    REQUIRE(click(CID_PAGE_LIGHTING));
    REQUIRE(click(CID_LIGHT_HEX_INPUT));
    for (wchar_t c : std::wstring_view(L"#fa6b07")) a.HandleChar(c);
    REQUIRE(a._hexEditText == "#FA6B07");
    a._caretVisible = true;
    REQUIRE(a.LayoutAndPaint(false));
    // Caret draw lazily measures _monoCache[2] metrics even before any pure-digit string is drawn
    REQUIRE(a._monoCache[2].ready && a._monoCache[2].advance > 1.0f);
    a._caretVisible = false;
    REQUIRE(a.LayoutAndPaint(false));
    // Tab out of #HEX input must advance directly to CID_LIGHT_HEX_APPLY
    a.HandleKeyDown(VK_TAB);
    REQUIRE(a._focusedInput == CID_NONE && a._keyFocus == CID_LIGHT_HEX_APPLY);
    REQUIRE(click(CID_LIGHT_HEX_INPUT));
    for (wchar_t c : std::wstring_view(L"#fa6b07")) a.HandleChar(c);
    a._caretVisible = false;
    REQUIRE(a.LayoutAndPaint(false));
    auto* pixels = static_cast<uint32_t*>(a._dibBits);
    std::vector<uint32_t> background(pixels, pixels + a._surfPxW * a._surfPxH);
    for (int i = 0; i < 6; ++i) {
        a._caretVisible = !a._caretVisible;
        REQUIRE(a.ToggleCaretDirectPixels(false));
        REQUIRE((std::memcmp(pixels, background.data(), background.size() * 4) != 0) == a._caretVisible);
    }
    a._caretVisible = true;
    a.HandleKeyDown(VK_RETURN);
    REQUIRE(a._config.mbColorHex == "#FA6B07");
    // Synced keyboard brightness arrow key steps from displayed board brightness, not stale _liveKbBri
    a._config.syncKbWithMotherboard = true;
    a._config.mbBrightness = 75;
    a._liveBri = 75;
    a._liveKbBri = 25;
    REQUIRE(click(CID_PAGE_KEYBOARD));
    a._keyFocus = CID_KB_BRI_SLIDER;
    a.HandleKeyDown(VK_RIGHT);
    REQUIRE(!a._config.syncKbWithMotherboard && a._liveKbBri == 100);
    REQUIRE(click(CID_PAGE_LIGHTING));
    REQUIRE(click(CID_LIGHT_SAVE_FLASH) && a._confirmLightVisible);
    REQUIRE(click(CID_LIGHT_CANCEL) && !a._confirmLightVisible);
    REQUIRE(click(CID_RAM_SYNC_BTN) && a.Hit(CID_RAM_BRI_SLIDER));
    REQUIRE(click(CID_RAM_SWATCH_3) && a._config.ramColorHex == "#2563EB");
    REQUIRE(click(CID_PAGE_MOUSE) && a._focusedInput == CID_NONE);
    a.MoveKeyboardFocus(1);
    REQUIRE(a.Hit(a._keyFocus) && a.Hit(a._keyFocus)->enabled);
    REQUIRE(a._mouseQ.empty() && a._mbQ.empty() && !a._hasCoalescedLight);
    REQUIRE(!a._pendingConfig && !a._shm.IsOpen());

    context = "zero brightness, cancellation, focus and startup switch";
    a.SelectPage(Page::Lighting);
    REQUIRE(a.LayoutAndPaint(false));
    a._config.mbBrightness = 65;
    a.SetMasterLighting(true);
    a._config.mbBrightness = 0;
    a.SetMasterLighting(false);
    REQUIRE(click(CID_LIGHT_MASTER_TOGGLE) && a._config.mbBrightness == 65 && a._config.lightsEnabled);
    REQUIRE(click(CID_LIGHT_SAVE_FLASH) && a._confirmLightVisible);
    REQUIRE(click(CID_LIGHT_SWATCH_2) && !a._confirmLightVisible && a._config.mbColorHex == "#38BDF8");
    REQUIRE(click(CID_AUTOSTART_TOGGLE) && a._autoStartChecked);
    REQUIRE(click(CID_LIGHT_HEX_INPUT));
    a.HandleChar(L'E');
    a.HandleKeyDown(VK_RETURN);
    REQUIRE(a._focusedInput == CID_LIGHT_HEX_INPUT && a._config.mbColorHex == "#38BDF8");
    a.HandleKeyDown(VK_ESCAPE);
    REQUIRE(a._focusedInput == CID_NONE);
    REQUIRE(click(CID_PAGE_MOUSE));
    a._draggingSlider = CID_DPI_SLIDER;
    a._dpiBeforeDrag = a._pendingDpi;
    a._pendingDpi = 500;
    a.HandleKeyDown(VK_ESCAPE);
    REQUIRE(a._pendingDpi == a._dpiBeforeDrag && a._draggingSlider == CID_NONE);

    context = "mouse FIFO and DPI coalescing";
    std::vector<int> completed;
    for (int i : {1, 2, 3, 4, 5, 6, 7}) {
        a.QueueMouseWrite([&, i](uint64_t) { completed.push_back(i); }, i != 3 && i != 6);
    }
    while (!a._mouseQ.empty()) {
        auto work = std::move(a._mouseQ.front());
        a._mouseQ.pop();
        work.run(work.gen);
    }
    const std::vector<int> expected{2, 3, 5, 6, 7};
    REQUIRE(completed == expected);

    context = "snapshot consistency";
    const auto mapping = std::wstring(L"Local\\CheCore_Test_") + std::to_wstring(GetCurrentProcessId());
    SnapshotShmClient reader, mouseWriter, boardWriter;
    REQUIRE(reader.OpenOrCreate(true, mapping.c_str()));
    REQUIRE(mouseWriter.OpenOrCreate(false, mapping.c_str()));
    REQUIRE(boardWriter.OpenOrCreate(false, mapping.c_str()));
    std::atomic<int> done = 0;
    std::thread first([&] {
        MouseSnapshot ms;
        ms.connected = true;
        ms.hasDpi = true;
        ms.hasReportRate = true;
        for (int i = 1; i <= 4000; ++i) {
            ms.currentDpi = i;
            ms.currentReportRateHz = i * 2;
            mouseWriter.WriteMouse(ms);
        }
        ++done;
    });
    std::thread second([&] {
        SystemSnapshot mb;
        mb.fans.connected = true;
        for (int i = 1; i <= 4000; ++i) {
            mb.fans.cpuTempC = i;
            mb.fans.systemTempC = -i;
            boardWriter.WriteMotherboard(mb, false);
        }
        ++done;
    });
    SharedSnapshotShm sample{};
    int copies = 0;
    bool consistent = true;
    while (done.load() != 2) {
        if (reader.ReadCopy(sample)) {
            ++copies;
            consistent &= !(sample.seq & 1) && sample.mouseReportRateHz == 2 * sample.mouseCurrentDpi &&
                          sample.cpuTempC == -sample.sysTempC;
        }
        SwitchToThread();
    }
    first.join();
    second.join();
    REQUIRE(consistent && copies > 0);
    REQUIRE(reader.ReadCopy(sample) && sample.mouseCurrentDpi == 4000 && sample.cpuTempC == 4000);
    mouseWriter.WriteMouseSetting(4800, 1000);
    reader.SetAutoStartState(true);
    REQUIRE(reader.ReadCopy(sample) && sample.mouseCurrentDpi == 4800 && sample.mouseReportRateHz == 1000 &&
            sample.autoStartState == 2 && sample.cpuTempC == 4000);

    context = "mouse identity round trip through shared memory";
    auto red = a._snap.mouse;
    red.identity = {MouseFamily::ProXSuperlight, 3};
    red.connected = true;
    mouseWriter.WriteMouse(red);
    REQUIRE(reader.ReadCopy(sample));
    MouseSnapshot decoded;
    SnapshotShmClient::DecodeMouse(sample, decoded);
    REQUIRE(decoded.identity.Finish() == ShellFinish::Red && decoded.currentDpi == red.currentDpi);
    REQUIRE(decoded.onboardSlot1Dpis[4] == red.onboardSlot1Dpis[4]);
    sample.mouseFamily = 0; // a v1 daemon with zeroed alignment padding
    SnapshotShmClient::DecodeMouse(sample, decoded);
    REQUIRE(decoded.identity.Finish() == ShellFinish::Unknown);
    mouseWriter.WriteMouse(MouseSnapshot{});
    REQUIRE(reader.ReadCopy(sample));
    SnapshotShmClient::DecodeMouse(sample, decoded);
    REQUIRE(!decoded.connected && decoded.identity.Finish() == ShellFinish::Unknown);

    context = "keyboard identity and state round trip through shared memory";
    auto kbSample = a._snap.keyboard;
    kbSample.connected = true;
    kbSample.identity.family = KeyboardFamily::IlovbeeB87;
    kbSample.identity.finish = KeyboardFinish::BeeForest;
    kbSample.sleepMinutes = 10;
    kbSample.winKeyLocked = true;
    kbSample.knobLightingMode = true;
    kbSample.debounceLevel = 1;
    mouseWriter.WriteKeyboard(kbSample);
    REQUIRE(reader.ReadCopy(sample));
    KeyboardSnapshot kbDecoded;
    SnapshotShmClient::DecodeKeyboard(sample, kbDecoded);
    REQUIRE(kbDecoded.connected && kbDecoded.identity.family == KeyboardFamily::IlovbeeB87 &&
            kbDecoded.identity.finish == KeyboardFinish::BeeForest && kbDecoded.sleepMinutes == 10 &&
            kbDecoded.winKeyLocked && kbDecoded.knobLightingMode && kbDecoded.debounceLevel == 1 &&
            kbDecoded.deviceName == "ilovbee B87");

    context = "hardware-independent helpers";
    AppConfig cfg;
    cfg.dpiPresets[0] = -1;
    cfg.dpiPresets[1] = 30001;
    for (auto& c : cfg.customChannels) {
        c.customManual = true;
        c.startPercent = 1;
        c.fullTempC = 110;
    }
    cfg.Normalize();
    REQUIRE(cfg.dpiPresets[0] == 100 && cfg.dpiPresets[1] == 25600);
    for (int i : {0, 4, 5}) {
        const auto& c = cfg.customChannels[i];
        REQUIRE(!c.customManual && c.startPercent >= 25 && c.fullTempC <= 80);
    }
    REQUIRE(AppConfig::NormalizeHex(" 123abf ", "") == "#123ABF");
    REQUIRE(AppConfig::NormalizeHex("#xxxxxx", "").empty());
    REQUIRE(HidppClient::Crc16Ccitt(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0x29B1);

    context = "RFC 8259 JSON parser, serializer and BootSessionId UTC matching";
    {
        JsonValue parsed;
        REQUIRE(!ParseJson("1.", parsed) && !ParseJson("1e+", parsed) && !ParseJson("01", parsed));
        REQUIRE(!ParseJson("\"raw\nctrl\"", parsed) && !ParseJson("\"\\uD800\"", parsed) &&
                !ParseJson("\"\\uDC00\"", parsed));
        REQUIRE(ParseJson("{\"emoji\":\"\\uD83D\\uDE80\",\"val\":0.123456789012345}", parsed));
        REQUIRE(parsed.Find("emoji") && parsed.Find("emoji")->AsString() == "\xF0\x9F\x9A\x80");
        const std::string dumped = DumpJson(parsed, false);
        JsonValue reparsed;
        REQUIRE(ParseJson(dumped, reparsed) &&
                std::fabs(reparsed.Find("val")->num - 0.123456789012345) < 1e-14);
        JsonValue nonFinite = JsonValue::MakeDouble(INFINITY);
        REQUIRE(DumpJson(nonFinite, false) == "null" && nonFinite.AsInt(42) == 42);
        REQUIRE(JsonValue::MakeDouble(1e30).AsInt() == INT_MAX &&
                JsonValue::MakeDouble(-1e30).AsInt() == INT_MIN);

        // Same UTC boot across +8h -> UTC timezone shift + 3.5s NTP slew, including midnight date rollover
        REQUIRE(SuperIoFanController::BootIdsMatch("20261224160000.000000+480", "20261224080003.500000+000"));
        REQUIRE(SuperIoFanController::BootIdsMatch("20261225003000.000000+480", "20261224163002.000000+000"));
        REQUIRE(!SuperIoFanController::BootIdsMatch("20261224160000.000000+480", "20261224160010.000000+480"));
    }
    MouseSnapshot mouse = a._snap.mouse;
    for (int size : {16, 20, 24, 32, 40, 48})
        for (bool light : {true, false}) {
            std::vector<uint32_t> pixels(size * size);
            for (int mode = 0; mode < 5; ++mode) {
                mouse.connected = mode > 0;
                mouse.hasBattery = mode > 1;
                mouse.batteryPercent = mode == 2 ? 8 : 88;
                mouse.chargingState = mode == 4 ? ChargingState::Recharging : ChargingState::Discharging;
                RasterizeBattery(pixels.data(), size, mouse, 20, light, {0xFFA855F7});
                int opaque = 0;
                for (auto pixel : pixels) {
                    unsigned alpha = pixel >> 24;
                    if (alpha == 255) ++opaque;
                    REQUIRE(((pixel >> 16) & 255) <= alpha && ((pixel >> 8) & 255) <= alpha &&
                            (pixel & 255) <= alpha);
                }
                context = "Tray " + std::to_string(size) + "px, mode " + std::to_string(mode) +
                          " opaque=" + std::to_string(opaque);
                REQUIRE(opaque >= size && !pixels.front() && !pixels.back());
            }
        }
    context = "unchanged battery, recolored tray, low and charging indicators";
    for (bool light : {true, false}) {
        constexpr int size = 24;
        std::array<uint32_t, size * size> green{}, red{}, other{};
        mouse.connected = mouse.hasBattery = true;
        mouse.chargingState = ChargingState::Discharging;
        mouse.batteryPercent = 88;
        constexpr uint32_t greenLight = 0xFF22C55E, redLight = 0xFFEF4444;
        REQUIRE(BatteryIconKey(mouse, 20, light, {redLight}) != BatteryIconKey(mouse, 20, light, {greenLight}));
        RasterizeBattery(green.data(), size, mouse, 20, light, {greenLight});
        RasterizeBattery(red.data(), size, mouse, 20, light, {redLight});
        REQUIRE(green != red);
        REQUIRE(green[10 * size + 6] == theme::MakeSignal(greenLight, !light).fill);
        REQUIRE(red[10 * size + 6] == theme::MakeSignal(redLight, !light).fill);
        REQUIRE(red[4 * size + 10] == green[4 * size + 10]);
        theme::Lights wave{redLight, redLight, true, true};
        REQUIRE(BatteryIconKey(mouse, 20, light, {redLight}) != BatteryIconKey(mouse, 20, light, wave));
        RasterizeBattery(other.data(), size, mouse, 20, light, wave);
        REQUIRE(other != red && other[10 * size + 6] != other[10 * size + 14]);
        for (auto lamp : {0xFFFFFFFFu, 0xFF000000u, redLight, greenLight}) {
            mouse.chargingState = ChargingState::Recharging;
            RasterizeBattery(other.data(), size, mouse, 20, light, {lamp});
            REQUIRE(contrast(other[10 * size + 6], other[11 * size + 11]) >= 4.5);
        }
        mouse.chargingState = ChargingState::Recharging;
        mouse.batteryPercent = 0;
        RasterizeBattery(other.data(), size, mouse, 20, light, {greenLight});
        // At 0% charging there is no fill bar; the bolt must stay in frame color rather than dark sign
        REQUIRE(other[11 * size + 11] == (light ? 0xFF172633u : 0xFFEBF4FAu));
        mouse.chargingState = ChargingState::Discharging;
        for (int percent : {0, 8, 20}) {
            mouse.batteryPercent = percent;
            RasterizeBattery(other.data(), size, mouse, 20, light, {redLight});
            RasterizeBattery(green.data(), size, mouse, 20, light, {greenLight});
            REQUIRE(other == green && other[4 * size + 10] != red[4 * size + 10]);
        }
    }
    context = "hidden Win32 window";
    WNDCLASSW cls{};
    cls.lpfnWndProc = WndProcThunk;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"CheCore_Offline_Test_Window";
    REQUIRE(RegisterClassW(&cls));
    HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, cls.lpszClassName, L"CheCore test", WS_POPUP, 0,
                              0, 1, 1, nullptr, nullptr, cls.hInstance, &a);
    REQUIRE(hw && !IsWindowVisible(hw));
    a._workAreaPx = {0, 0, 1920, 1080};
    a._useDwmAcrylic = a.ApplyDwmBackdrop();
    if (!a._useDwmAcrylic) SetWindowLongPtrW(hw, GWL_EXSTYLE, WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    REQUIRE(a.LayoutAndPaint(true));
    for (int i = 0; i < 8; ++i) {
        auto* nav = a.Hit(ControlId(CID_PAGE_MOUSE + (i + 1) % 4));
        REQUIRE(nav);
        auto pos = MAKELPARAM(int((nav->x + nav->w / 2) * a._dpi / 96), int((nav->y + nav->h / 2) * a._dpi / 96));
        SendMessageW(hw, WM_LBUTTONDOWN, MK_LBUTTON, pos);
        SendMessageW(hw, WM_LBUTTONUP, 0, pos);
        SendMessageW(hw, WM_APP_PAINT_PANEL, 0, 0);
        REQUIRE(a._page == Page((i + 1) % 4) && !IsWindowVisible(hw));
        // A page change animates the underline. Idle trimming must wait for
        // the spring to settle even when another part of the panel repaints.
        if (a._selectionAnimating) {
            a.RepaintFooter();
            SendMessageW(hw, WM_TIMER, kTimerIdleTrim, 0);
            REQUIRE(a._rt && a._selectionAnimating);
            for (int frame = 0; frame < 60 && a._selectionAnimating; ++frame) {
                a._lastFrameTick = GetTickCount64() - 32;
                SendMessageW(hw, WM_TIMER, kTimerAnim, 0);
            }
            REQUIRE(!a._selectionAnimating);
        }
        SendMessageW(hw, WM_TIMER, kTimerIdleTrim, 0);
        REQUIRE(!a._rt && a._frameValid && a._d2dFactory);
        if (i == 3) {
            SendMessageW(hw, WM_TIMER, kTimerDeepHibernate, 0);
            REQUIRE(!a._d2dFactory && !a._dwriteFactory && !a._tileBmp && a._dibBmp && a._frameValid);
            // Unrelated WM_SETTINGCHANGE broadcast must NOT wake Direct2D from deep hibernate
            a._openedTick = GetTickCount64() - 1000;
            a._config.theme = "dark";
            SendMessageW(hw, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"));
            REQUIRE(!a._d2dFactory && !a._dwriteFactory && a._frameValid);
        }
        REQUIRE(a.LayoutAndPaint(true));
    }
    SendMessageW(hw, WM_APP_CLOSE_PANEL, 0, 0);
    REQUIRE(!a._hwnd && !IsWindow(hw));
    REQUIRE(UnregisterClassW(cls.lpszClassName, cls.hInstance));

    report = "PASS " + std::to_string(frames) + " layout cases, " + std::to_string(assertions) +
             " checks, max slice/scroll deviation " + std::to_string(maxSliceDiff) + "/" +
             std::to_string(maxScrollDiff) + " pixels\r\n";
    return true;
#undef REQUIRE
}

} // namespace checore

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    std::string report;
    bool ok = checore::D2dPanelApp::SelfTest(report);
    checore::Print(report);
    return ok ? 0 : 1;
}
