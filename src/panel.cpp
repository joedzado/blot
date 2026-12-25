#include "panel.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>

#include <fcntl.h>
#include <gpiod.h>
#include <linux/spi/spidev.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

// BCM GPIO numbers.
constexpr unsigned RESET = 27, BUSY = 17, DC = 22, CS0 = 26, CS1 = 16;

constexpr int CS0_SEL = 0b01, CS1_SEL = 0b10, CS_BOTH = CS0_SEL | CS1_SEL;

enum : uint8_t {
    PSR = 0x00, PWR = 0x01, POF = 0x02, PON = 0x04, BTST_N = 0x05, BTST_P = 0x06,
    DTM = 0x10, DRF = 0x12, PLL = 0x30, CDI = 0x50, TCON = 0x60, TRES = 0x61,
    ANTM = 0x74, AGID = 0x86, PWS = 0xE3, CCSET = 0xE0, CMD66 = 0xF0,
    BOOST_VDDP_EN = 0xB7, EN_BUF = 0xB6, TFT_VCOM_POWER = 0xB1, BUCK_BOOST_VDDN = 0xB0,
};

// Pimoroni waits 300 ms before every command (22 a draw: 6.6 s). The panel only needs time
// after power-on (it holds BUSY for about 0.3 s), and send() now waits for BUSY itself, so the
// wait is 10 ms. Tested on the panel 2026-12-24: BUSY behaved the same as with 300 ms (power-on
// 0.3 s, refresh 34.7 s) and the draw took 36.9 s instead of 43.8 s.
// $BLOT_COMMAND_DELAY_MS=300 brings the old wait back.
std::chrono::milliseconds command_delay() {
    static const std::chrono::milliseconds delay = [] {
        const char* v = getenv("BLOT_COMMAND_DELAY_MS");
        return std::chrono::milliseconds(v && *v ? std::clamp(atoi(v), 0, 1000) : 10);
    }();
    return delay;
}

// $BLOT_PANEL_TRACE=1 logs the BUSY line around every command, to compare timings.
bool trace() {
    static const bool on = getenv("BLOT_PANEL_TRACE") != nullptr;
    return on;
}

// Panel-native colour codes for palette indices 0..5 (code 4 is unused).
constexpr uint8_t NATIVE[6] = {0, 1, 2, 3, 5, 6};

void sleep_s(double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }

// Find the SoC's GPIO controller (pinctrl-bcm2835 on a Zero 2 W, pinctrl-rp1 on a Pi 5).
gpiod_chip* open_chip() {
    for (auto& e : std::filesystem::directory_iterator("/dev")) {
        std::string name = e.path().filename();
        if (name.rfind("gpiochip", 0) != 0) continue;
        gpiod_chip* chip = gpiod_chip_open(e.path().c_str());
        if (!chip) continue;
        gpiod_chip_info* info = gpiod_chip_get_info(chip);
        bool soc = info && strstr(gpiod_chip_info_get_label(info), "pinctrl");
        if (info) gpiod_chip_info_free(info);
        if (soc) return chip;
        gpiod_chip_close(chip);
    }
    throw std::runtime_error("no pinctrl GPIO chip found");
}

}  // namespace

