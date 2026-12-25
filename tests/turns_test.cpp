// load_image(path, .., turns) decodes straight into the turned image: it must equal loading
// and then rotate90(), for every turn, at sizes around the decoder's bands.
#include <cstdio>
#include <random>

#include "../src/image.h"

int main() {
    std::mt19937 rng(31);
    const std::string path = "/tmp/blot-turns-test.jpg";
    int failed = 0, cases = 0;
    for (int w : {1, 2, 15, 16, 17, 33, 250}) {
        for (int h : {1, 3, 15, 16, 17, 32, 49, 180}) {
            Image src(w, h);
            for (auto& b : src.px) b = uint8_t(rng());
            write_jpeg(path, src, 90);
            const Image plain = load_image(path, w, h);
            for (int turns = -1; turns <= 4; turns++) {
                const Image a = load_image(path, w, h, turns), b = rotate90(plain, turns);
                cases++;
                if (a.w != b.w || a.h != b.h || a.px != b.px) {
                    failed++;
                    printf("FAIL turns %d on %dx%d\n", turns, w, h);
                }
            }
        }
    }
    remove(path.c_str());
    printf("%d of %d failed\n", failed, cases);
    return failed ? 1 : 0;
}
