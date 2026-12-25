// Prints a hash of a PNG's decoded RGB pixels and its size, so two encodings of the same
// picture compare equal. usage: pixhash file.png...
#include <cstdint>
#include <cstdio>
#include <vector>

#include <png.h>

int main(int argc, char** argv) {
    for (int a = 1; a < argc; a++) {
        png_image p{};
        p.version = PNG_IMAGE_VERSION;
        if (!png_image_begin_read_from_file(&p, argv[a])) {
            fprintf(stderr, "%s: %s\n", argv[a], p.message);
            return 1;
        }
        p.format = PNG_FORMAT_RGB;
        std::vector<uint8_t> px(PNG_IMAGE_SIZE(p));
        if (!png_image_finish_read(&p, nullptr, px.data(), 0, nullptr)) {
            fprintf(stderr, "%s: %s\n", argv[a], p.message);
            return 1;
        }
        uint64_t h = 1469598103934665603ULL;  // FNV-1a
        for (uint8_t b : px) h = (h ^ b) * 1099511628211ULL;
        printf("%ux%u %016llx\n", p.width, p.height, static_cast<unsigned long long>(h));
    }
    return 0;
}
