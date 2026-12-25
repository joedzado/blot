// rotate90() against the one-pixel-at-a-time definition, at sizes around the tile and
// 4-byte-copy edges. (EXIF orientations 1..8 through the same code: orientation_test.)
#include <cstdio>
#include <random>

#include "../src/image.h"

int main() {
    std::mt19937 rng(99);
    int failed = 0, cases = 0;
    // The last of each is big enough that the rows are split across threads.
    for (int w : {1, 2, 3, 63, 64, 65, 127, 128, 129, 200, 701}) {
        for (int h : {1, 2, 3, 63, 64, 65, 130, 517}) {
            Image src(w, h);
            for (auto& b : src.px) b = uint8_t(rng());
            for (int turns = -1; turns <= 4; turns++) {
                const int t = ((turns % 4) + 4) % 4;
                Image got = rotate90(src, turns);
                Image moved = rotate90(Image(src), turns);
                bool ok = got.w == (t % 2 ? h : w) && got.h == (t % 2 ? w : h) && got.px == moved.px;
                for (int y = 0; ok && y < got.h; y++) {
                    for (int x = 0; ok && x < got.w; x++) {
                        const uint8_t* s = t == 0   ? src.at(x, y)
                                           : t == 1 ? src.at(y, h - 1 - x)
                                           : t == 2 ? src.at(w - 1 - x, h - 1 - y)
                                                    : src.at(w - 1 - y, x);
                        const uint8_t* d = got.at(x, y);
                        ok = d[0] == s[0] && d[1] == s[1] && d[2] == s[2];
                    }
                }
                cases++;
                if (!ok) {
                    failed++;
                    printf("FAIL rotate %dx%d turns %d\n", w, h, turns);
                }
            }
        }
    }
    printf("%d of %d failed\n", failed, cases);
    return failed ? 1 : 0;
}
