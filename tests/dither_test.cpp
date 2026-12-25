// dither() against one plain pass from the top, on random and smooth images, at sizes small
// enough for one thread and big enough for several: every index must match.
#include <algorithm>
#include <climits>
#include <cstdio>
#include <random>
#include <vector>

#include "../src/image.h"

namespace {

const int SATURATED[6][3] = {{0, 0, 0}, {161, 164, 165}, {208, 190, 71}, {156, 72, 75}, {61, 59, 94}, {58, 91, 70}};
const int DESATURATED[6][3] = {{0, 0, 0}, {255, 255, 255}, {255, 255, 0}, {255, 0, 0}, {0, 0, 255}, {0, 255, 0}};

std::vector<uint8_t> plain_dither(const Image& img, float s) {
    int pal[6][3];
    for (int i = 0; i < 6; i++)
        for (int c = 0; c < 3; c++) pal[i][c] = int(SATURATED[i][c] * s + DESATURATED[i][c] * (1 - s));
    std::vector<uint8_t> idx(size_t(img.w) * img.h);
    std::vector<int> cur(size_t(img.w + 2) * 3, 0), nxt(cur.size(), 0);
    for (int y = 0; y < img.h; y++) {
        std::fill(nxt.begin(), nxt.end(), 0);
        for (int x = 0; x < img.w; x++) {
            const uint8_t* p = img.at(x, y);
            int* e = &cur[size_t(x + 1) * 3];
            int v[3];
            for (int c = 0; c < 3; c++) v[c] = std::clamp(p[c] + e[c] / 16, 0, 255);
            int best = 0, bd = INT_MAX;
            for (int i = 0; i < 6; i++) {
                int dr = v[0] - pal[i][0], dg = v[1] - pal[i][1], db = v[2] - pal[i][2];
                int d = dr * dr + dg * dg + db * db;
                if (d < bd) {
                    bd = d;
                    best = i;
                }
            }
            idx[size_t(y) * img.w + x] = uint8_t(best);
            for (int c = 0; c < 3; c++) {
                int err = v[c] - pal[best][c];
                e[3 + c] += err * 7;
                nxt[size_t(x) * 3 + c] += err * 3;
                nxt[size_t(x + 1) * 3 + c] += err * 5;
                nxt[size_t(x + 2) * 3 + c] += err;
            }
        }
        std::swap(cur, nxt);
    }
    return idx;
}

}  // namespace

int main() {
    std::mt19937 rng(2024);
    int failed = 0, cases = 0;
    for (int w : {1, 2, 3, 4, 63, 64, 65, 66, 67, 130, 700, 1600}) {
        for (int h : {1, 2, 3, 4, 5, 9, 400, 1200}) {
            for (int kind = 0; kind < 3; kind++) {
                Image img(w, h);
                if (kind == 0) {
                    for (auto& b : img.px) b = uint8_t(rng());
                } else {  // flat colour, then a gradient: long stretches where errors build up
                    for (int y = 0; y < h; y++)
                        for (int x = 0; x < w; x++) {
                            uint8_t* p = img.at(x, y);
                            p[0] = kind == 1 ? 200 : uint8_t(x * 255 / w);
                            p[1] = kind == 1 ? 30 : uint8_t(y * 255 / h);
                            p[2] = kind == 1 ? 250 : uint8_t((x + y) & 255);
                        }
                }
                for (float s : {0.f, 0.5f, 1.f}) {
                    cases++;
                    if (dither(img, s) != plain_dither(img, s)) {
                        failed++;
                        printf("FAIL dither %dx%d kind %d saturation %.1f\n", w, h, kind, double(s));
                    }
                }
            }
        }
    }
    printf("%d of %d failed\n", failed, cases);
    return failed ? 1 : 0;
}
