#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct SysGlyphEntry {
    r_tex_c* tex = nullptr;
    int width = 0;
    int height = 0;
    int advance = 0;
};

#if defined(__APPLE__)

#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>

class MacCoreTextGlyphCache {
public:
    static MacCoreTextGlyphCache& Instance() {
        static MacCoreTextGlyphCache inst;
        return inst;
    }

    const SysGlyphEntry* GetGlyph(r_renderer_c* renderer, int height, char32_t cp) {
        if (!renderer || !renderer->texMan || height <= 0) return nullptr;
        if (texMan_ != renderer->texMan) {
            Clear();
            texMan_ = renderer->texMan;
        }
        uint64_t key = (uint64_t(uint32_t(height)) << 32) | uint64_t(uint32_t(cp));
        auto it = cache_.find(key);
        if (it != cache_.end()) {
            return it->second.tex ? &it->second : nullptr;
        }
        auto [inserted, _] = cache_.emplace(key, RasterizeGlyph(renderer, height, cp));
        return inserted->second.tex ? &inserted->second : nullptr;
    }

    void Clear() {
        for (auto& kv : cache_) delete kv.second.tex;
        cache_.clear();
        texMan_ = nullptr;
    }

private:
    MacCoreTextGlyphCache() : colorSpace_(CGColorSpaceCreateDeviceRGB()) {}
    ~MacCoreTextGlyphCache() {
        Clear();
        for (auto& kv : baseFonts_) {
            if (kv.second) CFRelease(kv.second);
        }
        if (colorSpace_) CGColorSpaceRelease(colorSpace_);
    }

    CTFontRef GetBaseFont(int fontSizePx) {
        auto it = baseFonts_.find(fontSizePx);
        if (it != baseFonts_.end()) return it->second;
        CGFloat sz = CGFloat(fontSizePx);
        CTFontRef f = CTFontCreateWithName(CFSTR("PingFangSC-Regular"), sz, nullptr);
        if (!f) f = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, sz, nullptr);
        baseFonts_[fontSizePx] = f;
        return f;
    }

    SysGlyphEntry RasterizeGlyph(r_renderer_c* renderer, int height, char32_t cp) {
        SysGlyphEntry out{};
        if (!colorSpace_) return out;

        UniChar utf16[2];
        CFIndex utf16Len = 0;
        if (cp <= 0xFFFF) {
            utf16[0] = UniChar(cp);
            utf16Len = 1;
        } else if (cp <= 0x10FFFF) {
            char32_t v = cp - 0x10000;
            utf16[0] = UniChar(0xD800 + (v >> 10));
            utf16[1] = UniChar(0xDC00 + (v & 0x3FF));
            utf16Len = 2;
        } else {
            return out;
        }

        int fontSizePx = std::max(8, int(std::lround(height * 0.86)));
        CTFontRef baseFont = GetBaseFont(fontSizePx);
        if (!baseFont) return out;

        CFStringRef strRef = CFStringCreateWithCharactersNoCopy(
            kCFAllocatorDefault, utf16, utf16Len, kCFAllocatorNull);
        if (!strRef) return out;

        CTFontRef font = CTFontCreateForString(baseFont, strRef, CFRangeMake(0, utf16Len));
        CFRelease(strRef);
        if (!font) font = CTFontRef(CFRetain(baseFont));

        CGGlyph glyphs[2] = {0, 0};
        if (!CTFontGetGlyphsForCharacters(font, utf16, glyphs, utf16Len)) {
            CFRelease(font);
            return out;
        }

        CGSize advances[2] = {};
        double adv = CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, glyphs, advances, 1);
        int advancePx = std::max(1, int(std::ceil(adv)));
        int texW = advancePx + 2;
        int texH = height;

        size_t byteCount = size_t(texW) * size_t(texH) * 4;
        scratchRgba_.assign(byteCount, 0);

        CGContextRef ctx = CGBitmapContextCreate(
            scratchRgba_.data(), size_t(texW), size_t(texH), 8, size_t(texW) * 4,
            colorSpace_, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
        if (!ctx) {
            CFRelease(font);
            return out;
        }

        CGFloat descent = CTFontGetDescent(font);
        CGFloat ascent = CTFontGetAscent(font);
        CGFloat baselineY = std::max(descent, descent + (CGFloat(texH) - (ascent + descent)) * 0.5);

        CGContextSetShouldAntialias(ctx, true);
        CGContextSetAllowsAntialiasing(ctx, true);
        CGContextSetShouldSmoothFonts(ctx, true);
        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);

        CGPoint pos = CGPointMake(1.0, baselineY);
        CTFontDrawGlyphs(font, glyphs, &pos, 1, ctx);
        CGContextRelease(ctx);
        CFRelease(font);

        for (size_t i = 0; i < byteCount; i += 4) {
            if (scratchRgba_[i + 3] > 0) {
                scratchRgba_[i + 0] = 255;
                scratchRgba_[i + 1] = 255;
                scratchRgba_[i + 2] = 255;
            }
        }

        auto img = std::make_unique<image_c>(renderer->sys ? renderer->sys->con : nullptr);
        if (!img->CopyRaw(IMGTYPE_RGBA, dword(texW), dword(texH), scratchRgba_.data())) return out;

        r_tex_c* tex = new r_tex_c(renderer->texMan, std::move(img), TF_NOMIPMAP | TF_CLAMP);
        if (!tex || tex->status != r_tex_c::DONE) {
            delete tex;
            return out;
        }

        out = { tex, texW, texH, advancePx };
        return out;
    }

    r_ITexManager* texMan_ = nullptr;
    CGColorSpaceRef colorSpace_ = nullptr;
    std::unordered_map<int, CTFontRef> baseFonts_;
    std::unordered_map<uint64_t, SysGlyphEntry> cache_;
    std::vector<uint8_t> scratchRgba_;
};

