// read_preview() gives back exactly what write_preview() was given, and refuses anything else:
// another size, a cut-off file, a flipped byte.
#include <cstdio>
#include <random>
#include <vector>

#include "../src/image.h"

int main() {
    std::mt19937 rng(11);
    const std::string path = "/tmp/blot-readback-test.png";
    int failed = 0, cases = 0;
    auto expect = [&](bool ok, const char* what, int w, int h) {
        cases++;
        if (!ok) {
            failed++;
            printf("FAIL %s %dx%d\n", what, w, h);
        }
    };
    for (int w : {1, 2, 3, 64, 801, 1600}) {
        for (int h : {1, 2, 5, 333, 1200}) {
            std::vector<uint8_t> idx(size_t(w) * h), back;
            for (auto& i : idx) i = uint8_t(rng() % 6);
            write_preview(path, idx, w, h, 0.5f);
            expect(read_preview(path, w, h, back) && back == idx, "round trip", w, h);
            expect(!read_preview(path, w + 1, h, back) && !read_preview(path, h + 7, w, back), "other size refused", w, h);

            FILE* f = fopen(path.c_str(), "rb");
            std::vector<uint8_t> bytes(1 << 22);
            bytes.resize(fread(bytes.data(), 1, bytes.size(), f));
            fclose(f);
            auto rewrite = [&](const std::vector<uint8_t>& b) {
                FILE* o = fopen(path.c_str(), "wb");
                fwrite(b.data(), 1, b.size(), o);
                fclose(o);
            };
            auto cut = bytes;
            cut.resize(bytes.size() - 1 - rng() % (bytes.size() / 2));
            rewrite(cut);
            expect(!read_preview(path, w, h, back), "cut-off file refused", w, h);
            auto flipped = bytes;
            flipped[8 + rng() % (bytes.size() - 8)] ^= 0x10;
            rewrite(flipped);
            expect(!read_preview(path, w, h, back), "flipped byte refused", w, h);
        }
    }
    remove(path.c_str());
    std::vector<uint8_t> none;
    expect(!read_preview("/tmp/blot-no-such-file.png", 4, 4, none), "missing file refused", 4, 4);
    printf("%d of %d failed\n", failed, cases);
    return failed ? 1 : 0;
}
