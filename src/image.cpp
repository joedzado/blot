#include "image.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

#include <jpeglib.h>
#include <png.h>
#include <zlib.h>

#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(BLOT_NO_NEON)  // -DBLOT_NO_NEON: test the plain loops
#include <arm_neon.h>
#define BLOT_NEON 1
#endif

namespace {

struct FileCloser {
    void operator()(FILE* f) const noexcept {
        if (f) fclose(f);
    }
};
using UniqueFile = std::unique_ptr<FILE, FileCloser>;

// ---- Worker threads ---------------------------------------------------------

// How many threads a job of `work` (roughly bytes touched) is split across: the cores, at most
// four (the Pi has four). Small jobs get one: starting threads costs more than they save.
int worker_count(size_t work) {
    if (work < (size_t(1) << 18u)) return 1;
    return int(std::min(4u, std::max(1u, std::thread::hardware_concurrency())));
}

// Run f(0) .. f(n-1) at once, each on its own thread (the caller's included).
template <class F>
void run_threads(int n, F&& f) {
    std::vector<std::thread> pool;
    pool.reserve(size_t(std::max(0, n - 1)));
    for (int i = 1; i < n; i++) pool.emplace_back([&f, i] { f(i); });
    f(0);
    for (auto& t : pool) t.join();
}

// Run f(begin, end) over [0, n) split across the cores. Each call of f must write only its
// own rows, so the result is the same whatever the split.
template <class F>
void parallel_rows(int n, size_t work, F&& f) {
    const int parts = std::min(worker_count(work), n);
    if (parts <= 1) {
        f(0, n);
        return;
    }
    run_threads(parts, [&](int i) { f(int(int64_t(n) * i / parts), int(int64_t(n) * (i + 1) / parts)); });
}

// ---- EXIF orientation -------------------------------------------------------

int exif_orientation(const uint8_t* d, size_t n) {
    if (n < 14 || memcmp(d, "Exif\0\0", 6) != 0) return 1;
    d += 6;
    n -= 6;
    bool le = d[0] == 'I';
    auto u16 = [&](size_t o) -> uint16_t {
        return le ? uint16_t(uint32_t(d[o]) | (uint32_t(d[o + 1]) << 8u))
                  : uint16_t((uint32_t(d[o]) << 8u) | uint32_t(d[o + 1]));
    };
    auto u32 = [&](size_t o) -> uint32_t {
        return le ? uint32_t(u16(o)) | (uint32_t(u16(o + 2)) << 16u)
                  : (uint32_t(u16(o)) << 16u) | uint32_t(u16(o + 2));
    };
    size_t ifd = u32(4);
    if (ifd + 2 > n) return 1;
    int count = u16(ifd);
    for (int i = 0; i < count; i++) {
        size_t e = ifd + 2 + size_t(i) * 12;
        if (e + 12 > n) break;
        if (u16(e) == 0x0112) {
            int o = u16(e + 8);
            return o >= 1 && o <= 8 ? o : 1;
        }
    }
    return 1;
}

// Apply an EXIF orientation (1..8): the output pixel (x, y) is the source pixel the switch
// in at() names. A 24 MP photo is 6 million pixels even at half scale, so this is written for
// the cache: whole rows where the orientation keeps rows as rows, 64-pixel tiles where it turns
// rows into columns (a plain walk there misses the cache on every pixel). Pixels are moved as
// 4 bytes, one more than they are, wherever the extra byte is overwritten next or is in bounds.
Image orient(const Image& src, int o) {
    if (o < 2 || o > 8) return src;
    const bool swap = o >= 5;
    Image dst(swap ? src.h : src.w, swap ? src.w : src.h);
    if (dst.w == 0 || dst.h == 0) return dst;
    auto copy3 = [](uint8_t* d, const uint8_t* s) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; };
    if (!swap) {
        const bool flip_x = o == 2 || o == 3, flip_y = o == 3 || o == 4;
        parallel_rows(dst.h, dst.px.size(), [&](int ya, int yb) {
        for (int y = ya; y < yb; y++) {
            const uint8_t* s = src.at(0, flip_y ? dst.h - 1 - y : y);
            uint8_t* d = dst.at(0, y);
            if (!flip_x) {
                memcpy(d, s, size_t(dst.w) * 3);
                continue;
            }
            // First and last pixel exactly: the first reads the row's last source pixel (4 bytes
            // would pass the end of the image), the last would write into the next row.
            const uint8_t* e = s + size_t(dst.w - 1) * 3;
            copy3(d, e);
            for (int x = 1; x < dst.w - 1; x++) memcpy(d + size_t(x) * 3, e - size_t(x) * 3, 4);
            if (dst.w > 1) copy3(d + size_t(dst.w - 1) * 3, s);
        }
        });
        return dst;
    }
    // Source pixel of (x, y): column sx(y), row sy(x).
    const bool sx_down = o == 7 || o == 8;  // sx = src.w-1-y, else y
    const bool sy_down = o == 6 || o == 7;  // sy = src.h-1-x, else x
    constexpr int TILE = 64;
    const ptrdiff_t dstride = ptrdiff_t(dst.w) * 3;
    const int bands = (dst.h + TILE - 1) / TILE;  // rows in different bands never share a byte
    parallel_rows(bands, dst.px.size(), [&](int ba, int bb) {
    for (int ty = ba * TILE; ty < std::min(dst.h, bb * TILE); ty += TILE) {
        const int y1 = std::min(dst.h, ty + TILE);
        for (int tx = 0; tx < dst.w; tx += TILE) {
            const int x1 = std::min(dst.w, tx + TILE);
            for (int x = tx; x < x1; x++) {
                const int sy = sy_down ? src.h - 1 - x : x;
                // Down this output column the source walks along one row.
                const uint8_t* s = src.at(sx_down ? src.w - 1 - ty : ty, sy);
                const ptrdiff_t sstep = sx_down ? -3 : 3;
                uint8_t* d = dst.at(x, ty);
                // 4 bytes unless that would read past the source's last row or write past this
                // output row; the byte spilled into column x+1 is overwritten when it is done.
                if (sy != src.h - 1 && x != dst.w - 1) {
                    for (int y = ty; y < y1; y++, d += dstride, s += sstep) memcpy(d, s, 4);
                } else {
                    for (int y = ty; y < y1; y++, d += dstride, s += sstep) copy3(d, s);
                }
            }
        }
    }
    });
    return dst;
}