using SystemGlyphCache = MacCoreTextGlyphCache;
#elif defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

class WinGdiGlyphCache {
public:
    static WinGdiGlyphCache& Instance() {
        static WinGdiGlyphCache inst;
        return inst;
    }

    const SysGlyphEntry* GetGlyph(r_renderer_c* renderer, int height, char32_t cp) {
        if (!renderer || !renderer->texMan || height <= 0) return nullptr;
        if (texMan_ != renderer->texMan) {
            Clear();
            texMan_ = renderer->texMan;
        }
        uint64_t key = (uint64_t(uint32_t(height)) << 32) | uint64_t(uint32_t(cp));
        auto it = cache_.find(key);
        if (it != cache_.end()) {
            return it->second.tex ? &it->second : nullptr;
        }
        auto [inserted, _] = cache_.emplace(key, RasterizeGlyph(renderer, height, cp));
        return inserted->second.tex ? &inserted->second : nullptr;
    }

    void Clear() {
        for (auto& kv : cache_) delete kv.second.tex;
        cache_.clear();
        texMan_ = nullptr;
    }

private:
    WinGdiGlyphCache() {
        HDC screenDc = GetDC(nullptr);
        memDc_ = CreateCompatibleDC(screenDc);
        ReleaseDC(nullptr, screenDc);
    }

    ~WinGdiGlyphCache() {
        Clear();
        for (auto& kv : fonts_) {
            if (kv.second) DeleteObject(kv.second);
        }
        if (memDc_) DeleteDC(memDc_);
    }

    HFONT GetFont(int fontSizePx) {
        auto it = fonts_.find(fontSizePx);
        if (it != fonts_.end()) return it->second;

        LOGFONTW lf{};
        lf.lfHeight = -fontSizePx;
        lf.lfWeight = FW_NORMAL;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");

        HFONT f = CreateFontIndirectW(&lf);
        fonts_[fontSizePx] = f;
        return f;
    }

