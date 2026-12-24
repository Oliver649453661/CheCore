#include "panel/painter.hpp"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace checore {
using namespace panel;

D2dPanelApp::D2dPanelApp(int anchorX, int anchorY, bool demo) : _anchorX(anchorX), _anchorY(anchorY), _demo(demo) {
    _hitIndex.fill(-1);
    if (!demo) {
        _config = AppConfig::Load();
        _platform = PlatformInfo::Detect();
    }
    _isDark = demo || _config.ResolveIsDarkTheme();
    _selectedPresetSlot = _config.defaultDpiIndex;
    _pendingDpi = _config.dpiPresets[_selectedPresetSlot];
    _hexEditText = _config.mbColorHex;
    _dpiEditText = std::to_string(_pendingDpi);
    _liveBri = _config.mbBrightness;
    if (_liveBri > 0) _lastLitBrightness = _liveBri;
    _liveRamBri = _config.ramBrightness;
    _liveSpd = _config.mbSpeed;
    _liveKbBri = _config.kbBrightness;
    _liveKbSpd = _config.kbSpeed;
}

D2dPanelApp::~D2dPanelApp() {
    StopAndDrainWorkers();
    ShutdownGraphics();
    _shm.Close();
}

// Analytical damped harmonic spring ported from bilalgursen/liquid-glass controls/glass/physics.ts
bool D2dPanelApp::Spring::Step(float target, float omega, float zeta, float dt) {
    if (!initialized) {
        Snap(target);
        return false;
    }
    if (dt <= 0.0f) {
        return !(std::fabs(x - target) < 5e-4f * std::max(1.0f, std::fabs(target)) && std::fabs(v) < 0.005f);
    }
    const float d = x - target;
    if (zeta > 0.9995f) {
        const float b = v + omega * d;
        const float e = std::exp(-omega * dt);
        x = target + (d + b * dt) * e;
        v = (v - omega * b * dt) * e;
    } else {
        const float wd = omega * std::sqrt(1.0f - zeta * zeta);
        const float b = (v + zeta * omega * d) / wd;
        const float e = std::exp(-zeta * omega * dt);
        const float cs = std::cos(wd * dt);
        const float sn = std::sin(wd * dt);
        const float dx = (d * cs + b * sn) * e;
        x = target + dx;
        v = e * wd * (b * cs - d * sn) - zeta * omega * dx;
    }
    const bool settled = std::fabs(x - target) < 5e-4f * std::max(1.0f, std::fabs(target)) && std::fabs(v) < 0.005f;
    if (settled) {
        x = target;
        v = 0.0f;
    }
    return !settled;
}

float D2dPanelApp::SegmentSelection::Position(int selectedSlot, float dt, bool animate, bool& activeOut,
                                              float& stretchOut, float& landGlowOut, uint32_t frameSeq) {
    if (selectedSlot < 0) {
        targetSlot = -1;
        pos.initialized = false;
        landGlow = 0.0f;
        stretchOut = 0.0f;
        landGlowOut = 0.0f;
        return -1.0f;
    }
    const float target = static_cast<float>(selectedSlot);
    if (!animate || !pos.initialized || targetSlot < 0) {
        targetSlot = selectedSlot;
        pos.Snap(target);
        landGlow = 0.0f;
        stretchOut = 0.0f;
        landGlowOut = 0.0f;
        lastStepSeq = frameSeq;
        return target;
    }
    if (frameSeq == lastStepSeq) {
        dt = 0.0f;
    } else {
        lastStepSeq = frameSeq;
        if (selectedSlot != targetSlot) {
            targetSlot = selectedSlot;
            landGlow = 1.0f;
        }
    }
    const bool moving = pos.Step(target, 32.0f, 0.86f, dt);
    if (dt > 0.0f) {
        if (landGlow > 0.004f) {
            landGlow *= std::exp(-11.0f * dt);
        } else {
            landGlow = 0.0f;
        }
    }
    if (moving || landGlow > 0.0f) activeOut = true;
    stretchOut = ClampF(std::fabs(pos.v) * 0.035f, 0.0f, 0.14f);
    landGlowOut = landGlow;
    return pos.x;
}

