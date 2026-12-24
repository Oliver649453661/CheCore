#include "panel/app.hpp"
#include "panel/icons.hpp"
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <string_view>
#include <span>

namespace checore {
using namespace panel;

namespace {

// Inline GUIDs for WIC & D2D/DWrite so we never statically import ole32/d2d1/dwrite into the daemon IAT
static const GUID kClsidWicFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID kIidWicFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID kWicFmt32bppPBGRA = {
    0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};
static const GUID kWicContainerPng = {0x1b7cfaf4, 0x713f, 0x473c, {0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf}};
static const GUID kIidD2D1Factory = {0x06152247, 0x6f50, 0x465a, {0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07}};
static const GUID kIidDWriteFactory = {
    0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};

struct DwmMargins {
    int cxLeftWidth, cxRightWidth, cyTopHeight, cyBottomHeight;
};

struct DynGfxApi {
    HMODULE d2d1 = nullptr;
    HMODULE dwrite = nullptr;
    HMODULE ole32 = nullptr;
    HMODULE dwmapi = nullptr;
    HRESULT(WINAPI* pD2D1CreateFactory)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**) = nullptr;
    HRESULT(WINAPI* pDWriteCreateFactory)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**) = nullptr;
    HRESULT(WINAPI* pCoInitializeEx)(LPVOID, DWORD) = nullptr;
    void(WINAPI* pCoUninitialize)() = nullptr;
    HRESULT(WINAPI* pCoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*) = nullptr;
    HRESULT(WINAPI* pDwmExtendFrameIntoClientArea)(HWND, const DwmMargins*) = nullptr;
    HRESULT(WINAPI* pDwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD) = nullptr;
    bool loaded = false;

    bool EnsureLoaded() {
        if (loaded) return true;
        if (!d2d1) d2d1 = LoadLibraryW(L"d2d1.dll");
        if (!dwrite) dwrite = LoadLibraryW(L"dwrite.dll");
        if (!dwmapi) dwmapi = LoadLibraryW(L"dwmapi.dll");
        if (!d2d1 || !dwrite) return false;
        pD2D1CreateFactory = reinterpret_cast<decltype(pD2D1CreateFactory)>(
            reinterpret_cast<void*>(GetProcAddress(d2d1, "D2D1CreateFactory")));
        pDWriteCreateFactory = reinterpret_cast<decltype(pDWriteCreateFactory)>(
            reinterpret_cast<void*>(GetProcAddress(dwrite, "DWriteCreateFactory")));
        if (dwmapi && !pDwmSetWindowAttribute) {
            pDwmExtendFrameIntoClientArea = reinterpret_cast<decltype(pDwmExtendFrameIntoClientArea)>(
                reinterpret_cast<void*>(GetProcAddress(dwmapi, "DwmExtendFrameIntoClientArea")));
            pDwmSetWindowAttribute = reinterpret_cast<decltype(pDwmSetWindowAttribute)>(
                reinterpret_cast<void*>(GetProcAddress(dwmapi, "DwmSetWindowAttribute")));
        }
        loaded = pD2D1CreateFactory && pDWriteCreateFactory;
        return loaded;
    }

    void UnloadD2D() {
        // Free d2d1.dll (and its transitively loaded D3D10Warp/d3d11 stack) while panel idles on its cached DIB
        if (d2d1) {
            FreeLibrary(d2d1);
            d2d1 = nullptr;
            pD2D1CreateFactory = nullptr;
        }
        if (dwrite) {
            FreeLibrary(dwrite);
            dwrite = nullptr;
            pDWriteCreateFactory = nullptr;
        }
        loaded = false;
    }

    bool EnsureCom() {
        if (!ole32) {
            ole32 = LoadLibraryW(L"ole32.dll");
            if (!ole32) return false;
            pCoInitializeEx = reinterpret_cast<decltype(pCoInitializeEx)>(
                reinterpret_cast<void*>(GetProcAddress(ole32, "CoInitializeEx")));
            pCoUninitialize = reinterpret_cast<decltype(pCoUninitialize)>(
                reinterpret_cast<void*>(GetProcAddress(ole32, "CoUninitialize")));
            pCoCreateInstance = reinterpret_cast<decltype(pCoCreateInstance)>(
                reinterpret_cast<void*>(GetProcAddress(ole32, "CoCreateInstance")));
        }
        return pCoInitializeEx && pCoUninitialize && pCoCreateInstance;
    }
};