    SysGlyphEntry RasterizeGlyph(r_renderer_c* renderer, int height, char32_t cp) {
        SysGlyphEntry out{};
        if (!memDc_) return out;

        wchar_t utf16[3] = {0, 0, 0};
        int utf16Len = 0;
        if (cp <= 0xFFFF) {
            utf16[0] = wchar_t(cp);
            utf16Len = 1;
        } else if (cp <= 0x10FFFF) {
            char32_t v = cp - 0x10000;
            utf16[0] = wchar_t(0xD800 + (v >> 10));
            utf16[1] = wchar_t(0xDC00 + (v & 0x3FF));
            utf16Len = 2;
        } else {
            return out;
        }

        int fontSizePx = std::max(8, int(std::lround(height * 0.86)));
        HFONT font = GetFont(fontSizePx);
        if (!font) return out;

        HGDIOBJ oldFont = SelectObject(memDc_, font);

        SIZE textSize{};
        if (!GetTextExtentPoint32W(memDc_, utf16, utf16Len, &textSize) || textSize.cx <= 0) {
            SelectObject(memDc_, oldFont);
            return out;
        }

        int advancePx = std::max(1, int(textSize.cx));
        int texW = advancePx + 2;
        int texH = height;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = texW;
        bmi.bmiHeader.biHeight = -texH;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(memDc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            if (dib) DeleteObject(dib);
            SelectObject(memDc_, oldFont);
            return out;
        }

        HGDIOBJ oldBmp = SelectObject(memDc_, dib);

        RECT rc{0, 0, texW, texH};
        FillRect(memDc_, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        SetBkMode(memDc_, TRANSPARENT);
        SetTextColor(memDc_, RGB(255, 255, 255));

        int drawY = std::max(0, (texH - int(textSize.cy)) / 2);
        TextOutW(memDc_, 1, drawY, utf16, utf16Len);
        GdiFlush();

        size_t pixelCount = size_t(texW) * size_t(texH);
        scratchRgba_.resize(pixelCount * 4);
        const uint8_t* src = static_cast<const uint8_t*>(bits);

        for (size_t i = 0; i < pixelCount; ++i) {
            uint8_t b = src[i * 4 + 0];
            uint8_t g = src[i * 4 + 1];
            uint8_t r = src[i * 4 + 2];
            uint8_t alpha = uint8_t((uint32_t(r) + uint32_t(g) + uint32_t(b)) / 3);
            if (alpha > 0) {
                scratchRgba_[i * 4 + 0] = 255;
                scratchRgba_[i * 4 + 1] = 255;
                scratchRgba_[i * 4 + 2] = 255;
                scratchRgba_[i * 4 + 3] = alpha;
            } else {
                scratchRgba_[i * 4 + 0] = 0;
                scratchRgba_[i * 4 + 1] = 0;
                scratchRgba_[i * 4 + 2] = 0;
                scratchRgba_[i * 4 + 3] = 0;
            }
        }

        SelectObject(memDc_, oldBmp);
        DeleteObject(dib);
        SelectObject(memDc_, oldFont);

        auto img = std::make_unique<image_c>(renderer->sys ? renderer->sys->con : nullptr);
        if (!img->CopyRaw(IMGTYPE_RGBA, dword(texW), dword(texH), scratchRgba_.data())) return out;

        r_tex_c* tex = new r_tex_c(renderer->texMan, std::move(img), TF_NOMIPMAP | TF_CLAMP);
        if (!tex || tex->status != r_tex_c::DONE) {
            delete tex;
            return out;
        }

        out = { tex, texW, texH, advancePx };
        return out;
    }

    r_ITexManager* texMan_ = nullptr;
    HDC memDc_ = nullptr;
    std::unordered_map<int, HFONT> fonts_;
    std::unordered_map<uint64_t, SysGlyphEntry> cache_;
    std::vector<uint8_t> scratchRgba_;
};

using SystemGlyphCache = WinGdiGlyphCache;
#elif defined(__linux__)

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H

class LinuxFtGlyphCache {
public:
    static LinuxFtGlyphCache& Instance() {
        static LinuxFtGlyphCache inst;
        return inst;
    }

    const SysGlyphEntry* GetGlyph(r_renderer_c* renderer, int height, char32_t cp) {
        if (!renderer || !renderer->texMan || height <= 0 || !ftLib_) return nullptr;
        if (texMan_ != renderer->texMan) {
            Clear();
            texMan_ = renderer->texMan;
        }
        uint64_t key = (uint64_t(uint32_t(height)) << 32) | uint64_t(uint32_t(cp));
        auto it = cache_.find(key);
        if (it != cache_.end()) {
            return it->second.tex ? &it->second : nullptr;
        }
        auto [inserted, _] = cache_.emplace(key, RasterizeGlyph(renderer, height, cp));
        return inserted->second.tex ? &inserted->second : nullptr;
    }

    void Clear() {
        for (auto& kv : cache_) delete kv.second.tex;
        cache_.clear();
        texMan_ = nullptr;
    }

private:
    LinuxFtGlyphCache() {
        FcInit();
        FT_Init_FreeType(&ftLib_);
    }