void D2dPanelApp::ToggleAnim::Step(bool on, bool pressed, float dt, bool animate, bool& activeOut,
                                   uint32_t frameSeq) {
    const float targetPos = on ? 1.0f : 0.0f;
    if (!animate || !pos.initialized) {
        pos.Snap(targetPos);
        lens.Snap(pressed ? 1.0f : 0.0f);
        lastStepSeq = frameSeq;
        return;
    }
    if (frameSeq == lastStepSeq)
        dt = 0.0f;
    else
        lastStepSeq = frameSeq;
    const bool travelling = std::fabs(pos.x - targetPos) > 0.08f;
    const bool a = pos.Step(targetPos, 24.0f, 0.8f, dt);
    const bool b = lens.Step((pressed || travelling) ? 1.0f : 0.0f, 25.0f, 0.76f, dt);
    if (a || b) activeOut = true;
}

float D2dPanelApp::FanDrawerY() const {
    int count = 0;
    for (const auto& c : _snap.fans.channels)
        if (c.index >= 0 && c.index < 6 && (_showAllFans || c.isPresent)) ++count;
    return kFanListY + std::max(1, (count + 1) / 2) * kFanStep + 3;
}

bool D2dPanelApp::FanManual() const {
    return !SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex) && _selectedFanIndex >= 0 &&
           _selectedFanIndex < int(_snap.fans.channels.size()) && !_snap.fans.channels[_selectedFanIndex].isAuto;
}

float D2dPanelApp::PageHeight() const {
    switch (_page) {
    case Page::Mouse:
        return kViewportH + (_dpiFineTuneOpen ? kFineH : 0) + (_confirmFlashVisible ? kConfirmH : 0);
    case Page::Keyboard:
        return 496.0f;
    case Page::Cooling:
        if (!_snap.isAdmin || !_snap.fans.connected) return kViewportH;
        return std::max(kViewportH, FanDrawerY() + (_fanDrawerOpen ? (FanManual() ? 116 : 186) : 5));
    case Page::Lighting:
        return 496.0f + (_confirmLightVisible ? kConfirmH : 0) +
               (_snap.isAdmin && _snap.ramRgb.available && _config.ramEnabled && !_config.syncRamWithMotherboard
                    ? kRamEditH
                    : 0) +
               (_snap.keyboard.connected && !_snap.keyboard.isBluetooth && _config.kbEnabled &&
                        !_config.syncKbWithMotherboard
                    ? kKbEditH
                    : 0);
    }
    return kViewportH;
}

Layout D2dPanelApp::Measure() const {
    const bool live = _useDwmAcrylic && !_offscreenMode;
    Layout m{live             ? 0
             : _offscreenMode ? 24.0f
                              : kShadowPadL,
             live             ? 0
             : _offscreenMode ? 22.0f
                              : kShadowPadT,
             live             ? 0
             : _offscreenMode ? 26.0f
                              : kShadowPadB,
             live             ? 0
             : _offscreenMode ? 24.0f
                              : kShadowPadR,
             PageHeight(),
             0,
             live ? 8.0f : 17.0f};
    float available = m.bodyHeight;
    if (!_offscreenMode && _workAreaPx.bottom > _workAreaPx.top) {
        float height = (_workAreaPx.bottom - _workAreaPx.top) * 96.0f / _dpi;
        available = std::max(64.0f, height - kHeaderH - kFooterH - m.top - m.bottom - 20);
    }
    m.viewHeight = std::min(available, m.bodyHeight);
    return m;
}

const D2dPanelApp::HitRect* D2dPanelApp::Hit(ControlId id) const {
    if (id <= CID_NONE || id >= CID_COUNT) return nullptr;
    int i = _hitIndex[id];
    return i < 0 || i >= int(_hits.size()) ? nullptr : &_hits[i];
}

bool D2dPanelApp::GetControlPixelRect(ControlId id, float padDip, RECT& out) const {
    const auto* r = Hit(id);
    if (!r) return false;
    const float sc = _dpi / 96;
    float top = r->y - padDip, bottom = r->y + r->h + padDip;
    if (r->inScrollArea) {
        top = std::max(top, _layout.ViewTop());
        bottom = std::min(bottom, _layout.FooterY());
    }
    RECT bounds{LONG(std::floor((r->x - padDip) * sc)), LONG(std::floor(top * sc)),
                LONG(std::ceil((r->x + r->w + padDip) * sc)), LONG(std::ceil(bottom * sc))};
    const RECT surf{0, 0, _surfPxW, _surfPxH};
    return IntersectRect(&out, &bounds, &surf) != FALSE;
}

