// Every EXIF orientation must load upright: `make test`.
// Each case stores the upright test card the way a camera would (e.g. 6 =
// sensor rotated, so the pixels are turned 90° counter-clockwise), tags it,
// and checks load_image() undoes it. Also covers big-endian (iPhone) EXIF and
// an XMP APP1 block after the Exif one.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <jpeglib.h>

#include "../src/image.h"

namespace {

// Upright card: four quadrants of distinct colours, so any rotation or mirror shows.
const uint8_t QUAD[4][3] = {{220, 30, 30}, {30, 200, 30}, {30, 30, 220}, {230, 230, 40}};  // TL TR BL BR
constexpr int W = 96, H = 64;

Image card() {
    Image img(W, H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) memcpy(img.at(x, y), QUAD[(y >= H / 2) * 2 + (x >= W / 2)], 3);
    return img;
}

Image rot_cw(const Image& s) {
    Image d(s.h, s.w);
    for (int y = 0; y < d.h; y++)
        for (int x = 0; x < d.w; x++) memcpy(d.at(x, y), s.at(y, s.h - 1 - x), 3);
    return d;
}
Image rot_ccw(const Image& s) { return rot_cw(rot_cw(rot_cw(s))); }
Image mirror(const Image& s) {
    Image d(s.w, s.h);
    for (int y = 0; y < d.h; y++)
        for (int x = 0; x < d.w; x++) memcpy(d.at(x, y), s.at(s.w - 1 - x, y), 3);
    return d;
}

// What the camera stores for each orientation tag, given the upright scene.
Image stored(const Image& u, int o) {
    switch (o) {
        case 2: return mirror(u);
        case 3: return rot_cw(rot_cw(u));
        case 4: return mirror(rot_cw(rot_cw(u)));
        case 5: return mirror(rot_cw(u));   // transpose
        case 6: return rot_ccw(u);          // shown by turning 90° clockwise
        case 7: return mirror(rot_ccw(u));  // transverse
        case 8: return rot_cw(u);           // shown by turning 90° counter-clockwise
        default: return u;
    }
}

std::vector<uint8_t> exif_block(int o, bool big_endian) {
    std::vector<uint8_t> b = {'E', 'x', 'i', 'f', 0, 0};
    auto u16 = [&](int v) { big_endian ? b.insert(b.end(), {uint8_t(v >> 8), uint8_t(v)}) : b.insert(b.end(), {uint8_t(v), uint8_t(v >> 8)}); };
    auto u32 = [&](uint32_t v) { big_endian ? (u16(v >> 16), u16(v & 0xFFFF)) : (u16(v & 0xFFFF), u16(v >> 16)); };
    b.insert(b.end(), big_endian ? std::initializer_list<uint8_t>{'M', 'M'} : std::initializer_list<uint8_t>{'I', 'I'});
    u16(42);
    u32(8);       // IFD0 offset
    u16(1);       // one entry
    u16(0x0112);  // Orientation
    u16(3);       // SHORT
    u32(1);
    u16(o);
    u16(0);
    u32(0);  // no next IFD
    return b;
}

void write_tagged(const std::string& path, const Image& img, int o, bool big_endian, bool xmp) {
    FILE* f = fopen(path.c_str(), "wb");
    jpeg_compress_struct c;
    jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);
    jpeg_create_compress(&c);
    jpeg_stdio_dest(&c, f);
    c.image_width = img.w;
    c.image_height = img.h;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, 95, TRUE);
    jpeg_start_compress(&c, TRUE);
    auto exif = exif_block(o, big_endian);
    jpeg_write_marker(&c, JPEG_APP0 + 1, exif.data(), exif.size());
    if (xmp) {
        const char x[] = "http://ns.adobe.com/xap/1.0/\0<x:xmpmeta/>";
        jpeg_write_marker(&c, JPEG_APP0 + 1, reinterpret_cast<const JOCTET*>(x), sizeof x);
    }
    while (c.next_scanline < c.image_height) {
        JSAMPROW row = const_cast<uint8_t*>(img.at(0, c.next_scanline));
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    fclose(f);
}

// Colour at the centre of each quadrant must match the upright card.
bool upright(const Image& img) {
    if (img.w != W || img.h != H) return false;
    for (int q = 0; q < 4; q++) {
        const uint8_t* p = img.at((q % 2) * W / 2 + W / 4, (q / 2) * H / 2 + H / 4);
        for (int ch = 0; ch < 3; ch++)
            if (std::abs(p[ch] - QUAD[q][ch]) > 40) return false;
    }
    return true;
}

}  // namespace

int main() {
    const Image u = card();
    const std::string path = "/tmp/blot-orientation-test.jpg";
    int failed = 0;
    for (int o = 1; o <= 8; o++) {
        for (bool be : {false, true}) {
            for (bool xmp : {false, true}) {
                write_tagged(path, stored(u, o), o, be, xmp);
                bool ok = upright(load_image(path, W, W));
                printf("%s orientation %d %s%s\n", ok ? "ok  " : "FAIL", o, be ? "big-endian" : "little-endian", xmp ? " +XMP" : "");
                failed += !ok;
            }
        }
    }
    remove(path.c_str());
    printf("%d of 32 failed\n", failed);
    return failed ? 1 : 0;
}