Panel::Panel() {
    chip_ = open_chip();

    gpiod_line_settings* out_hi = gpiod_line_settings_new();
    gpiod_line_settings_set_direction(out_hi, GPIOD_LINE_DIRECTION_OUTPUT);
    gpiod_line_settings_set_output_value(out_hi, GPIOD_LINE_VALUE_ACTIVE);
    gpiod_line_settings* out_lo = gpiod_line_settings_copy(out_hi);
    gpiod_line_settings_set_output_value(out_lo, GPIOD_LINE_VALUE_INACTIVE);
    gpiod_line_settings* in = gpiod_line_settings_new();
    gpiod_line_settings_set_direction(in, GPIOD_LINE_DIRECTION_INPUT);
    gpiod_line_settings_set_bias(in, GPIOD_LINE_BIAS_PULL_UP);

    gpiod_line_config* cfg = gpiod_line_config_new();
    unsigned hi[] = {CS0, CS1, RESET}, lo[] = {DC}, inp[] = {BUSY};
    gpiod_line_config_add_line_settings(cfg, hi, 3, out_hi);
    gpiod_line_config_add_line_settings(cfg, lo, 1, out_lo);
    gpiod_line_config_add_line_settings(cfg, inp, 1, in);

    gpiod_request_config* rcfg = gpiod_request_config_new();
    gpiod_request_config_set_consumer(rcfg, "blot");
    req_ = gpiod_chip_request_lines(chip_, rcfg, cfg);

    gpiod_request_config_free(rcfg);
    gpiod_line_config_free(cfg);
    gpiod_line_settings_free(out_hi);
    gpiod_line_settings_free(out_lo);
    gpiod_line_settings_free(in);
    if (!req_) throw std::runtime_error("GPIO lines busy (is InkyPi still running?)");

    // Chip selects are driven by hand above; spidev0.0 just clocks the data.
    spi_ = open("/dev/spidev0.0", O_RDWR);
    if (spi_ < 0) throw std::runtime_error("cannot open /dev/spidev0.0 (SPI enabled?)");
    uint32_t speed = 10'000'000;
    uint8_t mode = SPI_MODE_0;
    ioctl(spi_, SPI_IOC_WR_MODE, &mode);
    ioctl(spi_, SPI_IOC_WR_MAX_SPEED_HZ, &speed);
}

Panel::~Panel() {
    if (spi_ >= 0) close(spi_);
    if (req_) gpiod_line_request_release(req_);
    if (chip_) gpiod_chip_close(chip_);
}

void Panel::set(unsigned line, bool high) {
    gpiod_line_request_set_value(req_, line, high ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE);
}

void Panel::send(uint8_t cmd, int cs, const uint8_t* data, size_t len) {
    // Never talk over the panel: powering on (PON) holds BUSY for about half a second, longer
    // than the wait after it allows for, and the refresh command used to be sent regardless,
    // relying on the fixed wait before each command to cover the rest.
    const auto asked = std::chrono::steady_clock::now();
    const bool busy_before = gpiod_line_request_get_value(req_, BUSY) == GPIOD_LINE_VALUE_INACTIVE;
    while (gpiod_line_request_get_value(req_, BUSY) == GPIOD_LINE_VALUE_INACTIVE &&
           std::chrono::steady_clock::now() - asked < std::chrono::seconds(5))
        sleep_s(0.005);
    if (cs & CS0_SEL) set(CS0, false);
    if (cs & CS1_SEL) set(CS1, false);
    set(DC, false);
    std::this_thread::sleep_for(command_delay());
    if (trace())
        fprintf(stderr, "cmd %02X cs %d len %zu busy before %d (waited %.0f ms) after wait %d\n", cmd, cs, len, busy_before,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - asked).count() - double(command_delay().count()),
                gpiod_line_request_get_value(req_, BUSY) == GPIOD_LINE_VALUE_INACTIVE);
    if (write(spi_, &cmd, 1) != 1) throw std::runtime_error("SPI write failed");
    if (data) {
        set(DC, true);
        // spidev's default buffer is 4096 bytes.
        for (size_t off = 0; off < len; off += 4096) {
            size_t n = std::min<size_t>(4096, len - off);
            if (write(spi_, data + off, n) != ssize_t(n)) throw std::runtime_error("SPI write failed");
        }
    }
    set(CS0, true);
    set(CS1, true);
    set(DC, false);
}

void Panel::command(uint8_t cmd, int cs, std::initializer_list<uint8_t> data) {
    send(cmd, cs, data.begin(), data.size());
}