bool D2dPanelApp::LayoutAndPaint(bool pushToWindow, const RECT* dirtyPixels, bool isAnimTick) {
    const bool live = _useDwmAcrylic && !_offscreenMode;
    const float sc = _dpi / 96;
    // A color change invalidates the entire panel even if the first request
    // after a save was only for the footer or a single animated control.
    const auto lights = theme::Lights::FromConfig(_config);
    if (!_palette.chassis || _palette.dark != _isDark || _palette.lights != lights) {
        if (_palette.dark != _isDark || _palette.lights.Primary() != lights.Primary()) _brushes.ReleaseTheme();
        _palette = theme::MakePalette(lights, _isDark);
        dirtyPixels = nullptr;
    }
    const Layout next = Measure();
    if (_layout.bodyHeight != next.bodyHeight || _layout.viewHeight != next.viewHeight) dirtyPixels = nullptr;
    _layout = next;
    _scrollOffset = ClampF(_scrollOffset, 0, _layout.MaxScroll());
    const int w = int(std::ceil(_layout.Width() * sc)), h = int(std::ceil(_layout.Height() * sc));
    RestoreCaretPixels();
    if (!_frameValid || w != _surfPxW || h != _surfPxH) dirtyPixels = nullptr;
    if (!dirtyPixels) _paintQueued = false;
    // A full-height page cannot scroll. Return any short-window storage
    // when the drawer closes or the panel moves to a larger display.
    if (_layout.MaxScroll() == 0 && _heroPixels.capacity())
        std::vector<uint32_t>().swap(_heroPixels);
    else if (!dirtyPixels || (pushToWindow && dirtyPixels->top < (_layout.ViewTop() + kHeroTop + kHeroH) * sc))
        _heroPixels.clear();
    if (!EnsureSurface(w, h)) return false;
    const RECT surface{0, 0, w, h};
    RECT req = surface;
    if (dirtyPixels && !IntersectRect(&req, dirtyPixels, &surface)) return true;
    if (!dirtyPixels) {
        _hits.clear();
        _hits.reserve(40);
        _hitIndex.fill(-1);
    }

    const bool wasAnimating = _selectionAnimating;
    const bool replaceMotion = !dirtyPixels || isAnimTick;
    const bool animate = pushToWindow && _hwnd && _animateSelection && !_closing;
    const ULONGLONG now = GetTickCount64();
    float elapsed = wasAnimating && now > _lastFrameTick
                        ? ClampF((now - _lastFrameTick) / 1000.0f, 1.0f / 240, 0.05f)
                        : 1.0f / 60;
    if (replaceMotion || !wasAnimating) _lastFrameTick = now;
    ++_paintSeq;
    EnsureBrushCache();
    Painter painter(*this, elapsed, animate);
    if (_sliderAnimId != CID_NONE) {
        const float target = _draggingSlider == _sliderAnimId ? 1.0f : 0;
        if (!animate) _sliderLensSpring.Snap(target);
        RECT area{};
        if (animate && _sliderLensSpring.Step(target, 28, 0.76f, elapsed)) {
            if (GetControlPixelRect(_sliderAnimId, 3, area)) painter.motion = area;
        } else if (target == 0)
            _sliderAnimId = CID_NONE;
    }

    // The target stays bound across frames. A narrow, local repaint costs one
    // EndDraw, while tall frames reuse the same small staging bitmap in slices.
    const float dip = 1 / sc;
    const int width = req.right - req.left;
    const bool interior = dirtyPixels && live && req.left >= 2 * sc && req.right <= w - 2 * sc &&
                          req.top >= _layout.radius * sc && req.bottom <= h - _layout.radius * sc;
    for (int top = req.top; top < req.bottom; top += _tilePxH) {
        const int lines = std::min<int>(_tilePxH, req.bottom - top);
        painter.clip = {req.left * dip, top * dip, req.right * dip, (top + lines) * dip};
        painter.record = !dirtyPixels && top == 0;
        _rt->BeginDraw();
        _rt->SetTransform(D2D1::Matrix3x2F::Identity());
        // Keep the x origin fixed. Re-translating a clipped text run at a
        // fractional scale can shift an individual DirectWrite glyph by one pixel.
        _rt->PushAxisAlignedClip({painter.clip.left, 0, painter.clip.right, lines * dip},
                                 D2D1_ANTIALIAS_MODE_ALIASED);
        _rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -painter.clip.top));
        painter.Paint(interior, live);
        _rt->PopAxisAlignedClip();
        if (FAILED(_rt->EndDraw())) {
            ReleaseRenderTargetOnly();
            _frameValid = false;
            return false;
        }
        const auto* src = static_cast<const uint32_t*>(_tileBits) + req.left;
        auto* dst = static_cast<uint32_t*>(_dibBits) + top * w + req.left;
        if (width == w)
            std::memcpy(dst, src, size_t(w) * lines * 4);
        else
            for (int row = 0; row < lines; ++row)
                std::memcpy(dst + row * w, src + row * _tilePxW, size_t(width) * 4);
    }

    _frameValid = true;
    if (_focusedInput != CID_NONE && _caretVisible && !_replaceInput) ToggleCaretDirectPixels(false);
    if (!dirtyPixels) {
        if (!Hit(_keyFocus)) _keyFocus = CID_NONE;
        if (!Hit(_hoverId)) _hoverId = CID_NONE;
        if (_reveal != CID_NONE) {
            ControlId target = _reveal;
            _reveal = CID_NONE;
            float before = _scrollOffset;
            Reveal(target);
            if (before != _scrollOffset) return LayoutAndPaint(pushToWindow);
        }
    }
    // Partial updates outside an animated control must not cancel its timer.
    if (!replaceMotion && wasAnimating) UnionRect(&painter.motion, &painter.motion, &_selectionArea);
    _selectionAnimating = IntersectRect(&_selectionArea, &painter.motion, &surface) != FALSE;
    if (pushToWindow && !_offscreenMode && _hwnd) {
        PresentWindow(dirtyPixels ? &req : nullptr);
        if (_selectionAnimating != wasAnimating) {
            if (_selectionAnimating)
                SetTimer(_hwnd, kTimerAnim, 16, nullptr);
            else
                KillTimer(_hwnd, kTimerAnim);
        }
        if (!_selectionAnimating && _draggingSlider == CID_NONE) {
            SetTimer(_hwnd, kTimerIdleTrim, 1500, nullptr);
            SetTimer(_hwnd, kTimerDeepHibernate, 30000, nullptr);
        } else {
            KillTimer(_hwnd, kTimerIdleTrim);
            KillTimer(_hwnd, kTimerDeepHibernate);
        }
    }
    return true;
}

