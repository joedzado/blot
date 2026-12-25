// Times each stage of drawing one photo, as `blot` runs them, and prints milliseconds per stage
// (best of N). usage: stages <photo> [blur|crop] [runs]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "../../src/image.h"

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string path = argv[1], fit = argc > 2 ? argv[2] : "blur";
    const int runs = argc > 3 ? atoi(argv[3]) : 3;
    const int W = 1600, H = 1200;
    double best[4] = {1e18, 1e18, 1e18, 1e18};
    for (int r = 0; r < runs; r++) {
        using clk = std::chrono::steady_clock;
        auto ms = [](clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        auto t0 = clk::now();
        Image img = load_image(path, W, H);
        auto t1 = clk::now();
        Image fitted = fit == "crop" ? fill_crop(img, W, H) : fit_blur(img, W, H);
        auto t2 = clk::now();
        auto idx = dither(fitted, 0.5f);
        auto t3 = clk::now();
        write_preview("/tmp/stages-out.png", idx, W, H, 0.5f);
        auto t4 = clk::now();
        const double v[4] = {ms(t0, t1), ms(t1, t2), ms(t2, t3), ms(t3, t4)};
        for (int i = 0; i < 4; i++) best[i] = v[i] < best[i] ? v[i] : best[i];
    }
    printf("load %.0f  fit %.0f  dither %.0f  preview %.0f  total %.0f ms\n", best[0], best[1], best[2], best[3],
           best[0] + best[1] + best[2] + best[3]);
    return 0;
}