    ~LinuxFtGlyphCache() {
        Clear();
        for (auto& kv : faces_) {
            if (kv.second) FT_Done_Face(kv.second);
        }
        if (ftLib_) FT_Done_FreeType(ftLib_);
    }

    FT_Face FindFaceForCodepoint(char32_t cp) {
        FcPattern* pat = FcPatternCreate();
        FcCharSet* cs = FcCharSetCreate();
        FcCharSetAddChar(cs, FcChar32(cp));
        FcPatternAddCharSet(pat, FC_CHARSET, cs);
        FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>("sans-serif"));
        FcConfigSubstitute(nullptr, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);

        FcResult result;
        FcPattern* match = FcFontMatch(nullptr, pat, &result);
        FcCharSetDestroy(cs);
        FcPatternDestroy(pat);
        if (!match) return nullptr;

        FcChar8* file = nullptr;
        int index = 0;
        FT_Face face = nullptr;
        if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) {
            FcPatternGetInteger(match, FC_INDEX, 0, &index);
            std::string key = std::string(reinterpret_cast<const char*>(file)) + "#" + std::to_string(index);
            auto it = faces_.find(key);
            if (it != faces_.end()) {
                face = it->second;
            } else if (FT_New_Face(ftLib_, reinterpret_cast<const char*>(file), index, &face) == 0) {
                faces_[key] = face;
            } else {
                face = nullptr;
            }
        }
        FcPatternDestroy(match);
        return face;
    }

    SysGlyphEntry RasterizeGlyph(r_renderer_c* renderer, int height, char32_t cp) {
        SysGlyphEntry out{};
        FT_Face face = FindFaceForCodepoint(cp);
        if (!face) return out;

        int fontSizePx = std::max(8, int(std::lround(height * 0.86)));
        FT_Set_Pixel_Sizes(face, 0, FT_UInt(fontSizePx));

        if (FT_Load_Char(face, FT_ULong(cp), FT_LOAD_RENDER) != 0) return out;

        FT_GlyphSlot slot = face->glyph;
        int advancePx = std::max(1, int(slot->advance.x >> 6));
        int texW = std::max(advancePx + 2, int(slot->bitmap_left + int(slot->bitmap.width) + 2));
        int texH = height;

        size_t byteCount = size_t(texW) * size_t(texH) * 4;
        scratchRgba_.assign(byteCount, 0);

        int ascent = int(face->size->metrics.ascender >> 6);
        int descent = int(-face->size->metrics.descender >> 6);
        int baselineY = std::max(ascent, (texH + ascent - descent) / 2);

        int dstX0 = std::max(0, int(slot->bitmap_left) + 1);
        int dstY0 = baselineY - int(slot->bitmap_top);

        for (unsigned int row = 0; row < slot->bitmap.rows; ++row) {
            int y = dstY0 + int(row);
            if (y < 0 || y >= texH) continue;
            for (unsigned int col = 0; col < slot->bitmap.width; ++col) {
                int x = dstX0 + int(col);
                if (x < 0 || x >= texW) continue;
                uint8_t alpha = slot->bitmap.buffer[row * slot->bitmap.pitch + col];
                if (alpha > 0) {
                    size_t idx = (size_t(y) * size_t(texW) + size_t(x)) * 4;
                    scratchRgba_[idx + 0] = 255;
                    scratchRgba_[idx + 1] = 255;
                    scratchRgba_[idx + 2] = 255;
                    scratchRgba_[idx + 3] = alpha;
                }
            }
        }

        auto img = std::make_unique<image_c>(renderer->sys ? renderer->sys->con : nullptr);
        if (!img->CopyRaw(IMGTYPE_RGBA, dword(texW), dword(texH), scratchRgba_.data())) return out;

        r_tex_c* tex = new r_tex_c(renderer->texMan, std::move(img), TF_NOMIPMAP | TF_CLAMP);
        if (!tex || tex->status != r_tex_c::DONE) {
            delete tex;
            return out;
        }

        out = { tex, texW, texH, advancePx };
        return out;
    }

    r_ITexManager* texMan_ = nullptr;
    FT_Library ftLib_ = nullptr;
    std::unordered_map<std::string, FT_Face> faces_;
    std::unordered_map<uint64_t, SysGlyphEntry> cache_;
    std::vector<uint8_t> scratchRgba_;
};

using SystemGlyphCache = LinuxFtGlyphCache;

#endif
