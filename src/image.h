#pragma once
#include <cstdint>
#include <string>
#include <vector>

// 8-bit RGB, row-major, no padding.
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> px;

    Image() = default;
    Image(int w, int h) : w(w), h(h), px(size_t(w) * h * 3) {}
    uint8_t* at(int x, int y) { return &px[(size_t(y) * w + x) * 3]; }
    const uint8_t* at(int x, int y) const { return &px[(size_t(y) * w + x) * 3]; }
};

// Load a JPEG or PNG, applying EXIF orientation and then `turns` quarter turns clockwise.
// JPEGs are decoded at the smallest DCT scale that still covers (min_w, min_h) (sizes as
// before the turns), which is most of the speed, and straight into the turned image.
Image load_image(const std::string& path, int min_w, int min_h, int turns = 0);

// Rotate clockwise by `turns` quarter turns.
Image rotate90(const Image& src, int turns);
Image rotate90(Image&& src, int turns);

// Resample to exactly w x h.
Image resize(const Image& src, int w, int h);

// Fit inside w x h over a blurred, cropped copy of itself (InkyPi's "blur" padding).
Image fit_blur(const Image& src, int w, int h);
// Fill w x h, cropping the overflow.
Image fill_crop(const Image& src, int w, int h);

// Floyd-Steinberg dither to the panel's 6 colours. Returns one palette
// index (0..5: black, white, yellow, red, blue, green) per pixel.
std::vector<uint8_t> dither(const Image& img, float saturation);

// Write an RGB image as a JPEG (thumbnails for the web page).
void write_jpeg(const std::string& path, const Image& img, int quality);

// Write the dithered indices as a PNG, for previewing without the panel.
void write_preview(const std::string& path, const std::vector<uint8_t>& idx, int w, int h, float saturation);

// Read a PNG written by write_preview() back into its w x h palette indices. False (and `idx`
// unspecified) if the file is missing, damaged, or not such a PNG of that size.
bool read_preview(const std::string& path, int w, int h, std::vector<uint8_t>& idx);
