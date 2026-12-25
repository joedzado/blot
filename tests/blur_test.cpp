// fit_blur() against the straightforward version (resize the whole fill, blur all of it one
// pixel at a time, paste the photo on top), for photos narrower and wider than the frame.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "../src/image.h"

namespace {

void plain_box(Image& img, int r, bool vertical) {
    int len = vertical ? img.h : img.w, lines = vertical ? img.w : img.h;
    std::vector<uint8_t> line(size_t(len) * 3);
    for (int l = 0; l < lines; l++) {
        auto px = [&](int i) { return vertical ? img.at(l, i) : img.at(i, l); };
        for (int i = 0; i < len; i++) memcpy(&line[size_t(i) * 3], px(i), 3);
        auto get = [&](int i, int c) { return line[size_t(std::clamp(i, 0, len - 1)) * 3 + c]; };
        for (int c = 0; c < 3; c++) {
            int sum = 0;
            for (int i = -r; i <= r; i++) sum += get(i, c);
            for (int i = 0; i < len; i++) {
                px(i)[c] = uint8_t(sum / (2 * r + 1));
                sum += get(i + r + 1, c) - get(i - r, c);
            }
        }
    }
}

// resize() and fill_crop() are checked against plain loops in resize_test.
Image plain_fit_blur(const Image& src, int w, int h) {
    double s = std::min(double(w) / src.w, double(h) / src.h);
    int cw = std::min(w, int(std::lround(src.w * s))), ch = std::min(h, int(std::lround(src.h * s)));
    Image fg = resize(src, cw, ch);
    if (cw == w && ch == h) return fg;
    Image out = fill_crop(src, w, h);
    plain_box(out, 8, false);
    plain_box(out, 8, true);
    int ox = (w - cw) / 2, oy = (h - ch) / 2;
    for (int y = 0; y < ch; y++) memcpy(out.at(ox, oy + y), fg.at(0, y), size_t(cw) * 3);
    return out;
}

}  // namespace

int main() {
    std::mt19937 rng(77);
    int failed = 0, cases = 0;
    const int sizes[][4] = {{30, 50, 80, 60},   {50, 30, 60, 80},  {7, 90, 64, 48},     {90, 7, 48, 64},   {3, 3, 40, 10},
                            {3, 3, 10, 40},     {64, 48, 64, 48},  {100, 101, 33, 32},  {1, 1, 20, 9},     {300, 500, 640, 480},
                            {900, 400, 480, 640}, {410, 700, 800, 600}, {40, 41, 40, 40}, {17, 5, 19, 19}, {5, 17, 19, 19}};
    for (auto& z : sizes) {
        Image src(z[0], z[1]);
        for (auto& b : src.px) b = uint8_t(rng());
        const Image a = fit_blur(src, z[2], z[3]), b = plain_fit_blur(src, z[2], z[3]);
        cases++;
        if (a.w != b.w || a.h != b.h || a.px != b.px) {
            failed++;
            printf("FAIL fit_blur %dx%d into %dx%d\n", z[0], z[1], z[2], z[3]);
        }
    }
    printf("%d of %d failed\n", failed, cases);
    return failed ? 1 : 0;
}