// BUSY is pulled up and held low by the panel while it works. Pimoroni sleeps
// the whole timeout if it reads high; instead, give the panel a moment to pull
// it low, then wait for it to release. Fall back to the full sleep if it never does.
void Panel::busy_wait(double timeout) {
    using clock = std::chrono::steady_clock;
    auto start = clock::now();
    auto elapsed = [&] { return std::chrono::duration<double>(clock::now() - start).count(); };
    auto busy = [&] { return gpiod_line_request_get_value(req_, BUSY) == GPIOD_LINE_VALUE_INACTIVE; };

    while (!busy()) {
        if (elapsed() > std::min(timeout, 1.0)) {
            if (trace()) fprintf(stderr, "busy never seen in %.2fs, sleeping to %.1fs\n", elapsed(), timeout);
            sleep_s(timeout - elapsed());
            return;
        }
        sleep_s(0.01);
    }
    const double went_busy = elapsed();
    while (busy()) {
        if (elapsed() > timeout) {
            fprintf(stderr, "busy wait timed out after %.1fs\n", timeout);
            return;
        }
        sleep_s(0.05);
    }
    if (trace()) fprintf(stderr, "busy from %.2fs to %.2fs\n", went_busy, elapsed());
}

void Panel::setup() {
    set(RESET, false);
    sleep_s(0.03);
    set(RESET, true);
    sleep_s(0.03);
    busy_wait(0.3);

    command(ANTM, CS0_SEL, {0xC0, 0x1C, 0x1C, 0xCC, 0xCC, 0xCC, 0x15, 0x15, 0x55});

    command(CMD66, CS_BOTH, {0x49, 0x55, 0x13, 0x5D, 0x05, 0x10});
    command(PSR, CS_BOTH, {0xDF, 0x69});
    command(PLL, CS_BOTH, {0x08});
    command(CDI, CS_BOTH, {0xF7});
    command(TCON, CS_BOTH, {0x03, 0x03});
    command(AGID, CS_BOTH, {0x10});
    command(PWS, CS_BOTH, {0x22});
    command(CCSET, CS_BOTH, {0x01});
    command(TRES, CS_BOTH, {0x04, 0xB0, 0x03, 0x20});

    command(PWR, CS0_SEL, {0x0F, 0x00, 0x28, 0x2C, 0x28, 0x38});
    command(EN_BUF, CS0_SEL, {0x07});
    command(BTST_P, CS0_SEL, {0xD8, 0x18});
    command(BOOST_VDDP_EN, CS0_SEL, {0x01});
    command(BTST_N, CS0_SEL, {0xD8, 0x18});
    command(BUCK_BOOST_VDDN, CS0_SEL, {0x01});
    command(TFT_VCOM_POWER, CS0_SEL, {0x02});
}

void Panel::draw(const std::vector<uint8_t>& idx, const std::function<void(const char*)>& step) {
    auto report = [&](const char* name) {
        if (step) step(name);
    };
    if (idx.size() != size_t(WIDTH) * HEIGHT) throw std::invalid_argument("bad buffer size");

    // The panel is two 600-column controllers fed a 90° clockwise rotation
    // of the image, two pixels per byte (left pixel in the high nibble).
    // Rotated row r, column j is source pixel (x = r, y = HEIGHT-1-j).
    constexpr int HALF = HEIGHT / 2;
    std::vector<uint8_t> a(size_t(WIDTH) * HALF / 2), b(a.size());
    for (int r = 0; r < WIDTH; r++) {
        for (int j = 0; j < HEIGHT; j += 2) {
            uint8_t p0 = NATIVE[idx[size_t(HEIGHT - 1 - j) * WIDTH + r]];
            uint8_t p1 = NATIVE[idx[size_t(HEIGHT - 2 - j) * WIDTH + r]];
            uint8_t byte = uint8_t(p0 << 4 | p1);
            if (j < HALF) a[(size_t(r) * HALF + j) / 2] = byte;
            else b[(size_t(r) * HALF + j - HALF) / 2] = byte;
        }
    }

    report("send");
    send(DTM, CS0_SEL, a.data(), a.size());
    send(DTM, CS1_SEL, b.data(), b.size());
    report("refresh");  // BUSY is held low until the panel finishes changing
    command(PON, CS_BOTH);
    busy_wait(0.2);
    command(DRF, CS_BOTH, {0x00});
    // Pimoroni allows 32 s, but this panel has been seen still busy at 32 s;
    // powering off early risks a half-drawn image.
    busy_wait(45.0);
    command(POF, CS_BOTH, {0x00});
    busy_wait(0.2);
}
