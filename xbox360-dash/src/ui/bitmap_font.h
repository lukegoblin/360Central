#ifndef C360_UI_BITMAP_FONT_H
#define C360_UI_BITMAP_FONT_H

#include "core/config.h"

#include <string>

#ifdef _XBOX
#include <xtl.h>
#include <d3d9.h>
#elif defined(__XSDK__)
#include "xsdk/texture.h"
#endif

namespace c360 {

// Built-in 8x8 ASCII (32..126) bitmap font baked into a 128x64 texture atlas on Xbox 360.
// Guarantees crisp readable typography on bare hardware with zero external font dependencies.
class BitmapFont {
public:
    BitmapFont();
    ~BitmapFont();

#ifdef _XBOX
    bool Init(IDirect3DDevice9* device);
    void Shutdown();
    IDirect3DTexture9* AtlasTexture() const { return atlas_; }
#elif defined(__XSDK__)
    bool Init();
    void Shutdown();
    const XsdkTexture* AtlasTexture() const { return atlas_ready_ ? &atlas_ : NULL; }
#endif

    // Glyph UV rectangle inside the 16x6 character atlas (128x48 active in 128x64 texture)
    static void GetGlyphUV(char ch, float& u0, float& v0, float& u1, float& v1);

    // Pixel width measurement and ellipsis truncation
    static float MeasureWidth(const std::string& text, float scale);
    static float LineHeight(float scale) { return 8.0f * scale; }
    static std::string Truncate(const std::string& text, float max_width_px, float scale);

    // Raw 8-byte bitmap row pointer for ASCII character (32..126)
    static const u8* GetGlyphRows(char ch);

private:
#ifdef _XBOX
    IDirect3DTexture9* atlas_;
#elif defined(__XSDK__)
    XsdkTexture atlas_;
    bool atlas_ready_;
#endif
};

} // namespace c360

#endif // C360_UI_BITMAP_FONT_H