DynGfxApi& Gfx() {
    static DynGfxApi api;
    return api;
}

} // namespace

bool D2dPanelApp::ApplyDwmBackdrop() {
    if (!_hwnd || !Gfx().pDwmExtendFrameIntoClientArea || !Gfx().pDwmSetWindowAttribute) return false;

    DwmMargins margins = {-1, -1, -1, -1};
    if (FAILED(Gfx().pDwmExtendFrameIntoClientArea(_hwnd, &margins))) return false;

    BOOL darkMode = _isDark ? TRUE : FALSE;
    Gfx().pDwmSetWindowAttribute(_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &darkMode, sizeof(darkMode));

    DWORD cornerPref = 2 /*DWMWCP_ROUND*/;
    Gfx().pDwmSetWindowAttribute(_hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &cornerPref, sizeof(cornerPref));

    DWORD noBorder = 0xFFFFFFFEu /*DWMWA_COLOR_NONE*/;
    Gfx().pDwmSetWindowAttribute(_hwnd, 34 /*DWMWA_BORDER_COLOR*/, &noBorder, sizeof(noBorder));

    DWORD backdrop = 3 /*DWMSBT_TRANSIENTWINDOW (Win11 Acrylic)*/;
    HRESULT hr = Gfx().pDwmSetWindowAttribute(_hwnd, 38 /*DWMWA_SYSTEMBACKDROP_TYPE*/, &backdrop, sizeof(backdrop));
    return SUCCEEDED(hr);
}

