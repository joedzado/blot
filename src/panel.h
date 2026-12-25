#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <vector>

struct gpiod_chip;
struct gpiod_line_request;

// Inky Impression 13.3" (EL133UF1, Spectra 6), 1600x1200.
// Ported from Pimoroni's inky/inky_el133uf1.py (MIT).
class Panel {
public:
    static constexpr int WIDTH = 1600, HEIGHT = 1200;

    Panel();
    ~Panel();
    Panel(const Panel&) = delete;
    Panel& operator=(const Panel&) = delete;

    // idx: WIDTH*HEIGHT palette indices from dither(), row-major.
    // `step` is called as each stage starts: "setup", "send", "refresh".
    void show(const std::vector<uint8_t>& idx, const std::function<void(const char*)>& step = {}) {
        if (step) step("setup");
        setup();
        draw(idx, step);
    }

    // show() in two parts, so the caller can prepare the picture while the panel wakes:
    // setup() resets and configures the panel and needs nothing from the picture; draw()
    // sends it and refreshes ("send", "refresh").
    void setup();
    void draw(const std::vector<uint8_t>& idx, const std::function<void(const char*)>& step = {});

private:
    void command(uint8_t cmd, int cs) { send(cmd, cs, nullptr, 0); }
    void send(uint8_t cmd, int cs, const uint8_t* data, size_t len);
    void command(uint8_t cmd, int cs, std::initializer_list<uint8_t> data);
    void busy_wait(double timeout);
    void set(unsigned line, bool high);

    gpiod_chip* chip_ = nullptr;
    gpiod_line_request* req_ = nullptr;
    int spi_ = -1;
};