// ---- JPEG -------------------------------------------------------------------

struct JpegErr {
    jpeg_error_mgr mgr;
    jmp_buf jmp;
    char msg[JMSG_LENGTH_MAX];
};

void jpeg_fail(j_common_ptr c) {
    auto* e = reinterpret_cast<JpegErr*>(c->err);
    e->mgr.format_message(c, e->msg);
    longjmp(e->jmp, 1);
}

// Where output pixel (x, y) of an image turned by EXIF orientation `o` comes from in the source.
void source_of(int o, int sw, int sh, int x, int y, int& sx, int& sy) {
    switch (o) {
        case 2: sx = sw - 1 - x; sy = y; break;
        case 3: sx = sw - 1 - x; sy = sh - 1 - y; break;
        case 4: sx = x; sy = sh - 1 - y; break;
        case 5: sx = y; sy = x; break;
        case 6: sx = y; sy = sh - 1 - x; break;
        case 7: sx = sw - 1 - y; sy = sh - 1 - x; break;
        case 8: sx = sw - 1 - y; sy = x; break;
        default: sx = x; sy = y; break;
    }
}

// The one orientation that does what orientation `o` and then `turns` quarter turns clockwise
// do, so a photo is turned upright and to the user's rotation in a single step. Found by trying
// all eight on a 2x3 image, which no two orientations map alike.
int with_turns(int o, int turns) {
    constexpr int ORIENT[4] = {1, 6, 3, 8};
    const int t = ORIENT[((turns % 4) + 4) % 4];
    if (t == 1) return o;
    const int sw = 2, sh = 3;
    const int mw = o >= 5 ? sh : sw, mh = o >= 5 ? sw : sh;  // after `o`
    const int dw = t >= 5 ? mh : mw, dh = t >= 5 ? mw : mh;  // after the turns
    for (int c = 1; c <= 8; c++) {
        if ((c >= 5 ? sh : sw) != dw) continue;
        bool same = true;
        for (int y = 0; same && y < dh; y++)
            for (int x = 0; same && x < dw; x++) {
                int mx, my, ax, ay, bx, by;
                source_of(t, mw, mh, x, y, mx, my);
                source_of(o, sw, sh, mx, my, ax, ay);
                source_of(c, sw, sh, x, y, bx, by);
                same = ax == bx && ay == by;
            }
        if (same) return c;
    }
    return o;  // not reached: the eight orientations are closed under quarter turns
}

// Decodes straight into the upright image. Turning a decoded photo afterwards costs a second
// full-size buffer and a pass that fights the cache; here each band of rows is placed while
// it is still in the cache: as rows (reversed or not) or, when rows become columns, as a few
// pixels at the same place in every output row.
Image load_jpeg(FILE* f, int min_w, int min_h, int turns) {
    jpeg_decompress_struct c;
    JpegErr err;
    c.err = jpeg_std_error(&err.mgr);
    err.mgr.error_exit = jpeg_fail;
    Image img;
    std::vector<uint8_t> band;  // rows on their way to their place
    if (setjmp(err.jmp)) {
        jpeg_destroy_decompress(&c);
        throw std::runtime_error(std::string("jpeg: ") + err.msg);
    }
    jpeg_create_decompress(&c);
    jpeg_stdio_src(&c, f);
    jpeg_save_markers(&c, JPEG_APP0 + 1, 0xFFFF);
    jpeg_read_header(&c, TRUE);

    int o = 1;
    // APP1 also carries XMP (iPhone photos have both); only the Exif block counts.
    for (auto* m = c.marker_list; m; m = m->next) {
        if (m->marker == JPEG_APP0 + 1 && m->data_length >= 6 && memcmp(m->data, "Exif\0\0", 6) == 0) {
            o = exif_orientation(m->data, m->data_length);
            break;
        }
    }

    // Pick the largest DCT downscale that still covers the target.
    int sw = int(c.image_width), sh = int(c.image_height);
    if (o >= 5) std::swap(min_w, min_h);
    double need = std::max(double(min_w) / sw, double(min_h) / sh);
    c.scale_num = 1;
    c.scale_denom = 1;
    for (int d : {8, 4, 2})
        if (1.0 / d >= need) { c.scale_denom = d; break; }
    c.out_color_space = JCS_RGB;
    c.dct_method = JDCT_IFAST;

    jpeg_start_decompress(&c);
    o = with_turns(o, turns);
    const int dw = int(c.output_width), dh = int(c.output_height);  // as decoded
    const bool swap = o >= 5;
    img = Image(swap ? dh : dw, swap ? dw : dh);
    if (!swap) {
        const bool flip_x = o == 2 || o == 3, flip_y = o == 3 || o == 4;
        if (flip_x) band.resize(size_t(dw) * 3);
        while (c.output_scanline < c.output_height) {
            uint8_t* dst = img.at(0, flip_y ? dh - 1 - int(c.output_scanline) : int(c.output_scanline));
            JSAMPROW row = flip_x ? band.data() : dst;
            jpeg_read_scanlines(&c, &row, 1);
            if (flip_x) {
                const uint8_t* e = band.data() + size_t(dw - 1) * 3;
                for (int x = 0; x < dw; x++, e -= 3) memcpy(dst + size_t(x) * 3, e, 3);
            }
        }
    } else {
        // Source row r is output column r (or dh-1-r); output row y reads source column y (or dw-1-y).
        const bool sx_down = o == 7 || o == 8, sy_down = o == 6 || o == 7;
        constexpr int BAND = 16;
        const size_t rowbytes = size_t(dw) * 3;
        band.resize(rowbytes * BAND);
        while (c.output_scanline < c.output_height) {
            const int r0 = int(c.output_scanline);
            int n = 0;
            while (n < BAND && c.output_scanline < c.output_height) {
                JSAMPROW row = band.data() + rowbytes * size_t(n);
                n += int(jpeg_read_scanlines(&c, &row, 1));
            }
            // The band fills n neighbouring pixels of every output row.
            const int x0 = sy_down ? dh - r0 - n : r0;
            const uint8_t* first = band.data() + (sy_down ? rowbytes * size_t(n - 1) : 0);
            const ptrdiff_t step = sy_down ? -ptrdiff_t(rowbytes) : ptrdiff_t(rowbytes);
            for (int y = 0; y < img.h; y++) {
                const uint8_t* s = first + size_t(sx_down ? dw - 1 - y : y) * 3;
                uint8_t* d = img.at(x0, y);
                for (int i = 0; i < n; i++, d += 3, s += step) memcpy(d, s, 3);
            }
        }
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    return img;
}

// ---- PNG --------------------------------------------------------------------

Image load_png(const std::string& path) {
    png_image p{};
    p.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&p, path.c_str())) throw std::runtime_error(std::string("png: ") + p.message);
    p.format = PNG_FORMAT_RGB;
    Image img(int(p.width), int(p.height));
    png_color white{255, 255, 255};  // transparent areas become white
    if (!png_image_finish_read(&p, &white, img.px.data(), 0, nullptr)) throw std::runtime_error(std::string("png: ") + p.message);
    return img;
}