bool D2dPanelApp::InitGraphics() {
    if (!Gfx().EnsureLoaded()) return false;

    if (FAILED(Gfx().pD2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, kIidD2D1Factory, nullptr,
                                        (void**)&_d2dFactory)) ||
        !_d2dFactory)
        return false;
    if (FAILED(Gfx().pDWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kIidDWriteFactory,
                                          (IUnknown**)&_dwriteFactory)) ||
        !_dwriteFactory) {
        HibernateGraphics();
        return false;
    }

    D2D1_STROKE_STYLE_PROPERTIES ssp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                   D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    _d2dFactory->CreateStrokeStyle(&ssp, nullptr, 0, &_roundStroke);
    if (!_iconCache) _iconCache = new d2d_icons::IconGeometryCache();
    _iconCache->Init(_d2dFactory);
    _curArrow = LoadCursorW(nullptr, IDC_ARROW);
    _curHand = LoadCursorW(nullptr, IDC_HAND);
    _curIbeam = LoadCursorW(nullptr, IDC_IBEAM);

    auto makeFont = [&](const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight, IDWriteTextFormat** out) {
        _dwriteFactory->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", out);
        if (*out) {
            (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    };

    const wchar_t* uiFam = L"Segoe UI Variable Display";
    const wchar_t* monoFam = L"Cascadia Mono";
    makeFont(uiFam, 20.0f, DWRITE_FONT_WEIGHT_BOLD, &_tfHeading);
    makeFont(uiFam, 18.0f, DWRITE_FONT_WEIGHT_BOLD, &_tfBrand);
    makeFont(uiFam, 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &_tfTitle);
    makeFont(uiFam, 12.5f, DWRITE_FONT_WEIGHT_MEDIUM, &_tfBody);
    makeFont(uiFam, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, &_tfSmall);
    makeFont(uiFam, 10.5f, DWRITE_FONT_WEIGHT_NORMAL, &_tfMicro);
    makeFont(monoFam, 23.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &_tfMonoLg);
    makeFont(monoFam, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &_tfMonoMd);
    makeFont(monoFam, 11.8f, DWRITE_FONT_WEIGHT_MEDIUM, &_tfMonoSm);
    makeFont(monoFam, 10.5f, DWRITE_FONT_WEIGHT_NORMAL, &_tfMonoXs);
    const bool ok = _roundStroke && _tfHeading && _tfBrand && _tfTitle && _tfBody && _tfSmall && _tfMicro &&
                    _tfMonoLg && _tfMonoMd && _tfMonoSm && _tfMonoXs;
    if (!ok) HibernateGraphics();
    return ok;
}

bool D2dPanelApp::EnsureWicFactory() {
    if (_wicFactory) return true;
    if (!Gfx().EnsureCom()) return false;
    if (!_comOwned) {
        const HRESULT hr = Gfx().pCoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return false;
        _comOwned = SUCCEEDED(hr);
    }
    return SUCCEEDED(Gfx().pCoCreateInstance(kClsidWicFactory, nullptr, CLSCTX_INPROC_SERVER, kIidWicFactory,
                                             reinterpret_cast<void**>(&_wicFactory))) &&
           _wicFactory;
}

void D2dPanelApp::MonoDigitFontCache::Release() {
    for (auto*& g : glyphs) {
        if (g) {
            g->Release();
            g = nullptr;
        }
    }
    tf = nullptr;
    advance = 0.0f;
    glyphH = 0.0f;
    ready = false;
}

void D2dPanelApp::ClearTextLayoutCache() {
    for (auto& e : _textCache) {
        if (e.layout) {
            e.layout->Release();
            e.layout = nullptr;
        }
    }
    _textCache.clear();
    _textBuckets.fill(-1);
    _textCacheGen = 0;
    for (auto& mc : _monoCache) mc.Release();
}

static uint64_t HashTextKey(const void* tf, int wQ, int hQ, int align, std::wstring_view txt) {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(reinterpret_cast<uintptr_t>(tf));
    mix((uint64_t)(uint32_t)wQ | ((uint64_t)(uint32_t)hQ << 32));
    mix((uint64_t)(uint32_t)align);
    for (wchar_t c : txt) mix((uint64_t)c);
    return h ? h : 1ULL;
}

IDWriteTextLayout* D2dPanelApp::GetCachedTextLayout(std::wstring_view txt, IDWriteTextFormat* tf, float w, float h,
                                                    int align) {
    if (!_dwriteFactory || !tf || txt.empty()) return nullptr;
    if (_textCache.empty()) _textBuckets.fill(-1);
    const int wQ = (int)std::lround(w * 4.0f);
    const int hQ = (int)std::lround(h * 4.0f);
    const uint64_t hash = HashTextKey(tf, wQ, hQ, align, txt);
    const uint32_t gen = ++_textCacheGen;

    constexpr size_t kMask = 255;
    size_t slot = (size_t)hash & kMask;
    for (size_t probe = 0; probe < 256; ++probe) {
        const int16_t idx = _textBuckets[(slot + probe) & kMask];
        if (idx < 0) break;
        auto& e = _textCache[(size_t)idx];
        if (e.hash == hash && e.tf == tf && e.wQ == wQ && e.hQ == hQ && e.align == align && e.text == txt) {
            e.lastUse = gen;
            return e.layout;
        }
    }

    IDWriteTextLayout* lay = nullptr;
    if (FAILED(_dwriteFactory->CreateTextLayout(txt.data(), (UINT32)txt.size(), tf, std::max(1.0f, w),
                                                std::max(1.0f, h), &lay)) ||
        !lay)
        return nullptr;
    lay->SetTextAlignment(static_cast<DWRITE_TEXT_ALIGNMENT>(align));
    lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    constexpr size_t kMaxCache = 160;
    size_t storeIdx = 0;
    if (_textCache.size() < kMaxCache) {
        storeIdx = _textCache.size();
        _textCache.push_back(TextLayoutEntry{hash, tf, std::wstring(txt), wQ, hQ, align, lay, gen});
    } else {
        size_t victim = 0;
        for (size_t i = 1; i < _textCache.size(); ++i) {
            if (_textCache[i].lastUse < _textCache[victim].lastUse) victim = i;
        }
        if (_textCache[victim].layout) _textCache[victim].layout->Release();
        _textCache[victim] = TextLayoutEntry{hash, tf, std::wstring(txt), wQ, hQ, align, lay, gen};
        storeIdx = victim;
        // Rebuild small 256-slot bucket index on rare eviction
        _textBuckets.fill(-1);
        for (size_t i = 0; i < _textCache.size(); ++i) {
            size_t b = (size_t)_textCache[i].hash & kMask;
            while (_textBuckets[b] >= 0) b = (b + 1) & kMask;
            _textBuckets[b] = (int16_t)i;
        }
        return lay;
    }

    size_t b = (size_t)hash & kMask;
    while (_textBuckets[b] >= 0) b = (b + 1) & kMask;
    _textBuckets[b] = (int16_t)storeIdx;
    return lay;
}

bool D2dPanelApp::TryDrawMonoNumber(std::wstring_view txt, IDWriteTextFormat* tf, float x, float y, float w,
                                    float h, int align) {
    if (!_dwriteFactory || !_rt || !_br || txt.empty() || txt.size() > 16) return false;
    int fontSlot = -1;
    if (tf == _tfMonoLg)
        fontSlot = 0;
    else if (tf == _tfMonoMd)
        fontSlot = 1;
    else if (tf == _tfMonoSm)
        fontSlot = 2;
    else if (tf == _tfMonoXs)
        fontSlot = 3;
    if (fontSlot < 0) return false;

    uint8_t indices[16];
    const size_t n = txt.size();
    for (size_t i = 0; i < n; ++i) {
        wchar_t c = txt[i];
        if (c >= L'0' && c <= L'9')
            indices[i] = (uint8_t)(c - L'0');
        else if (c == L'%')
            indices[i] = 10;
        else if (c == L'°')
            indices[i] = 11;
        else if (c == L'-')
            indices[i] = 12;
        else if (c == L'~')
            indices[i] = 13;
        else if (c == L'C')
            indices[i] = 14;
        else if (c == L'L')
            indices[i] = 15;
        else
            return false;
    }

    auto& mc = _monoCache[fontSlot];
    if (mc.tf != tf) {
        mc.Release();
        mc.tf = tf;
    }
    // Build only the glyphs actually used by this page. Measure the zero
    // once to retain the same alignment even when a readout starts with "--".
    static constexpr wchar_t symbols[] = L"0123456789%°-~CL";
    auto ensureGlyph = [&](unsigned index) {
        auto*& glyph = mc.glyphs[index];
        if (glyph) return true;
        if (FAILED(_dwriteFactory->CreateTextLayout(symbols + index, 1, tf, 64, 64, &glyph)) || !glyph)
            return false;
        glyph->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        glyph->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        glyph->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        return true;
    };
    if (!mc.ready) {
        DWRITE_TEXT_METRICS metrics{};
        if (!ensureGlyph(0) || FAILED(mc.glyphs[0]->GetMetrics(&metrics))) return false;
        mc.advance = metrics.widthIncludingTrailingWhitespace;
        mc.glyphH = metrics.height;
        mc.ready = mc.advance > 1 && mc.glyphH > 1;
        if (!mc.ready) return false;
    }
    for (size_t i = 0; i < n; ++i)
        if (!ensureGlyph(indices[i])) return false;

    const float totalW = mc.advance * (float)n;
    if (totalW > w + 1.0f) return false; // fall back to clipped full layout if tight
    float gx = x;
    if (align == (int)DWRITE_TEXT_ALIGNMENT_TRAILING)
        gx = x + (w - totalW);
    else if (align == (int)DWRITE_TEXT_ALIGNMENT_CENTER)
        gx = x + (w - totalW) * 0.5f;
    const float gy = y + (h - mc.glyphH) * 0.5f;

    for (size_t i = 0; i < n; ++i) {
        _rt->DrawTextLayout(D2D1::Point2F(gx + (float)i * mc.advance, gy), mc.glyphs[indices[i]], _br,
                            D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
    }
    return true;
}

void D2dPanelApp::RestoreCaretPixels(bool discard) {
    if (!_caretBackup.valid) return;
    if (discard) _caretBackup.valid = false;
    if (!_caretBackup.drawn || !_dibBits) return;
    const RECT& rc = _caretBackup.pxRect;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w > 0 && h > 0 && (int)_caretBackup.saved.size() == w * h && rc.left >= 0 && rc.top >= 0 &&
        rc.right <= _surfPxW && rc.bottom <= _surfPxH) {
        auto* bits = static_cast<uint32_t*>(_dibBits);
        for (int row = 0; row < h; ++row) {
            std::memcpy(bits + (rc.top + row) * _surfPxW + rc.left, _caretBackup.saved.data() + row * w,
                        (size_t)w * sizeof(uint32_t));
        }
    }
    _caretBackup.drawn = false;
}

bool D2dPanelApp::ToggleCaretDirectPixels(bool presentToWindow) {
    if (!_frameValid || !_dibBits || _focusedInput == CID_NONE || _replaceInput) return false;
    const float sc = _dpi / 96.0f;

    if (!_caretVisible) {
        if (!_caretBackup.valid || !_caretBackup.drawn) return false;
        RECT rc = _caretBackup.pxRect;
        RestoreCaretPixels(false);
        if (presentToWindow && !_offscreenMode) PresentWindow(&rc);
        return true;
    }

    // Repeated blinks have identical geometry and backing pixels. Every actual
    // repaint, scroll or surface replacement invalidates this small backup.
    if (_caretBackup.valid && !_caretBackup.drawn) {
        const RECT& rc = _caretBackup.pxRect;
        const uint32_t ink = GetPalette().accent;
        for (int row = rc.top; row < rc.bottom; ++row) {
            auto* dst = static_cast<uint32_t*>(_dibBits) + row * _surfPxW;
            std::fill(dst + rc.left, dst + rc.right, ink);
        }
        _caretBackup.drawn = true;
        if (presentToWindow && !_offscreenMode) PresentWindow(&rc);
        return true;
    }
    const auto* hr = Hit(_focusedInput);
    if (!hr) return false;
    const bool hex = _focusedInput == CID_LIGHT_HEX_INPUT;
    auto& mono = _monoCache[hex ? 2 : 1];
    if (!mono.ready && _dwriteFactory) {
        IDWriteTextFormat* fmt = hex ? _tfMonoSm : _tfMonoMd;
        if (fmt) {
            if (mono.tf != fmt) {
                mono.Release();
                mono.tf = fmt;
            }
            if (!mono.glyphs[0]) {
                if (SUCCEEDED(_dwriteFactory->CreateTextLayout(L"0", 1, fmt, 64, 64, &mono.glyphs[0])) &&
                    mono.glyphs[0]) {
                    mono.glyphs[0]->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
                    mono.glyphs[0]->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
                    mono.glyphs[0]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                }
            }
            DWRITE_TEXT_METRICS metrics{};
            if (mono.glyphs[0] && SUCCEEDED(mono.glyphs[0]->GetMetrics(&metrics)) &&
                metrics.widthIncludingTrailingWhitespace > 1 && metrics.height > 1) {
                mono.advance = metrics.widthIncludingTrailingWhitespace;
                mono.glyphH = metrics.height;
                mono.ready = true;
            }
        }
    }
    const float advance = mono.ready ? mono.advance : (hex ? 6.91f : 7.62f);
    const float dipX = hex ? hr->x + 10 + _hexEditText.size() * advance + 1
                           : hr->x + (hr->w + _dpiEditText.size() * advance) * 0.5f + 1;
    const float dipY = hr->y + (hr->h - 15) * 0.5f, dipW = 1.1f, dipH = 15;
    const float viewTop = _layout.ViewTop(), viewBot = _layout.FooterY();
    const float clipTop = std::max(dipY, viewTop);
    const float clipBot = std::min(dipY + dipH, viewBot);
    if (clipBot <= clipTop) return true;

    RECT rc{std::max(0, (int)std::floor(dipX * sc)), std::max(0, (int)std::floor(clipTop * sc)),
            std::min(_surfPxW, (int)std::ceil((dipX + dipW) * sc)),
            std::min(_surfPxH, (int)std::ceil(clipBot * sc))};
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;

    if (_caretBackup.valid && _caretBackup.drawn) RestoreCaretPixels();
    _caretBackup.pxRect = rc;
    _caretBackup.saved.resize((size_t)(w * h));
    auto* bits = static_cast<uint32_t*>(_dibBits);
    const unsigned int acc = GetPalette().accent; // opaque premultiplied BGRA == ARGB on LE
    for (int row = 0; row < h; ++row) {
        uint32_t* dst = bits + (rc.top + row) * _surfPxW + rc.left;
        std::memcpy(_caretBackup.saved.data() + row * w, dst, (size_t)w * sizeof(uint32_t));
        for (int col = 0; col < w; ++col) dst[col] = acc;
    }
    _caretBackup.valid = true;
    _caretBackup.drawn = true;
    if (presentToWindow && !_offscreenMode) PresentWindow(&rc);
    return true;
}

void D2dPanelApp::HibernateGraphics() {
    auto rel = [](auto*& p) {
        if (p) {
            p->Release();
            p = nullptr;
        }
    };
    ReleaseRenderTargetOnly();
    if (_tileDc) {
        DeleteDC(_tileDc);
        _tileDc = nullptr;
    }
    if (_tileBmp) {
        DeleteObject(_tileBmp);
        _tileBmp = nullptr;
        _tileBits = nullptr;
    }
    _tilePxW = 0;
    _tilePxH = 0;
    ClearTextLayoutCache();
    if (_iconCache) {
        _iconCache->Release();
        delete _iconCache;
        _iconCache = nullptr;
    }
    rel(_tfHeading);
    rel(_tfBrand);
    rel(_tfTitle);
    rel(_tfBody);
    rel(_tfSmall);
    rel(_tfMicro);
    rel(_tfMonoLg);
    rel(_tfMonoMd);
    rel(_tfMonoSm);
    rel(_tfMonoXs);
    rel(_roundStroke);
    rel(_dwriteFactory);
    rel(_d2dFactory);
    Gfx().UnloadD2D();
    TrimProcessMemory();
}

void D2dPanelApp::ShutdownGraphics() {
    auto rel = [](auto*& p) {
        if (p) {
            p->Release();
            p = nullptr;
        }
    };
    ReleaseSurface();
    HibernateGraphics();
    rel(_wicFactory);
    if (_comOwned && Gfx().pCoUninitialize) {
        Gfx().pCoUninitialize();
        _comOwned = false;
    }
}

void D2dPanelApp::ReleaseRenderTargetOnly() {
    std::vector<uint32_t>().swap(_heroPixels);
    auto release = [](auto*& resource) {
        if (resource) {
            resource->Release();
            resource = nullptr;
        }
    };
    _brushes.Release();
    release(_br);
    _rt = nullptr;
    release(_dcRt);
    _tileBound = false;
}

void D2dPanelApp::ReleaseSurface() {
    RestoreCaretPixels();
    ReleaseRenderTargetOnly();
    if (_tileDc) {
        DeleteDC(_tileDc);
        _tileDc = nullptr;
    }
    if (_tileBmp) {
        DeleteObject(_tileBmp);
        _tileBmp = nullptr;
        _tileBits = nullptr;
    }
    _tilePxW = 0;
    _tilePxH = 0;
    if (_dibDc) {
        DeleteDC(_dibDc);
        _dibDc = nullptr;
    }
    if (_dibBmp) {
        DeleteObject(_dibBmp);
        _dibBmp = nullptr;
        _dibBits = nullptr;
    }
    _frameValid = false;
    _surfPxW = 0;
    _surfPxH = 0;
}

bool D2dPanelApp::EnsureRenderTarget() {
    if (_dcRt && _rt && _br && _d2dFactory && _dwriteFactory && _tfMonoXs) {
        if (!_tileBound && _tileDc && _tilePxW > 0 && _tilePxH > 0) {
            RECT tr{0, 0, _tilePxW, _tilePxH};
            if (FAILED(_dcRt->BindDC(_tileDc, &tr))) {
                ReleaseRenderTargetOnly();
                return false;
            }
            _tileBound = true;
        }
        return _tileBound;
    }
    ReleaseRenderTargetOnly();
    if (!_d2dFactory || !_dwriteFactory || !_iconCache || !_tfMonoXs) {
        if (!InitGraphics()) return false;
    }

    D2D1_RENDER_TARGET_PROPERTIES props =
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                     D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                     _dpi, _dpi, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);

    if (FAILED(_d2dFactory->CreateDCRenderTarget(&props, &_dcRt)) || !_dcRt) {
        ReleaseRenderTargetOnly();
        return false;
    }
    _rt = _dcRt;
    _rt->SetDpi(_dpi, _dpi);
    _rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    _rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (FAILED(_rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &_br))) {
        ReleaseRenderTargetOnly();
        return false;
    }
    if (_tileDc && _tilePxW > 0 && _tilePxH > 0) {
        RECT tr{0, 0, _tilePxW, _tilePxH};
        if (FAILED(_dcRt->BindDC(_tileDc, &tr))) {
            ReleaseRenderTargetOnly();
            return false;
        }
        _tileBound = true;
    }
    return _tileBound;
}