void D2dPanelApp::PresentWindow(const RECT* dirtyPixels) {
    if (!_hwnd || !_dibDc) return;
    RECT area = dirtyPixels ? *dirtyPixels : RECT{0, 0, _surfPxW, _surfPxH};
    const int w = area.right - area.left;
    const int h = area.bottom - area.top;
    if (w <= 0 || h <= 0) return;

    if (_useDwmAcrylic) {
        int marginPx = (int)std::lround(10.0f * _dpi / 96.0f);
        int left = _workAreaPx.right - _surfPxW - marginPx;
        int top = _workAreaPx.bottom - _surfPxH - marginPx;
        if (left < _workAreaPx.left) left = _workAreaPx.left;
        if (top < _workAreaPx.top) top = _workAreaPx.top;

        if (left != _lastWinLeft || top != _lastWinTop || _surfPxW != _lastWinW || _surfPxH != _lastWinH) {
            SetWindowPos(_hwnd, HWND_TOPMOST, left, top, _surfPxW, _surfPxH,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
            _lastWinLeft = left;
            _lastWinTop = top;
            _lastWinW = _surfPxW;
            _lastWinH = _surfPxH;
        }

        HDC wdc = GetDC(_hwnd);
        if (wdc) {
            BitBlt(wdc, area.left, area.top, w, h, _dibDc, area.left, area.top, SRCCOPY);
            GdiFlush();
            ReleaseDC(_hwnd, wdc);
        }
        return;
    }

    // Legacy fallback: layered per-pixel alpha window
    int left = _workAreaPx.right - _surfPxW + (int)std::lround(6.0f * _dpi / 96.0f);
    int top = _workAreaPx.bottom - _surfPxH + (int)std::lround(8.0f * _dpi / 96.0f);
    if (left < _workAreaPx.left) left = _workAreaPx.left;
    if (top < _workAreaPx.top) top = _workAreaPx.top;

    POINT dstPt = {left, top};
    SIZE sz = {_surfPxW, _surfPxH};
    POINT srcPt = {0, 0};
    BLENDFUNCTION bf = {};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;

    if (dirtyPixels) {
        const UPDATELAYEREDWINDOWINFO update = {sizeof(update), nullptr, &dstPt, &sz,       _dibDc,
                                                &srcPt,         0,       &bf,    ULW_ALPHA, &area};
        if (UpdateLayeredWindowIndirect(_hwnd, &update)) return;
    }
    UpdateLayeredWindow(_hwnd, nullptr, &dstPt, &sz, _dibDc, &srcPt, 0, &bf, ULW_ALPHA);
}

void D2dPanelApp::RequestPaint() {
    if (!_hwnd || _closing || _paintQueued) return;
    _paintQueued = PostMessageW(_hwnd, WM_APP_PAINT_PANEL, 0, 0) != FALSE;
    if (!_paintQueued) LayoutAndPaint(true);
}

void D2dPanelApp::PaintControls(ControlId first, ControlId second) {
    if (_paintQueued || _closing) return;
    RECT area{}, other{};
    if (GetControlPixelRect(first, 4, area) && second == CID_NONE) {
        if (!LayoutAndPaint(true, &area)) RequestPaint();
        return;
    }
    if (GetControlPixelRect(second, 4, other)) UnionRect(&area, &area, &other);
    if (!IsRectEmpty(&area) && !LayoutAndPaint(true, &area)) RequestPaint();
}

void D2dPanelApp::PaintControlRow(ControlId id, float extraTopDip, float extraBotDip) {
    if (_paintQueued || _closing) return;
    const auto* r = Hit(id);
    if (!r) return;
    const float y = r->y - _layout.ViewTop() + _scrollOffset;
    RepaintViewport(y - extraTopDip, y + r->h + extraBotDip);
}

void D2dPanelApp::RepaintViewport(float from, float to) {
    if (from < kHeroTop + kHeroH) _heroPixels.clear();
    if (_paintQueued || _closing) return;
    const float sc = _dpi / 96;
    const float t = _layout.ViewTop();
    RECT dirty{LONG(std::floor((_layout.left + 10) * sc)),
               LONG(std::floor((t + std::max(0.0f, from - _scrollOffset)) * sc)),
               LONG(std::ceil((_layout.left + kChassisW - 10) * sc)),
               LONG(std::ceil(std::min(_layout.FooterY(), t + to - _scrollOffset) * sc))};
    if (!IsRectEmpty(&dirty) && !LayoutAndPaint(true, &dirty)) RequestPaint();
}

void D2dPanelApp::RepaintFooter() {
    if (_paintQueued || _closing) return;
    if (_tooltipShown && _hoverId == CID_STATUS) {
        RequestPaint();
        return;
    }
    if (Hit(CID_AUTOSTART_TOGGLE)) _hits[_hitIndex[CID_AUTOSTART_TOGGLE]].enabled = !_autoStartBusy;
    const float sc = _dpi / 96;
    RECT dirty{LONG((_layout.left + 8) * sc), LONG((_layout.FooterY() + 4) * sc),
               LONG((_layout.left + kChassisW - 8) * sc), LONG((_layout.FooterY() + kFooterH - 5) * sc)};
    if (!LayoutAndPaint(true, &dirty)) RequestPaint();
}

void D2dPanelApp::Reveal(ControlId id) {
    const auto* r = Hit(id);
    if (!r || !r->inScrollArea) return;
    float scroll = _scrollOffset;
    if (r->y < _layout.ViewTop() + 8)
        scroll += r->y - _layout.ViewTop() - 8;
    else if (r->y + r->h > _layout.FooterY() - 8)
        scroll += r->y + r->h - _layout.FooterY() + 8;
    _scrollOffset = ClampF(scroll, 0, _layout.MaxScroll());
}

bool D2dPanelApp::TryFastScroll(float oldScroll, float newScroll, bool presentToWindow) {
    if (!_frameValid || !_dibBits || !_useDwmAcrylic || _offscreenMode || _tooltipShown || _selectionAnimating ||
        _paintQueued || _draggingSlider != CID_NONE)
        return false;
    const float sc = _dpi / 96;
    if (_palette.dark != _isDark || _palette.lights != theme::Lights::FromConfig(_config)) return false;
    const int dy = int(std::lround((newScroll - oldScroll) * sc));
    if (!dy) return true;
    const float exact = oldScroll + dy / sc;
    if (exact < 0 || exact > _layout.MaxScroll()) return false;
    const int top = int(std::lround(_layout.ViewTop() * sc)), bottom = int(std::lround(_layout.FooterY() * sc));
    const int left = int(std::ceil(9 * sc)), right = _surfPxW - left;
    const int width = right - left, height = bottom - top, shift = std::abs(dy);
    if (height < shift + 12 || width < 16) return false;
    RestoreCaretPixels();
    auto* px = static_cast<uint32_t*>(_dibBits);
    // Reuse the immutable artwork when the wheel uncovers the top of this page.
    // Capture at most 512 KiB, without a caret, focus ring or hover highlight.
    const int rows = std::min({height, int(std::ceil((kHeroTop + kHeroH + 1) * sc)), (512 * 1024 / 4) / _surfPxW});
    if (oldScroll == 0 && dy > 0 && _heroPixels.empty() && _hoverId != CID_LIGHT_MASTER_TOGGLE &&
        _keyFocus != CID_LIGHT_MASTER_TOGGLE && _pressedId == CID_NONE) {
        _heroPixels.assign(px + top * _surfPxW, px + (top + rows) * _surfPxW);
    }
    for (int i = 0; i < height - shift; ++i) {
        int dst = (dy > 0 ? top + i : bottom - i - 1) * _surfPxW + left;
        std::memcpy(px + dst, px + dst + dy * _surfPxW, size_t(width) * 4);
    }
    for (auto& r : _hits)
        if (r.inScrollArea) r.y -= dy / sc;
    _scrollOffset = exact;
    const RECT exposed{left, dy > 0 ? bottom - shift : top, right, dy > 0 ? bottom : top + shift};
    const int sourceRow = int(std::lround(exact * sc));
    const bool reuse = dy < 0 && size_t(sourceRow + shift) * _surfPxW <= _heroPixels.size() &&
                       _hoverId != CID_LIGHT_MASTER_TOGGLE && _keyFocus != CID_LIGHT_MASTER_TOGGLE &&
                       _pressedId != CID_LIGHT_MASTER_TOGGLE;
    if (reuse) {
        for (int i = 0; i < shift; ++i)
            std::memcpy(px + (top + i) * _surfPxW + left, _heroPixels.data() + (sourceRow + i) * _surfPxW + left,
                        size_t(width) * 4);
        if (_focusedInput != CID_NONE && _caretVisible) ToggleCaretDirectPixels(false);
    } else if (!LayoutAndPaint(false, &exposed)) {
        _scrollOffset = oldScroll;
        for (auto& r : _hits)
            if (r.inScrollArea) r.y += dy / sc;
        _frameValid = false;
        return false;
    } else if (presentToWindow && !_offscreenMode && _hwnd && !_selectionAnimating) {
        SetTimer(_hwnd, kTimerIdleTrim, 1500, nullptr);
        SetTimer(_hwnd, kTimerDeepHibernate, 30000, nullptr);
    }
    const auto& p = GetPalette();
    const int barLeft = int(std::floor((kChassisW - 6) * sc)), barRight = int(std::ceil((kChassisW - 3) * sc));
    const float bh = std::max(24.0f, (_layout.viewHeight - 12) * _layout.viewHeight / _layout.bodyHeight);
    const int bt = top + int(std::lround((6 + (_layout.viewHeight - 12 - bh) * exact / _layout.MaxScroll()) * sc));
    const int bb = bt + int(std::lround(bh * sc));
    // Sample untouched, premultiplied backing pixels instead of reconstructing the DWM tint.
    const uint32_t bg = px[top * _surfPxW + right];
    uint32_t thumb = 0;
    for (int shiftBits : {0, 8, 16, 24}) {
        uint32_t v = ((bg >> shiftBits) & 255) * 148 + ((p.muted >> shiftBits) & 255) * 107;
        thumb |= ((v + 127) / 255) << shiftBits;
    }
    for (int row = top; row < bottom; ++row) {
        auto* dst = px + row * _surfPxW;
        std::fill(dst + barLeft, dst + barRight, row >= bt && row < bb ? thumb : bg);
    }
    if (presentToWindow) {
        RECT changed{left, top, barRight, bottom};
        PresentWindow(&changed);
        POINT pt{};
        if (_hwnd && GetCursorPos(&pt) && ScreenToClient(_hwnd, &pt)) {
            auto prev = _hoverId;
            _hoverId = HitTest(pt.x / sc, pt.y / sc);
            if (_hoverId != prev) PaintControls(prev, _hoverId);
        }
    }
    return true;
}

} // namespace checore