// ---- Resampling (separable triangle filter, widened when shrinking) ---------

struct Taps {
    std::vector<int> start, count;
    std::vector<float> w;
    int stride = 0;
};

Taps make_taps(int in, int out) {
    Taps t;
    double scale = double(in) / out, f = std::max(1.0, scale), support = f;
    t.stride = int(std::ceil(support)) * 2 + 1;
    t.start.resize(out);
    t.count.resize(out);
    t.w.assign(size_t(out) * t.stride, 0.f);
    for (int i = 0; i < out; i++) {
        double center = (i + 0.5) * scale;
        int lo = std::max(0, int(std::floor(center - support + 0.5)));
        int hi = std::min(in, int(std::floor(center + support + 0.5)));
        hi = std::min(hi, lo + t.stride);
        double sum = 0;
        float* w = &t.w[size_t(i) * t.stride];
        for (int j = lo; j < hi; j++) sum += w[j - lo] = float(std::max(0.0, 1.0 - std::abs((j + 0.5 - center) / f)));
        if (sum > 0)
            for (int j = 0; j < hi - lo; j++) w[j] = float(w[j] / sum);
        t.start[i] = lo;
        t.count[i] = hi - lo;
    }
    return t;
}

inline uint8_t clamp8(float v) { return uint8_t(std::min(255.f, std::max(0.f, v + 0.5f))); }

}  // namespace

Image rotate90(const Image& src, int turns) {
    // A quarter turn clockwise is EXIF orientation 6, a half turn 3, three quarters 8.
    constexpr int ORIENT[4] = {1, 6, 3, 8};
    return orient(src, ORIENT[((turns % 4) + 4) % 4]);
}

Image rotate90(Image&& src, int turns) {
    if (((turns % 4) + 4) % 4 == 0) return std::move(src);  // no copy of a photo that isn't turned
    return rotate90(static_cast<const Image&>(src), turns);
}