bool D2dPanelApp::EnsureSurface(int pxW, int pxH) {
    pxW = std::max(16, pxW);
    pxH = std::max(16, pxH);
    constexpr int kTileMaxPxH = 112; // A slider and its readout fit in one tile at 150%.
    const int wantTileH = std::min(pxH, kTileMaxPxH);
    if (_dibBmp && _dibDc && _tileBmp && _tileDc && _surfPxW == pxW && _surfPxH == pxH) return EnsureRenderTarget();

    auto makeDib = [](int w, int h, HDC& outDc, HBITMAP& outBmp, void*& outBits) -> bool {
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; // top-down 32bpp PBGRA
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        outBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &outBits, nullptr, 0);
        outDc = CreateCompatibleDC(nullptr);
        return outBmp && outDc && SelectObject(outDc, outBmp);
    };

    // Preserve _dcRt & _tileBmp when only full-surface height changes (e.g. opening drawers)!
    RestoreCaretPixels();
    _frameValid = false;
    if (_dibDc) {
        DeleteDC(_dibDc);
        _dibDc = nullptr;
    }
    if (_dibBmp) {
        DeleteObject(_dibBmp);
        _dibBmp = nullptr;
        _dibBits = nullptr;
    }
    _surfPxW = 0;
    _surfPxH = 0;

    if (!makeDib(pxW, pxH, _dibDc, _dibBmp, _dibBits)) {
        ReleaseSurface();
        return false;
    }
    _surfPxW = pxW;
    _surfPxH = pxH;

    if (!_tileBmp || !_tileDc || _tilePxW != pxW || _tilePxH < wantTileH) {
        ReleaseRenderTargetOnly();
        if (_tileDc) {
            DeleteDC(_tileDc);
            _tileDc = nullptr;
        }
        if (_tileBmp) {
            DeleteObject(_tileBmp);
            _tileBmp = nullptr;
            _tileBits = nullptr;
        }
        _tilePxW = 0;
        _tilePxH = 0;
        _tileBound = false;
        if (!makeDib(pxW, wantTileH, _tileDc, _tileBmp, _tileBits)) {
            ReleaseSurface();
            return false;
        }
        _tilePxW = pxW;
        _tilePxH = wantTileH;
    }
    return EnsureRenderTarget();
}

