// write_preview() writes its own PNG: read it back with libpng and check every pixel is the
// palette colour of its index, at even, odd and tiny sizes.
#include <cstdio>
#include <random>
#include <vector>

#include <png.h>

#include "../src/image.h"

int main() {
    std::mt19937 rng(5);
    const std::string path = "/tmp/blot-preview-test.png";
    // Saturation 0 is the pure palette: black, white, yellow, red, blue, green.
    const uint8_t pure[6][3] = {{0, 0, 0}, {255, 255, 255}, {255, 255, 0}, {255, 0, 0}, {0, 0, 255}, {0, 255, 0}};
    int failed = 0, cases = 0;
    for (int w : {1, 2, 3, 7, 64, 801, 1600}) {
        for (int h : {1, 2, 5, 333, 1200}) {
            std::vector<uint8_t> idx(size_t(w) * h);
            for (auto& i : idx) i = uint8_t(rng() % 6);
            if (w == 1600) std::fill(idx.begin(), idx.begin() + idx.size() / 2, uint8_t(1));  // long runs too
            write_preview(path, idx, w, h, 0.f);
            png_image p{};
            p.version = PNG_IMAGE_VERSION;
            bool ok = png_image_begin_read_from_file(&p, path.c_str()) != 0;
            ok = ok && int(p.width) == w && int(p.height) == h;
            std::vector<uint8_t> px;
            if (ok) {
                p.format = PNG_FORMAT_RGB;
                px.resize(PNG_IMAGE_SIZE(p));
                ok = png_image_finish_read(&p, nullptr, px.data(), 0, nullptr) != 0;
            } else {
                png_image_free(&p);
            }
            for (size_t i = 0; ok && i < idx.size(); i++)
                ok = px[i * 3] == pure[idx[i]][0] && px[i * 3 + 1] == pure[idx[i]][1] && px[i * 3 + 2] == pure[idx[i]][2];
            cases++;
            if (!ok) {
                failed++;
                printf("FAIL preview %dx%d %s\n", w, h, p.message);
            }
        }
    }
    remove(path.c_str());
    printf("%d of %d failed\n", failed, cases);
    return failed ? 1 : 0;
}