namespace {

// The two inner loops of resampling. Each output byte is the same sum, in the same order,
// whichever version runs: the NEON ones do one pixel (or 16 bytes) per step instead of one channel.
// Every step is a fused multiply-add, spelled out with std::fma in the plain loops: left as
// `r += p * k` the compiler fuses it in some builds and not others, and a pixel on a rounding
// edge then differs by one.

// One row, horizontally: output pixels ox..ox+n of the row resampled with `t`, from the RGB row
// `in`, of which only pixels first..last are read. `scratch` is the caller's, reused row to row.
void resample_row(const uint8_t* in, const Taps& t, int ox, int n, int first, int last, uint8_t* out,
                  std::vector<float>& scratch) {
    int x = 0;
#ifdef BLOT_NEON
    // Each source pixel feeds several output pixels, so the row is turned into floats once
    // (four per pixel: r, g, b, 0) and every tap is then one load and one multiply-add.
    const int span = last - first + 1;
    // Zeros past the end: the four-pixel loop below reads up to a window's width beyond a
    // pixel's own taps, with weight 0.
    scratch.resize(size_t(span + t.stride + 1) * 4);
    float* f = scratch.data();
    const uint8_t* s = in + size_t(first) * 3;
    int i = 0;
    const float32x4_t zero = vdupq_n_f32(0.f);
    for (; i + 16 <= span; i += 16, s += 48) {
        const uint8x16x3_t px = vld3q_u8(s);
        for (int half = 0; half < 2; half++) {
            const uint16x8_t r = vmovl_u8(half ? vget_high_u8(px.val[0]) : vget_low_u8(px.val[0]));
            const uint16x8_t g = vmovl_u8(half ? vget_high_u8(px.val[1]) : vget_low_u8(px.val[1]));
            const uint16x8_t b = vmovl_u8(half ? vget_high_u8(px.val[2]) : vget_low_u8(px.val[2]));
            float32x4x4_t lo, hi;
            lo.val[0] = vcvtq_f32_u32(vmovl_u16(vget_low_u16(r)));
            lo.val[1] = vcvtq_f32_u32(vmovl_u16(vget_low_u16(g)));
            lo.val[2] = vcvtq_f32_u32(vmovl_u16(vget_low_u16(b)));
            lo.val[3] = zero;
            hi.val[0] = vcvtq_f32_u32(vmovl_u16(vget_high_u16(r)));
            hi.val[1] = vcvtq_f32_u32(vmovl_u16(vget_high_u16(g)));
            hi.val[2] = vcvtq_f32_u32(vmovl_u16(vget_high_u16(b)));
            hi.val[3] = zero;
            vst4q_f32(f + size_t(i + half * 8) * 4, lo);
            vst4q_f32(f + size_t(i + half * 8 + 4) * 4, hi);
        }
    }
    for (; i < span; i++, s += 3) {
        f[size_t(i) * 4] = float(s[0]);
        f[size_t(i) * 4 + 1] = float(s[1]);
        f[size_t(i) * 4 + 2] = float(s[2]);
        f[size_t(i) * 4 + 3] = 0.f;
    }
    const float32x4_t half = vdupq_n_f32(0.5f), top = vdupq_n_f32(255.f);
    // Four output pixels at a time. The Pi's cores run instructions strictly in order, so one
    // pixel's chain of multiply-adds leaves them waiting; four chains side by side do not.
    // A pixel with fewer taps than its neighbours adds weight-0 terms, which change nothing.
    // The 16 bytes stored hold 12 of pixels; the rest is overwritten by the next store, so
    // this stops while 16 bytes still fit in the row.
    static const uint8_t PACK[16] = {0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, 255, 255, 255, 255};
    const uint8x16_t pack = vld1q_u8(PACK);
    for (; x + 6 <= n; x += 4) {
        const int* cnt = &t.count[ox + x];
        const int taps = std::max(std::max(cnt[0], cnt[1]), std::max(cnt[2], cnt[3]));
        const float* k0 = &t.w[size_t(ox + x) * t.stride];
        const float *k1 = k0 + t.stride, *k2 = k1 + t.stride, *k3 = k2 + t.stride;
        const float* p0 = f + size_t(t.start[ox + x] - first) * 4;
        const float* p1 = f + size_t(t.start[ox + x + 1] - first) * 4;
        const float* p2 = f + size_t(t.start[ox + x + 2] - first) * 4;
        const float* p3 = f + size_t(t.start[ox + x + 3] - first) * 4;
        float32x4_t a0 = zero, a1 = zero, a2 = zero, a3 = zero;
        for (int j = 0; j < taps; j++) {
            a0 = vfmaq_n_f32(a0, vld1q_f32(p0 + size_t(j) * 4), k0[j]);
            a1 = vfmaq_n_f32(a1, vld1q_f32(p1 + size_t(j) * 4), k1[j]);
            a2 = vfmaq_n_f32(a2, vld1q_f32(p2 + size_t(j) * 4), k2[j]);
            a3 = vfmaq_n_f32(a3, vld1q_f32(p3 + size_t(j) * 4), k3[j]);
        }
        auto fin = [&](float32x4_t a) { return vmovn_u32(vcvtq_u32_f32(vminq_f32(top, vmaxq_f32(zero, vaddq_f32(a, half))))); };
        const uint8x16_t rgbx = vcombine_u8(vmovn_u16(vcombine_u16(fin(a0), fin(a1))), vmovn_u16(vcombine_u16(fin(a2), fin(a3))));
        vst1q_u8(out + size_t(x) * 3, vqtbl1q_u8(rgbx, pack));
    }
    for (; x < n; x++) {
        const int count = t.count[ox + x];
        const float* k = &t.w[size_t(ox + x) * t.stride];
        const float* p = f + size_t(t.start[ox + x] - first) * 4;
        float32x4_t acc = zero;
        for (int j = 0; j < count; j++) acc = vfmaq_n_f32(acc, vld1q_f32(p + size_t(j) * 4), k[j]);
        const uint32x4_t v = vcvtq_u32_f32(vminq_f32(top, vmaxq_f32(zero, vaddq_f32(acc, half))));
        const uint8x8_t b = vmovn_u16(vcombine_u16(vmovn_u32(v), vmovn_u32(v)));
        out[size_t(x) * 3] = vget_lane_u8(b, 0);
        out[size_t(x) * 3 + 1] = vget_lane_u8(b, 1);
        out[size_t(x) * 3 + 2] = vget_lane_u8(b, 2);
    }
#else
    (void)first; (void)last; (void)scratch;
#endif
    for (; x < n; x++) {
        const float* k = &t.w[size_t(ox + x) * t.stride];
        float r = 0, g = 0, b = 0;
        for (int j = 0; j < t.count[ox + x]; j++) {
            const uint8_t* p = in + size_t(t.start[ox + x] + j) * 3;
            r = std::fma(float(p[0]), k[j], r); g = std::fma(float(p[1]), k[j], g); b = std::fma(float(p[2]), k[j], b);
        }
        out[size_t(x) * 3] = clamp8(r); out[size_t(x) * 3 + 1] = clamp8(g); out[size_t(x) * 3 + 2] = clamp8(b);
    }
}

// Vertically: out[i] = sum over j of rows[j][i] * k[j], for `len` bytes.
void blend_rows(const uint8_t* const* rows, const float* k, int count, size_t len, uint8_t* out) {
    size_t i = 0;
#ifdef BLOT_NEON
    const float32x4_t half = vdupq_n_f32(0.5f), zero = vdupq_n_f32(0.f), top = vdupq_n_f32(255.f);
    for (; i + 16 <= len; i += 16) {
        float32x4_t a0 = zero, a1 = zero, a2 = zero, a3 = zero;
        for (int j = 0; j < count; j++) {
            const uint8x16_t b = vld1q_u8(rows[j] + i);
            const uint16x8_t lo = vmovl_u8(vget_low_u8(b)), hi = vmovl_u8(vget_high_u8(b));
            a0 = vfmaq_n_f32(a0, vcvtq_f32_u32(vmovl_u16(vget_low_u16(lo))), k[j]);
            a1 = vfmaq_n_f32(a1, vcvtq_f32_u32(vmovl_u16(vget_high_u16(lo))), k[j]);
            a2 = vfmaq_n_f32(a2, vcvtq_f32_u32(vmovl_u16(vget_low_u16(hi))), k[j]);
            a3 = vfmaq_n_f32(a3, vcvtq_f32_u32(vmovl_u16(vget_high_u16(hi))), k[j]);
        }
        auto fin = [&](float32x4_t a) { return vmovn_u32(vcvtq_u32_f32(vminq_f32(top, vmaxq_f32(zero, vaddq_f32(a, half))))); };
        vst1q_u8(out + i, vcombine_u8(vmovn_u16(vcombine_u16(fin(a0), fin(a1))), vmovn_u16(vcombine_u16(fin(a2), fin(a3)))));
    }
#endif
    for (; i < len; i++) {
        float v = 0;
        for (int j = 0; j < count; j++) v = std::fma(float(rows[j][i]), k[j], v);
        out[i] = clamp8(v);
    }
}

// The w x h window at (ox, oy) of `src` resampled to rw x rh: the same pixels as resizing
// the whole image and cropping, without computing the rows and columns that would be cut.
Image resize_window(const Image& src, int rw, int rh, int ox, int oy, int w, int h) {
    Taps tx = make_taps(src.w, rw), ty = make_taps(src.h, rh);
    // Source rows the window's rows read.
    int y0 = src.h, y1 = 0;
    for (int y = oy; y < oy + h; y++) {
        y0 = std::min(y0, ty.start[y]);
        y1 = std::max(y1, ty.start[y] + ty.count[y]);
    }
    Image tmp(w, std::max(0, y1 - y0)), dst(w, h);
    // Source columns the window's columns read.
    int x0 = src.w, x1 = 0;
    for (int x = ox; x < ox + w; x++) {
        x0 = std::min(x0, tx.start[x]);
        x1 = std::max(x1, tx.start[x] + tx.count[x]);
    }
    if (x1 <= x0) x0 = 0, x1 = 1;
    parallel_rows(y1 - y0, size_t(y1 - y0) * w * 3, [&](int a, int b) {
        std::vector<float> scratch;
        for (int y = y0 + a; y < y0 + b; y++) resample_row(src.at(0, y), tx, ox, w, x0, x1 - 1, tmp.at(0, y - y0), scratch);
    });
    parallel_rows(h, size_t(h) * w * 3, [&](int a, int b) {
        std::vector<const uint8_t*> rows;
        for (int y = a; y < b; y++) {
            const int start = ty.start[oy + y] - y0, count = ty.count[oy + y];
            rows.clear();
            for (int j = 0; j < count; j++) rows.push_back(tmp.at(0, start + j));
            blend_rows(rows.data(), &ty.w[size_t(oy + y) * ty.stride], count, size_t(w) * 3, dst.at(0, y));
        }
    });
    return dst;
}

// The bw x bh window at (bx, by) of fill_crop(src, w, h).
Image fill_window(const Image& src, int w, int h, int bx, int by, int bw, int bh) {
    double s = std::max(double(w) / src.w, double(h) / src.h);
    int rw = std::max(w, int(std::ceil(src.w * s))), rh = std::max(h, int(std::ceil(src.h * s)));
    return resize_window(src, rw, rh, (rw - w) / 2 + bx, (rh - h) / 2 + by, bw, bh);
}

}  // namespace