void D2dPanelApp::BrushCache::ReleaseTheme() {
    if (hero) hero->Release();
    if (glow) glow->Release();
    if (spectrum) spectrum->Release();
    hero = nullptr;
    glow = nullptr;
    spectrum = nullptr;
}

void D2dPanelApp::BrushCache::Release() {
    auto drop = [](auto*& brush) {
        if (brush) {
            brush->Release();
            brush = nullptr;
        }
    };
    ReleaseTheme();
    drop(ceramic);
    drop(mouseBody);
    drop(mouseKeys);
}

void D2dPanelApp::EnsureBrushCache() {
    const auto finish = _snap.mouse.connected ? _snap.mouse.identity.Finish() : ShellFinish::Unknown;
    if (_brushes.hero && _brushes.glow && _brushes.finish == finish) return;
    if (_brushes.finish != finish) {
        _brushes.Release();
        _brushes.finish = finish;
    }
    const auto& p = GetPalette();
    auto stops = [&](std::span<const Color> colors) -> ID2D1GradientStopCollection* {
        D2D1_GRADIENT_STOP data[8]{};
        if (colors.size() < 2 || colors.size() > std::size(data)) return nullptr;
        size_t i = 0;
        for (Color c : colors) {
            data[i] = {float(i) / (colors.size() - 1), D2D1::ColorF(c & 0xffffff, float(c >> 24) / 255)};
            ++i;
        }
        ID2D1GradientStopCollection* collection = nullptr;
        _rt->CreateGradientStopCollection(data, static_cast<UINT>(i), &collection);
        return collection;
    };
    auto linear = [&](ID2D1LinearGradientBrush*& brush, std::span<const Color> colors) {
        if (brush) return;
        if (auto* collection = stops(colors)) {
            _rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {1, 1}), collection, &brush);
            collection->Release();
        }
    };
    linear(_brushes.hero, std::array{p.heroStart, p.heroEnd});
    linear(_brushes.ceramic, std::array{0xFFACB5C9, 0xFFEFF3F8, 0xFFFFFFFF, 0xFFE1E3F2, 0xFF98A3B7});
    linear(_brushes.spectrum, theme::Spectrum(_isDark));
    switch (finish) {
    case ShellFinish::Red:
        linear(_brushes.mouseBody, std::array{0xFFB70D22, 0xFFED263B, 0xFFF23D4B, 0xFFED253B, 0xFFDA0B24,
                                              0xFFB8051A, 0xFF970313, 0xFFB51526});
        linear(_brushes.mouseKeys,
               std::array{0xFFE82337, 0xFFF6364A, 0xFFEF2A40, 0xFFDD0B29, 0xFFCD0322, 0xFFBD081F});
        break;
    case ShellFinish::White:
        linear(_brushes.mouseBody, std::array{0xFFB8BBC5, 0xFFF3F3F8, 0xFFFFFFFF, 0xFFE5E7F1, 0xFFA0A8B6});
        linear(_brushes.mouseKeys, std::array{0xFFEDEFF4, 0xFFFFFFFF, 0xFFF9FAFB, 0xFFDADDE7});
        break;
    case ShellFinish::Black:
        linear(_brushes.mouseBody, std::array{0xFF15161B, 0xFF36383F, 0xFF292A30, 0xFF121318, 0xFF07080A});
        linear(_brushes.mouseKeys, std::array{0xFF292A31, 0xFF3F414A, 0xFF2B2C31, 0xFF131417});
        break;
    case ShellFinish::Magenta:
        linear(_brushes.mouseBody, std::array{0xFFAF0F61, 0xFFF13990, 0xFFEB1F82, 0xFFB6085F, 0xFF90074F});
        linear(_brushes.mouseKeys, std::array{0xFFDA237B, 0xFFF13D9C, 0xFFE82287, 0xFFB70C64});
        break;
    case ShellFinish::Unknown:
        break;
    }
    if (_brushes.glow) return;
    const Color glow[] = {p.heroGlow, (p.heroGlow & 0xffffff) | 0x58000000, p.heroGlow & 0xffffff};
    if (auto* collection = stops(glow)) {
        _rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({0, 0}, {0, 0}, 1, 1), collection,
                                       &_brushes.glow);
        collection->Release();
    }
}

