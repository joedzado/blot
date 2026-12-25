// resize() against plain per-channel loops (each step a fused multiply-add), on random images
// at many sizes: every byte must match, whichever inner loops (NEON or plain) this build uses.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "../src/image.h"

namespace {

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
        int lo = std::max(0, int(center - support + 0.5));
        int hi = std::min(in, int(center + support + 0.5));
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

Image plain_resize(const Image& src, int w, int h) {
    if (src.w == w && src.h == h) return src;
    Taps tx = make_taps(src.w, w), ty = make_taps(src.h, h);
    Image tmp(w, src.h), dst(w, h);
    for (int y = 0; y < src.h; y++) {
        for (int x = 0; x < w; x++) {
            const float* k = &tx.w[size_t(x) * tx.stride];
            float r = 0, g = 0, b = 0;
            for (int j = 0; j < tx.count[x]; j++) {
                const uint8_t* p = src.at(tx.start[x] + j, y);
                r = std::fma(float(p[0]), k[j], r); g = std::fma(float(p[1]), k[j], g); b = std::fma(float(p[2]), k[j], b);
            }
            uint8_t* q = tmp.at(x, y);
            q[0] = clamp8(r); q[1] = clamp8(g); q[2] = clamp8(b);
        }
    }
    for (int y = 0; y < h; y++) {
        const float* k = &ty.w[size_t(y) * ty.stride];
        for (int x = 0; x < w; x++) {
            float r = 0, g = 0, b = 0;
            for (int j = 0; j < ty.count[y]; j++) {
                const uint8_t* p = tmp.at(x, ty.start[y] + j);
                r = std::fma(float(p[0]), k[j], r); g = std::fma(float(p[1]), k[j], g); b = std::fma(float(p[2]), k[j], b);
            }
            uint8_t* q = dst.at(x, y);
            q[0] = clamp8(r); q[1] = clamp8(g); q[2] = clamp8(b);
        }
    }
    return dst;
}

Image plain_fill_crop(const Image& src, int w, int h) {
    double s = std::max(double(w) / src.w, double(h) / src.h);
    int rw = std::max(w, int(std::ceil(src.w * s))), rh = std::max(h, int(std::ceil(src.h * s)));
    Image big = plain_resize(src, rw, rh), out(w, h);
    int ox = (rw - w) / 2, oy = (rh - h) / 2;
    for (int y = 0; y < h; y++) std::copy_n(big.at(ox, oy + y), size_t(w) * 3, out.at(0, y));
    return out;
}

}  // namespace

int main() {
    std::mt19937 rng(12345);
    int failed = 0, cases = 0;
    auto check = [&](const char* what, const Image& a, const Image& b, int sw, int sh, int w, int h) {
        cases++;
        if (a.w == b.w && a.h == b.h && a.px == b.px) return;
        failed++;
        printf("FAIL %s %dx%d -> %dx%d\n", what, sw, sh, w, h);
    };
    const int sizes[] = {1, 2, 3, 5, 6, 7, 11, 16, 17, 23, 32, 33, 47, 64, 100, 211};
    for (int sw : sizes) {
        for (int sh : {1, 2, 7, 33, 90}) {
            Image src(sw, sh);
            for (auto& b : src.px) b = uint8_t(rng());
            for (int w : sizes) {
                for (int h : {1, 3, 16, 41}) {
                    check("resize", resize(src, w, h), plain_resize(src, w, h), sw, sh, w, h);
                    check("fill_crop", fill_crop(src, w, h), plain_fill_crop(src, w, h), sw, sh, w, h);
                }
            }
        }
    }
    // Big enough that the rows are split across threads.
    for (auto [sw, sh, w, h] : {std::array<int, 4>{900, 700, 500, 400}, {300, 420, 640, 480}, {1201, 333, 400, 801}}) {
        Image src(sw, sh);
        for (auto& b : src.px) b = uint8_t(rng());
        check("resize", resize(src, w, h), plain_resize(src, w, h), sw, sh, w, h);
        check("fill_crop", fill_crop(src, w, h), plain_fill_crop(src, w, h), sw, sh, w, h);
    }
    printf("%d of %d failed\n", failed, cases);
    return failed ? 1 : 0;
}