Image resize(const Image& src, int w, int h) {
    if (src.w == w && src.h == h) return src;
    return resize_window(src, w, h, 0, 0, w, h);
}

namespace {

// A (2R+1)-wide box blur along rows, then along columns, edges clamped: each output is the sum
// of the window divided by its width, rounded down. Both passes slide the window: add the
// pixel entering, subtract the one leaving.
constexpr int BLUR_R = 8, BLUR_D = 2 * BLUR_R + 1;

void box_blur(Image& img) {
    const int w = img.w, h = img.h;
    if (w <= 0 || h <= 0) return;
    const size_t rowbytes = size_t(w) * 3;
    // Along rows, in place: the row is copied out with its ends repeated, so the window never
    // needs to check for the edge.
    parallel_rows(h, img.px.size(), [&](int a, int b) {
        std::vector<uint8_t> line(size_t(w + BLUR_D) * 3);
        for (int y = a; y < b; y++) {
            uint8_t* row = img.at(0, y);
            for (int i = 0; i < BLUR_R; i++) memcpy(&line[size_t(i) * 3], row, 3);
            memcpy(&line[size_t(BLUR_R) * 3], row, rowbytes);
            for (int i = 0; i <= BLUR_R; i++) memcpy(&line[size_t(BLUR_R + w + i) * 3], row + rowbytes - 3, 3);
            unsigned sum[3] = {0, 0, 0};
            for (int i = 0; i < BLUR_D; i++)
                for (int c = 0; c < 3; c++) sum[c] += line[size_t(i) * 3 + c];
            const uint8_t* leave = line.data();
            const uint8_t* enter = line.data() + size_t(BLUR_D) * 3;
            for (int x = 0; x < w; x++, leave += 3, enter += 3) {
                for (int c = 0; c < 3; c++) {
                    row[x * 3 + c] = uint8_t(sum[c] / BLUR_D);
                    sum[c] += unsigned(enter[c]) - unsigned(leave[c]);
                }
            }
        }
    });
    // Along columns, a whole row at a time: one running sum per column, into a second image
    // (the rows leaving the window must still be the unblurred ones).
    Image out(w, h);
    parallel_rows(h, img.px.size(), [&](int a, int b) {
        std::vector<uint16_t> sum(rowbytes, 0);
        auto row_at = [&](int y) { return img.at(0, std::clamp(y, 0, h - 1)); };
        for (int i = a - BLUR_R; i <= a + BLUR_R; i++) {
            const uint8_t* r = row_at(i);
            for (size_t k = 0; k < rowbytes; k++) sum[k] = uint16_t(sum[k] + r[k]);
        }
        for (int y = a; y < b; y++) {
            uint8_t* o = out.at(0, y);
            const uint8_t* enter = row_at(y + BLUR_R + 1);
            const uint8_t* leave = row_at(y - BLUR_R);
            for (size_t k = 0; k < rowbytes; k++) {
                o[k] = uint8_t(sum[k] / BLUR_D);
                sum[k] = uint16_t(sum[k] + enter[k] - leave[k]);
            }
        }
    });
    img = std::move(out);
}

}  // namespace

Image load_image(const std::string& path, int min_w, int min_h, int turns) {
    UniqueFile f(fopen(path.c_str(), "rb"));
    if (!f) throw std::runtime_error("cannot open " + path);
    uint8_t magic[2] = {};
    size_t got = fread(magic, 1, 2, f.get());
    if (fseek(f.get(), 0, SEEK_SET) != 0) throw std::runtime_error("cannot seek " + path);
    if (got == 2 && magic[0] == 0xFF && magic[1] == 0xD8) {
        return load_jpeg(f.get(), min_w, min_h, turns);
    }
    f.reset();
    return rotate90(load_png(path), turns);
}

Image fill_crop(const Image& src, int w, int h) { return fill_window(src, w, h, 0, 0, w, h); }

Image fit_blur(const Image& src, int w, int h) {
    double s = std::min(double(w) / src.w, double(h) / src.h);
    int cw = std::min(w, int(std::lround(src.w * s))), ch = std::min(h, int(std::lround(src.h * s)));
    Image fg = resize(src, cw, ch);
    if (cw == w && ch == h) return fg;
    // The blurred fill only shows in the bars beside (or above and below) the photo, so only
    // those are made: each bar's window of the fill, widened by the blur radius on the side the
    // photo covers so the blur reads the same pixels it would in the whole image.
    constexpr int R = BLUR_R;
    Image out(w, h);
    int ox = (w - cw) / 2, oy = (h - ch) / 2;
    auto bar = [&](int bx, int by, int bw, int bh, int vx, int vy, int vw, int vh) {
        if (vw <= 0 || vh <= 0) return;
        Image b = fill_window(src, w, h, bx, by, bw, bh);
        box_blur(b);
        for (int y = 0; y < vh; y++) memcpy(out.at(vx, vy + y), b.at(vx - bx, vy - by + y), size_t(vw) * 3);
    };
    if (cw < w) {  // bars left and right, full height
        int l1 = std::min(w, ox + R), r0 = std::max(0, ox + cw - R);
        bar(0, 0, l1, h, 0, 0, ox, h);
        bar(r0, 0, w - r0, h, ox + cw, 0, w - ox - cw, h);
    } else {  // bars above and below, full width
        int t1 = std::min(h, oy + R), b0 = std::max(0, oy + ch - R);
        bar(0, 0, w, t1, 0, 0, w, oy);
        bar(0, b0, w, h - b0, 0, oy + ch, w, h - oy - ch);
    }
    for (int y = 0; y < ch; y++) memcpy(out.at(ox, oy + y), fg.at(0, y), size_t(cw) * 3);
    return out;
}

