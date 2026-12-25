#include <charconv>
#include <chrono>
#include <poll.h>
#include <revet/json_write.hpp>
#include <revet/web.hpp>

namespace {

// $BLOT_STATE/progress (written by `blot` at each draw step) as JSON for the page.
// A draw that hasn't moved in 2 minutes is reported as idle: `blot` died mid-draw.
auto progress_json() -> std::string {
    std::map<std::string, std::string, std::less<>> kv;
    std::ifstream f(frame::state_dir() / "progress");
    for (std::string line; std::getline(f, line);) {
        if (const auto eq = line.find('='); eq != std::string::npos) {
            kv[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
    auto text = [&](std::string_view k) -> std::string_view {
        const auto it = kv.find(k);
        return it == kv.end() ? std::string_view{} : std::string_view{it->second};
    };
    const auto num = [&](std::string_view k) -> long long {
        const std::string_view v = text(k);
        long long n = 0;
        std::from_chars(v.data(), v.data() + v.size(), n);
        return n;
    };
    namespace chrono = std::chrono;
    const long long now =
        chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    std::string_view step = text("step").empty() ? std::string_view{"done"} : text("step");
    if (step != "done" && step != "error" && now - num("step_started") > 120'000) {
        step = "done";
    }
    return std::format(R"({{"photo":{},"step":{},"started":{},"step_started":{},"now":{},"message":{},)"
                       R"("expect":{{"render":{},"setup":{},"send":{},"refresh":{}}}}})",
                       revet::json::quote(std::filesystem::path(text("photo")).filename().string()),
                       revet::json::quote(step), num("started"), num("step_started"), now,
                       revet::json::quote(text("message")), num("expect_render"), num("expect_setup"),
                       num("expect_send"), num("expect_refresh"));
}

// Streams draw progress in lockstep with the panel: one event when the page connects, then one
// each time `blot` moves to a new step. Nothing is sent, and the thread sleeps, in between.
auto render_sse(const web::Request& /*req*/, const web::SSEWriter& w) -> void {
    const auto& dir = frame::state_dir();
    const auto path = dir / "progress";
    std::array<pollfd, 2> fds{pollfd{.fd = w.fd, .events = POLLIN, .revents = 0},
                              pollfd{.fd = -1, .events = POLLIN, .revents = 0}};
    // `blot` replaces the file by renaming a new one over it, so watch the folder for that name.
    const frame::FolderWatch watch(dir);
    fds.back().fd = watch.fd();
    const bool watching = watch.fd() >= 0;
    // With no watch (not Linux), look at the file's time every 100 ms. With one, only wake for keepalives.
    const int wait_ms = watching ? 15'000 : 100;
    std::error_code ec;
    auto seen = std::filesystem::last_write_time(path, ec);
    w.send(progress_json(), "progress");
    int quiet_ms = 0;
    while (w.alive()) {
        const int ready = ::poll(fds.data(), watching ? 2 : 1, wait_ms);
        bool changed = false;
        if (ready > 0 && watching && (fds.back().revents & POLLIN) != 0) {
            changed = watch.changed("progress"); // other state files are replaced in this folder too
        }
        if (!watching) {
            const auto t = std::filesystem::last_write_time(path, ec);
            changed = !ec && t != seen;
            seen = t;
        }
        if (changed) {
            w.send(progress_json(), "progress");
            quiet_ms = 0;
            continue;
        }
        if (ready == 0) {
            quiet_ms += wait_ms;
        }
        if (quiet_ms >= 15'000) {
            w.comment(); // keepalive
            quiet_ms = 0;
        }
    }
}

} // namespace