bool D2dPanelApp::RenderPreviewToPng(const std::wstring& pngPath, const std::string& forceTheme,
                                     bool expandedDrawers, double dpi, Page page, bool offline,
                                     const std::string& color) {
    D2dPanelApp app(0, 0, true);
    app._offscreenMode = true;
    app._dpi = (float)dpi;
    if (forceTheme == "dark")
        app._isDark = true;
    else if (forceTheme == "light")
        app._isDark = false;

    app._page = page;
    app.PopulateSample(offline);
    if (color == "off")
        app._config.lightsEnabled = false;
    else if (!color.empty())
        app._hexEditText = app._config.mbColorHex = color;
    if (expandedDrawers) {
        app._fanDrawerOpen = page == Page::Cooling && !offline;
        app._dpiFineTuneOpen = page == Page::Mouse;
        app._config.syncRamWithMotherboard = page != Page::Lighting;
    }
    app.SyncLiveSlidersFromState();

    if (!app.InitGraphics() || !app.LayoutAndPaint(false)) return false;
    if (!app._dibBits || !app.EnsureWicFactory()) return false;

    IWICBitmap* wicBmp = nullptr;
    const UINT stride = static_cast<UINT>(app._surfPxW) * 4;
    if (FAILED(app._wicFactory->CreateBitmapFromMemory((UINT)app._surfPxW, (UINT)app._surfPxH, kWicFmt32bppPBGRA,
                                                       stride, stride * (UINT)app._surfPxH,
                                                       static_cast<BYTE*>(app._dibBits), &wicBmp)) ||
        !wicBmp) {
        return false;
    }

    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    if (SUCCEEDED(app._wicFactory->CreateStream(&stream)) && stream &&
        SUCCEEDED(stream->InitializeFromFilename(pngPath.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(app._wicFactory->CreateEncoder(kWicContainerPng, nullptr, &enc)) && enc &&
        SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && frame && SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize((UINT)app._surfPxW, (UINT)app._surfPxH))) {
        WICPixelFormatGUID pf = kWicFmt32bppPBGRA;
        frame->SetPixelFormat(&pf);
        frame->SetResolution(dpi, dpi);
        if (SUCCEEDED(frame->WriteSource(wicBmp, nullptr)) && SUCCEEDED(frame->Commit()) &&
            SUCCEEDED(enc->Commit())) {
            ok = true;
        }
    }
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    wicBmp->Release();
    return ok;
}

} // namespace checore