namespace {

// Pimoroni's palettes: what the panel really shows vs. the pure colours.
const int SATURATED[6][3] = {{0, 0, 0}, {161, 164, 165}, {208, 190, 71}, {156, 72, 75}, {61, 59, 94}, {58, 91, 70}};
const int DESATURATED[6][3] = {{0, 0, 0}, {255, 255, 255}, {255, 255, 0}, {255, 0, 0}, {0, 0, 255}, {0, 255, 0}};

void blend_palette(float s, int out[6][3]) {
    for (int i = 0; i < 6; i++)
        for (int c = 0; c < 3; c++)
            out[i][c] = int(float(SATURATED[i][c]) * s + float(DESATURATED[i][c]) * (1.f - s));
}

}  // namespace

namespace {

// Dithering one row. The error a pixel leaves goes 7/16 to the pixel on its right and 3, 5 and
// 1 sixteenths to the three below. Nothing is added to memory piece by piece: the share for
// the right-hand pixel stays in a register (`carry`), and a cell of the row below is written
// once, when its three shares are known (1 from two pixels back, 5 from the last, 3 from this).
// Cells are four int16 (r, g, b, 0) in 16ths; a cell is at most 255 times (7+1+5+3).
struct DitherState {
    int16_t carry[4] = {}, prev1[4] = {}, prev2[4] = {};  // 7x this error; the last error; the one before
};

struct DitherPalette {
    int16_t rgb[8][4] = {};       // colour i as r, g, b, 0
    int16_t chan[3][8] = {};      // channel c of colours 0..7; 6 and 7 are unreachable fillers
};

// Pixels x0..x1 of a row: `row` is its RGB, `cur` the cells owed to it (cell x+1 for pixel x),
// `nxt` the cells it writes for the row below (cell x when pixel x is done).
void dither_span(const uint8_t* row, const int16_t* cur, int16_t* nxt, uint8_t* out, int x0, int x1,
                 DitherState& st, const DitherPalette& pal) {
#ifdef BLOT_NEON
    const int16x4_t r_lo = vld1_s16(pal.chan[0]), r_hi = vld1_s16(pal.chan[0] + 4);
    const int16x4_t g_lo = vld1_s16(pal.chan[1]), g_hi = vld1_s16(pal.chan[1] + 4);
    const int16x4_t b_lo = vld1_s16(pal.chan[2]), b_hi = vld1_s16(pal.chan[2] + 4);
    static const uint32_t NUM[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    const uint32x4_t num_lo = vld1q_u32(NUM), num_hi = vld1q_u32(NUM + 4);
    const int16x4_t zero = vdup_n_s16(0), top = vdup_n_s16(255), fifteen = vdup_n_s16(15);
    int16x4_t carry = vld1_s16(st.carry), prev1 = vld1_s16(st.prev1), prev2 = vld1_s16(st.prev2);
    for (int x = x0; x < x1; x++) {
        uint32_t px = 0;
        memcpy(&px, row + size_t(x) * 3, 3);
        const int16x4_t p = vreinterpret_s16_u16(vget_low_u16(vmovl_u8(vcreate_u8(px))));
        const int16x4_t e = vadd_s16(vld1_s16(cur + size_t(x + 1) * 4), carry);
        // e / 16, rounding toward zero as integer division does.
        const int16x4_t q = vshr_n_s16(vadd_s16(e, vand_s16(vshr_n_s16(e, 15), fifteen)), 4);
        const int16x4_t v = vmin_s16(vmax_s16(vadd_s16(p, q), zero), top);
        // Squared distance to all colours at once; the nearest, lowest number first on a tie,
        // is the smallest of (distance << 3 | number).
        const int16x4_t vr = vdup_lane_s16(v, 0), vg = vdup_lane_s16(v, 1), vb = vdup_lane_s16(v, 2);
        const int16x4_t dr0 = vsub_s16(vr, r_lo), dg0 = vsub_s16(vg, g_lo), db0 = vsub_s16(vb, b_lo);
        const int16x4_t dr1 = vsub_s16(vr, r_hi), dg1 = vsub_s16(vg, g_hi), db1 = vsub_s16(vb, b_hi);
        const int32x4_t d0 = vmlal_s16(vmlal_s16(vmull_s16(dr0, dr0), dg0, dg0), db0, db0);
        const int32x4_t d1 = vmlal_s16(vmlal_s16(vmull_s16(dr1, dr1), dg1, dg1), db1, db1);
        const uint32x4_t key0 = vorrq_u32(vshlq_n_u32(vreinterpretq_u32_s32(d0), 3), num_lo);
        const uint32x4_t key1 = vorrq_u32(vshlq_n_u32(vreinterpretq_u32_s32(d1), 3), num_hi);
        const unsigned best = vminvq_u32(vminq_u32(key0, key1)) & 7u;
        out[x] = uint8_t(best);
        const int16x4_t err = vsub_s16(v, vld1_s16(pal.rgb[best]));
        // The cell below: 1x the error two back, 5x the last, 3x this one.
        const int16x4_t five = vadd_s16(vshl_n_s16(prev1, 2), prev1), three = vadd_s16(vshl_n_s16(err, 1), err);
        vst1_s16(nxt + size_t(x) * 4, vadd_s16(vadd_s16(prev2, five), three));
        carry = vsub_s16(vshl_n_s16(err, 3), err);
        prev2 = prev1;
        prev1 = err;
    }
    vst1_s16(st.carry, carry);
    vst1_s16(st.prev1, prev1);
    vst1_s16(st.prev2, prev2);
#else
    for (int x = x0; x < x1; x++) {
        const uint8_t* p = row + size_t(x) * 3;
        const int16_t* e = cur + size_t(x + 1) * 4;
        int v[3];
        for (int c = 0; c < 3; c++) v[c] = std::clamp(p[c] + (e[c] + st.carry[c]) / 16, 0, 255);
        int best = 0, bd = INT32_MAX;
        for (int i = 0; i < 6; i++) {
            int dr = v[0] - pal.rgb[i][0], dg = v[1] - pal.rgb[i][1], db = v[2] - pal.rgb[i][2];
            int d = dr * dr + dg * dg + db * db;
            if (d < bd) { bd = d; best = i; }
        }
        out[x] = uint8_t(best);
        int16_t* n = nxt + size_t(x) * 4;
        for (int c = 0; c < 3; c++) {
            const int err = v[c] - pal.rgb[best][c];
            n[c] = int16_t(st.prev2[c] + 5 * st.prev1[c] + 3 * err);
            st.carry[c] = int16_t(7 * err);
            st.prev2[c] = st.prev1[c];
            st.prev1[c] = int16_t(err);
        }
        n[3] = 0;
    }
#endif
}

}  // namespace

// A row can be dithered while the row above is still going, as long as it stays behind it: a
// pixel needs the cell the row above writes when it has passed that pixel. Each thread takes
// every Nth row and follows the row above it. Every pixel still sees exactly the errors it
// would in one pass from the top, so the picture is the same for any thread count.
std::vector<uint8_t> dither(const Image& img, float saturation) {
    int colours[6][3];
    blend_palette(saturation, colours);
    DitherPalette pal;
    for (int i = 0; i < 8; i++)
        for (int c = 0; c < 3; c++) {
            // Fillers sit far outside 0..255, so they are never the nearest.
            const int16_t value = i < 6 ? int16_t(colours[i][c]) : int16_t(4000);
            pal.chan[c][i] = value;
            if (i < 6) pal.rgb[i][c] = value;
        }
    const int w = img.w, h = img.h;
    std::vector<uint8_t> idx(size_t(w) * h);
    if (w <= 0 || h <= 0) return idx;
    // Cells owed to each row: a row per image row and one below the last, a cell of padding at
    // each end. Row y+1's cells are all written by row y before they are read, so only the
    // first row needs clearing.
    const size_t stride = size_t(w + 2) * 4;
    std::unique_ptr<int16_t[]> owed(new int16_t[stride * (size_t(h) + 1)]);
    std::fill_n(owed.get(), stride, int16_t(0));
    std::unique_ptr<std::atomic<int>[]> done(new std::atomic<int>[size_t(h)]);  // pixels finished, per row
    for (int y = 0; y < h; y++) done[y].store(0, std::memory_order_relaxed);
    const int threads = std::min(worker_count(idx.size()), h);
    constexpr int CHUNK = 64;
    run_threads(threads, [&](int t) {
        for (int y = t; y < h; y += threads) {
            const int16_t* cur = owed.get() + stride * size_t(y);
            int16_t* nxt = owed.get() + stride * size_t(y + 1);
            const uint8_t* row = img.at(0, y);
            uint8_t* out = &idx[size_t(y) * w];
            DitherState st;
            for (int x0 = 0; x0 < w; x0 += CHUNK) {
                const int x1 = std::min(w, x0 + CHUNK);
                if (y > 0) {
                    // Pixel x reads cell x+1, written when the row above finishes pixel x+1
                    // (the last cell: when it finishes the row).
                    const int need = std::min(w, x1 + 1);
                    while (done[y - 1].load(std::memory_order_acquire) < need) std::this_thread::yield();
                }
                dither_span(row, cur, nxt, out, x0, x1, st, pal);
                if (x1 == w) {  // the cell past the last pixel gets its two shares
                    for (int c = 0; c < 3; c++) nxt[size_t(w) * 4 + c] = int16_t(st.prev2[c] + 5 * st.prev1[c]);
                    nxt[size_t(w) * 4 + 3] = 0;
                }
                done[y].store(x1, std::memory_order_release);
            }
        }
    });
    return idx;
}

namespace {

void png_chunk(FILE* f, const char* type, const uint8_t* data, size_t n) {
    uLong sum = crc32(0, reinterpret_cast<const Bytef*>(type), 4);
    if (n) sum = crc32(sum, data, uInt(n));  // zlib answers 0 for a null buffer, which is not the sum
    const uint32_t crc = uint32_t(sum);
    const uint8_t head[8] = {uint8_t(n >> 24u), uint8_t(n >> 16u), uint8_t(n >> 8u), uint8_t(n),
                             uint8_t(type[0]), uint8_t(type[1]), uint8_t(type[2]), uint8_t(type[3])};
    const uint8_t tail[4] = {uint8_t(crc >> 24u), uint8_t(crc >> 16u), uint8_t(crc >> 8u), uint8_t(crc)};
    fwrite(head, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    fwrite(tail, 1, 4, f);
}

}  // namespace

// The six colours go out as a 4-bit palette PNG, written here and not by libpng: a sixth of the
// bytes of RGB, and the compressing (most of the time) is done as four pieces at once.
// Dither noise has no repeats worth searching for, so the pieces are run-length and Huffman
// coded only (Z_RLE): smaller than zlib's fast level and twice as quick.
void write_preview(const std::string& path, const std::vector<uint8_t>& idx, int w, int h, float saturation) {
    int pal[6][3];
    blend_palette(saturation, pal);
    uint8_t plte[6 * 3];
    for (int i = 0; i < 6; i++)
        for (int c = 0; c < 3; c++) plte[i * 3 + c] = uint8_t(pal[i][c]);

    // Scanlines: a filter byte (0: none), then two pixels a byte, left pixel in the high half.
    const size_t stride = 1 + (size_t(w) + 1) / 2;
    std::vector<uint8_t> raw(stride * h);
    parallel_rows(h, raw.size(), [&](int a, int b) {
        for (int y = a; y < b; y++) {
            const uint8_t* in = &idx[size_t(y) * w];
            uint8_t* out = &raw[size_t(y) * stride + 1];
            for (int x = 0; x + 1 < w; x += 2) *out++ = uint8_t((uint32_t(in[x]) << 4u) | uint32_t(in[x + 1]));
            if (w % 2) *out = uint8_t(uint32_t(in[w - 1]) << 4u);
        }
    });

    // One zlib stream made of PARTS raw deflate pieces, each ending on a byte boundary (a full
    // flush) so they can be joined. Always the same pieces, however many cores do them.
    constexpr int PARTS = 4;
    std::vector<uint8_t> part[PARTS];
    bool ok[PARTS] = {};
    parallel_rows(PARTS, raw.size(), [&](int a, int b) {
        for (int i = a; i < b; i++) {
            const size_t lo = raw.size() * i / PARTS, hi = raw.size() * (i + 1) / PARTS;
            z_stream z{};
            if (deflateInit2(&z, 1, Z_DEFLATED, -15, 8, Z_RLE) != Z_OK) continue;
            part[i].resize(deflateBound(&z, uLong(hi - lo)) + 64);
            z.next_in = raw.data() + lo;
            z.avail_in = uInt(hi - lo);
            z.next_out = part[i].data();
            z.avail_out = uInt(part[i].size());
            const bool last = i == PARTS - 1;
            const int r = deflate(&z, last ? Z_FINISH : Z_FULL_FLUSH);
            ok[i] = (last ? r == Z_STREAM_END : r == Z_OK) && z.avail_in == 0 && z.avail_out > 0;
            part[i].resize(z.total_out);
            deflateEnd(&z);
        }
    });
    std::vector<uint8_t> idat = {0x78, 0x01};  // zlib header: deflate, 32K window, fastest
    for (int i = 0; i < PARTS; i++) {
        if (!ok[i]) throw std::runtime_error("png write: compression failed");
        idat.insert(idat.end(), part[i].begin(), part[i].end());
    }
    const uint32_t sum = uint32_t(adler32(adler32(0, nullptr, 0), raw.data(), uInt(raw.size())));
    for (unsigned shift = 24; ; shift -= 8) {
        idat.push_back(uint8_t(sum >> shift));
        if (shift == 0) break;
    }

    UniqueFile f(fopen(path.c_str(), "wb"));
    if (!f) throw std::runtime_error("cannot write " + path);
    const uint32_t uw = uint32_t(w), uh = uint32_t(h);
    const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const uint8_t ihdr[13] = {uint8_t(uw >> 24u), uint8_t(uw >> 16u), uint8_t(uw >> 8u), uint8_t(uw),
                              uint8_t(uh >> 24u), uint8_t(uh >> 16u), uint8_t(uh >> 8u), uint8_t(uh),
                              4, 3, 0, 0, 0};  // 4 bits, palette, deflate, no filter set, not interlaced
    fwrite(sig, 1, 8, f.get());
    png_chunk(f.get(), "IHDR", ihdr, sizeof ihdr);
    png_chunk(f.get(), "PLTE", plte, sizeof plte);
    png_chunk(f.get(), "IDAT", idat.data(), idat.size());
    png_chunk(f.get(), "IEND", nullptr, 0);
    const bool failed = ferror(f.get()) != 0;
    if (fclose(f.release()) != 0 || failed) throw std::runtime_error("cannot write " + path);
}

bool read_preview(const std::string& path, int w, int h, std::vector<uint8_t>& idx) {
    UniqueFile f(fopen(path.c_str(), "rb"));
    if (!f) return false;
    std::vector<uint8_t> file;
    uint8_t buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f.get())) > 0;) {
        file.insert(file.end(), buf, buf + n);
        if (file.size() > (size_t(64) << 20u)) break;  // nothing write_preview makes is this big
    }
    f.reset();
    static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (w <= 0 || h <= 0 || file.size() < 8 + 25 || memcmp(file.data(), SIG, 8) != 0) return false;
    auto be32 = [&](size_t at) {
        return (uint32_t(file[at]) << 24u) | (uint32_t(file[at + 1]) << 16u) | (uint32_t(file[at + 2]) << 8u) |
               uint32_t(file[at + 3]);
    };
    // Chunks: length, type, data, CRC. The CRC is checked, so a torn file is a miss, not a picture.
    std::vector<uint8_t> packed;
    bool header = false, ended = false;
    for (size_t at = 8; at + 12 <= file.size() && !ended;) {
        const size_t n = be32(at);
        if (n > file.size() - at - 12) return false;
        const uint8_t* type = &file[at + 4];
        const uint8_t* data = type + 4;
        uLong sum = crc32(0, type, 4);
        if (n) sum = crc32(sum, data, uInt(n));
        if (uint32_t(sum) != be32(at + 8 + n)) return false;
        if (memcmp(type, "IHDR", 4) == 0) {
            static const uint8_t KIND[5] = {4, 3, 0, 0, 0};  // as write_preview writes it
            if (n != 13 || be32(at + 8) != uint32_t(w) || be32(at + 12) != uint32_t(h) || memcmp(data + 8, KIND, 5) != 0) return false;
            header = true;
        } else if (memcmp(type, "IDAT", 4) == 0) {
            packed.insert(packed.end(), data, data + n);
        } else if (memcmp(type, "IEND", 4) == 0) {
            ended = true;
        }
        at += 12 + n;
    }
    if (!header || !ended) return false;
    const size_t stride = 1 + (size_t(w) + 1) / 2;
    std::vector<uint8_t> raw(stride * h);
    uLongf got = uLongf(raw.size());
    if (uncompress(raw.data(), &got, packed.data(), uLong(packed.size())) != Z_OK || got != raw.size()) return false;
    idx.resize(size_t(w) * h);
    for (int y = 0; y < h; y++) {
        const uint8_t* in = &raw[size_t(y) * stride];
        if (*in++ != 0) return false;  // only unfiltered rows are written
        uint8_t* out = &idx[size_t(y) * w];
        for (int x = 0; x < w; x++) {
            const uint8_t v = x % 2 ? uint8_t(in[x / 2] & 15u) : uint8_t(uint32_t(in[x / 2]) >> 4u);
            if (v > 5) return false;
            out[x] = v;
        }
    }
    return true;
}

void write_jpeg(const std::string& path, const Image& img, int quality) {
    UniqueFile f(fopen(path.c_str(), "wb"));
    if (!f) throw std::runtime_error("cannot write " + path);
    jpeg_compress_struct c;
    JpegErr err;
    c.err = jpeg_std_error(&err.mgr);
    err.mgr.error_exit = jpeg_fail;
    if (setjmp(err.jmp)) {
        jpeg_destroy_compress(&c);
        throw std::runtime_error(std::string("jpeg: ") + err.msg);
    }
    jpeg_create_compress(&c);
    jpeg_stdio_dest(&c, f.get());
    c.image_width = img.w;
    c.image_height = img.h;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, quality, TRUE);
    jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) {
        JSAMPROW row = const_cast<uint8_t*>(img.at(0, int(c.next_scanline)));
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
}
