// blot: show photos on an Inky Impression 13.3" without InkyPi.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#include "image.h"
#include "settings.h"
#ifdef __linux__
#include <poll.h>
#include <sys/inotify.h>

#include "panel.h"
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int W = 1600, H = 1200;

double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// A dithered image in the frame's orientation, as a viewer sees it.
struct Frame {
    std::vector<uint8_t> idx;
    int w = 0, h = 0;
    std::string stored;  // the render's file in the store, if it has one
};

// Per-photo rotation chosen on the web page, in clockwise degrees, kept as
// "degrees path" lines in $BLOT_STATE/rotations. Photos themselves are never rewritten.
std::map<std::string, int> load_rotations() {
    std::map<std::string, int> out;
    std::ifstream f(state_dir() / "rotations");
    int deg;
    std::string path;
    while (f >> deg && std::getline(f >> std::ws, path))
        if (deg % 360) out[path] = ((deg % 360) + 360) % 360;
    return out;
}

void save_rotations(const std::map<std::string, int>& r) {
    fs::create_directories(state_dir());
    fs::path tmp = state_dir() / "rotations.tmp";
    {
        std::ofstream f(tmp);
        for (auto& [path, deg] : r) f << deg << ' ' << path << '\n';
    }
    fs::rename(tmp, state_dir() / "rotations");
}

int rotation_of(const std::string& path) {
    auto r = load_rotations();
    auto it = r.find(path);
    return it == r.end() ? 0 : it->second;
}

// Load a photo upright: EXIF orientation, then the user's rotation.
Image load_rotated(const std::string& path, int min_w, int min_h) {
    int turns = rotation_of(path) / 90;
    if (turns % 2) std::swap(min_w, min_h);
    return load_image(path, min_w, min_h, turns);
}

Frame render(const std::string& path, const Settings& s) {
    auto t = Clock::now();
    const bool portrait = s.orientation == "portrait";
    const int w = portrait ? H : W, h = portrait ? W : H;
    Image fit;
    int from_w = 0, from_h = 0;
    {  // the decoded photo is the biggest thing a draw holds: gone before dithering starts
        Image img = load_rotated(path, w, h);
        from_w = img.w, from_h = img.h;
        fit = s.fit == "crop" ? fill_crop(img, w, h) : fit_blur(img, w, h);
    }
    Frame f{dither(fit, s.saturation), w, h, {}};
    fprintf(stderr, "rendered %s (%dx%d) in %.2fs\n", path.c_str(), from_w, from_h, since(t));
    return f;
}

// A photo is rendered once. The result (the 4-bit PNG the web page also shows, about 0.4 MB)
// is kept in $BLOT_STATE/renders and every later draw of the same photo, turned the same way
// with the same settings, reads it back: no fetching the photo over Wi-Fi, no decoding, no
// resizing, no dithering. The file name is a hash of the photo's path, then a hash of all that
// the picture depends on, so a changed photo or setting is simply a different name.
constexpr int RENDER_VERSION = 1;    // raise when the same photo and settings would come out differently
constexpr size_t RENDER_KEEP = 200;  // renders kept (about 80 MB); the oldest go first

uint64_t fnv1a(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ULL;
    return h;
}

std::string hex16(uint64_t v) {
    char buf[17];
    snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

// One render per photo: drop this photo's older renders, then the oldest of all past the limit.
void prune_renders(const fs::path& dir, const std::string& photo_hash, const fs::path& keep) {
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> all;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        if (e.path() == keep) continue;
        const std::string name = e.path().filename().string();
        // Leftovers of a write that never finished count as old renders once they are a minute old.
        const bool temp = e.path().extension() == ".tmp";
        const auto t = e.last_write_time(ec);
        if (name.rfind(photo_hash + "-", 0) == 0 && !temp) fs::remove(e.path(), ec);
        else if (!temp || fs::file_time_type::clock::now() - t > std::chrono::minutes(1)) all.emplace_back(t, e.path());
    }
    if (all.size() + 1 <= RENDER_KEEP) return;
    std::sort(all.begin(), all.end());
    for (size_t i = 0; i + RENDER_KEEP < all.size() + 1; i++) fs::remove(all[i].second, ec);
}

Frame render_once(const std::string& path, const Settings& s) {
    const bool portrait = s.orientation == "portrait";
    const int w = portrait ? H : W, h = portrait ? W : H;
    std::error_code ec;
    const auto mtime = fs::last_write_time(path, ec);
    const auto size = ec ? 0 : fs::file_size(path, ec);
    if (ec) return render(path, s);  // let the render report what is wrong with the file
    char sat[32];
    snprintf(sat, sizeof sat, "%.4f", double(s.saturation));
    const std::string depends = std::to_string(RENDER_VERSION) + '|' + std::to_string(static_cast<long long>(mtime.time_since_epoch().count())) + '|' +
                                std::to_string(static_cast<unsigned long long>(size)) + '|' + std::to_string(rotation_of(path)) + '|' + s.fit + '|' +
                                s.orientation + '|' + sat;
    const fs::path dir = state_dir() / "renders";
    const std::string photo_hash = hex16(fnv1a(path));
    const fs::path file = dir / (photo_hash + "-" + hex16(fnv1a(depends)) + ".png");
    Frame f;
    f.w = w, f.h = h;
    auto t = Clock::now();
    if (read_preview(file.string(), w, h, f.idx)) {
        f.stored = file.string();
        fprintf(stderr, "reused the render of %s in %.2fs\n", path.c_str(), since(t));
        return f;
    }
    f = render(path, s);
    try {  // the store is a saving, never a reason for a draw to fail
        fs::create_directories(dir);
        const fs::path tmp = dir / (file.filename().string() + "." + std::to_string(getpid()) + ".tmp");
        write_preview(tmp.string(), f.idx, f.w, f.h, s.saturation);
        fs::rename(tmp, file);
        f.stored = file.string();
        prune_renders(dir, photo_hash, file);
    } catch (const std::exception& e) {
        fprintf(stderr, "render not stored: %s\n", e.what());
    }
    return f;
}

// Rotate a frame into the panel's native 1600x1200: portrait frames turn 90°
// counter-clockwise (as InkyPi's "vertical" did), and `flip` adds 180°.
[[maybe_unused]] std::vector<uint8_t> to_panel(const Frame& f, bool flip) {
    std::vector<uint8_t> out(size_t(W) * H);
    const bool portrait = f.w != W;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int px = flip ? W - 1 - x : x, py = flip ? H - 1 - y : y;
            int sx = portrait ? f.w - 1 - py : px, sy = portrait ? px : py;
            out[size_t(y) * W + x] = f.idx[size_t(sy) * f.w + sx];
        }
    }
    return out;
}

long long now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// How long each draw step took last time (ms), in $BLOT_STATE/timings, so the
// web page's countdown matches this panel.

std::map<std::string, long long> load_timings() {
    std::map<std::string, long long> t = {{"render", 2500}, {"setup", 6000}, {"send", 2000}, {"refresh", 30000}};
    std::ifstream f(state_dir() / "timings");
    for (std::string line; std::getline(f, line);) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string val = line.substr(eq + 1);
        long long ms = 0;
        const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), ms);
        if (ec == std::errc{} && ptr == val.data() + val.size()) t[line.substr(0, eq)] = ms;
    }
    return t;
}

// Draw progress for the web page, rewritten (atomically) at each stage in
// $BLOT_STATE/progress as key=value lines: photo, step (render, waiting,
// setup, send, refresh, done, error), started and step_started (Unix ms),
// expect_<step> (ms, from the last draw) and message for errors.
void report(const std::string& photo, const std::string& step, long long started, const std::string& message = "") {
    const long long now = now_ms();
    std::error_code ec;
    fs::create_directories(state_dir(), ec);
    fs::path tmp = state_dir() / "progress.tmp";
    {
        std::ofstream f(tmp);
        f << "photo=" << photo << "\nstep=" << step << "\nstarted=" << (started ? started : now) << "\nstep_started=" << now
          << "\nmessage=" << message << '\n';
        for (auto& [k, ms] : load_timings()) f << "expect_" << k << '=' << ms << '\n';
    }
    fs::rename(tmp, state_dir() / "progress", ec);
}

// Render and push to the panel, then record what's showing (`current`: the
// path and the rotation it was drawn with; its mtime is also the slideshow
// clock) and a preview for the web page. A lock
// keeps separate `blot` processes from talking to the panel at once.
void draw_here(const std::string& path, const Settings& s) {
    const long long started = now_ms();
    // Time each step for the next draw's estimates ("waiting" isn't the panel's time).
    std::map<std::string, long long> took;
    std::string step;
    long long step_at = started;
    auto enter = [&](const std::string& next) {
        const long long now = now_ms();
        if (!step.empty() && step != "waiting") took[step] += now - step_at;
        step = next;
        step_at = now;
        if (next != "done") report(path, next, started);
    };
    try {
        fs::create_directories(state_dir());
#ifdef __linux__
        struct UniqueFd {
            int fd = -1;
            ~UniqueFd() {
                if (fd >= 0) close(fd);
            }
        } lock{open((state_dir() / "lock").c_str(), O_CREAT | O_RDWR, 0644)};
        if (lock.fd >= 0 && flock(lock.fd, LOCK_EX | LOCK_NB) != 0) {  // another draw is running
            enter("waiting");
            flock(lock.fd, LOCK_EX);
        }
        // Waking the panel takes seconds and needs nothing from the photo, so the photo is
        // fetched (often over Wi-Fi) and rendered meanwhile. Both count as "setup": the step
        // ends when the later of the two does, and "render" is no time of its own.
        enter("setup");
        took["render"] = 0;
        auto t = Clock::now();
        Frame f;
        {
            std::future<Frame> rendering = std::async(std::launch::async, [&] { return render_once(path, s); });
            Panel panel;
            panel.setup();
            f = rendering.get();
            panel.draw(to_panel(f, s.flip), [&](const char* name) { enter(name); });
        }
        fprintf(stderr, "panel refreshed in %.1fs\n", since(t));
#else
        enter("render");
        Frame f = render_once(path, s);
#endif
        {  // the web page's picture of the panel: the stored render itself, under a second name
            const fs::path tmp = state_dir() / "current.png.tmp";
            std::error_code ec;
            fs::remove(tmp, ec);
            if (!f.stored.empty()) fs::create_hard_link(f.stored, tmp, ec);
            if (f.stored.empty() || ec) write_preview(tmp.string(), f.idx, f.w, f.h, s.saturation);
            fs::rename(tmp, state_dir() / "current.png");
            fs::remove(tmp, ec);  // renaming one name of a file onto another name of it leaves both
        }
        std::ofstream(state_dir() / "current") << path << '\n' << rotation_of(path) << '\n';
        enter("done");
#ifdef __linux__  // only real panel draws are worth remembering
        {
            std::ofstream t(state_dir() / "timings");
            for (const char* k : {"render", "setup", "send", "refresh"})
                if (took.count(k)) t << k << '=' << took[k] << '\n';
        }
#endif
        report(path, "done", started);
    } catch (const std::exception& e) {
        report(path, "error", started, e.what());
        throw;
    }
}

// What's on the panel and the rotation it was drawn with.
std::pair<std::string, int> showing() {
    std::ifstream f(state_dir() / "current");
    std::string path;
    int deg = 0;
    std::getline(f, path);
    f >> deg;
    return {path, deg};
}

// Set by the slideshow service: it lives for months, so it must stay small.
bool g_draw_in_child = false;

// Draws `path`. The service does it in a forked child: the tens of MB a render touches, the
// threads and the code pages all go back to the system when the child exits, and the service
// itself stays under 1 MB. The CLI (one draw, then exit) draws in place.
void display(const std::string& path, const Settings& s) {
#ifdef __linux__
    int fd[2];
    if (g_draw_in_child && pipe(fd) == 0) {
        fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            close(fd[0]);
            int code = 0;
            try {
                draw_here(path, s);
            } catch (const std::exception& e) {
                const std::string why = e.what();
                if (write(fd[1], why.data(), why.size()) < 0) {}
                code = 1;
            }
            fflush(nullptr);
            _exit(code);
        }
        close(fd[1]);
        if (child > 0) {
            std::string why;
            char buf[256];
            for (ssize_t n; (n = read(fd[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR);)
                if (n > 0) why.append(buf, size_t(n));
            close(fd[0]);
            int status = 0;
            while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
            throw std::runtime_error(!why.empty() ? why : "the draw stopped unexpectedly");
        }
        close(fd[0]);  // could not fork: draw here
    }
#endif
    draw_here(path, s);
}

bool is_image(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    return ext == ".jpg" || ext == ".jpeg" || ext == ".png";
}

// Every image under dir, path -> mtime.
std::map<std::string, fs::file_time_type> list_images(const fs::path& dir) {
    std::map<std::string, fs::file_time_type> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (it->path().filename().string()[0] == '.') {
            if (it->is_directory()) it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec) && is_image(it->path())) out[it->path().string()] = it->last_write_time(ec);
    }
    return out;
}

std::set<std::string> load_seen() {
    std::set<std::string> seen;
    std::ifstream f(state_dir() / "seen");
    for (std::string line; std::getline(f, line);)
        if (!line.empty()) seen.insert(line);
    return seen;
}

void save_seen(const std::set<std::string>& seen) {
    fs::create_directories(state_dir());
    fs::path tmp = state_dir() / "seen.tmp";
    {
        std::ofstream f(tmp);
        for (auto& s : seen) f << s << '\n';
    }
    fs::rename(tmp, state_dir() / "seen");
}

// Seconds since anything was last drawn (by any `blot` process).
double since_last_shown() {
    std::error_code ec;
    auto t = fs::last_write_time(state_dir() / "current", ec);
    if (ec) return 1e9;
    return std::chrono::duration<double>(fs::file_time_type::clock::now() - t).count();
}

// Show `path` and record it as seen. Unreadable files are marked seen so they
// don't block the rotation.
bool show_and_mark(const std::string& path, const Settings& s) {
    auto seen = load_seen();
    seen.insert(path);
    save_seen(seen);
    try {
        display(path, s);
        return true;
    } catch (const std::exception& e) {
        fprintf(stderr, "skipping %s: %s\n", path.c_str(), e.what());
        return false;
    }
}

// Random photo not shown since the last full pass through the folder.
void next(const Settings& s) {
    static std::mt19937 rng(std::random_device{}());
    for (int tries = 0; tries < 5; tries++) {
        auto files = list_images(s.folder);
        if (files.empty()) {
            fprintf(stderr, "no images in %s\n", s.folder.c_str());
            return;
        }
        auto seen = load_seen();
        std::vector<std::string> unseen;
        for (auto& [p, _] : files)
            if (!seen.count(p)) unseen.push_back(p);
        if (unseen.empty()) {  // full pass done: start over
            save_seen({});
            for (auto& [p, _] : files) unseen.push_back(p);
        }
        std::uniform_int_distribution<size_t> pick(0, unseen.size() - 1);
        if (show_and_mark(unseen[pick(rng)], s)) return;
    }
}

// The slideshow. Settings are re-read whenever the config or state changes, so edits
// (by hand, scp or the web page) apply right away; the folder is only listed
// every `scan` seconds.
// At boot the clock is wrong until the first time sync, and a jump right after
// starting would trigger a needless draw. With systemd-timesyncd running, wait
// for its first sync (it creates /run/systemd/timesync/synchronized), at most
// a minute so an unreachable time server can't stall the frame.
void wait_for_time_sync() {
    const fs::path dir = "/run/systemd/timesync";
    if (!fs::exists(dir) || fs::exists(dir / "synchronized")) return;
    fprintf(stderr, "waiting for time sync\n");
    auto start = Clock::now();
    while (!fs::exists(dir / "synchronized") && since(start) < 60) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    fprintf(stderr, fs::exists(dir / "synchronized") ? "time synced after %.0fs\n" : "no time sync after %.0fs, starting anyway\n",
            since(start));
}

// The slideshow sleeps until something it acts on happens, not a second at a time: a file
// changing in the state or config folder (settings, rotations, another `blot` drawing or
// deleting), or the time of the next folder check or slide. Off Linux, or if the watch can't
// be set up, it naps a second as before.
class Waker {
public:
    Waker() {
#ifdef __linux__
        fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (fd_ < 0) return;
        const uint32_t mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE;
        std::error_code ec;
        fs::create_directories(state_dir(), ec);
        const bool ok = inotify_add_watch(fd_, state_dir().c_str(), mask) >= 0 &&
                        inotify_add_watch(fd_, config_path().parent_path().c_str(), mask) >= 0;
        if (!ok) {
            close(fd_);
            fd_ = -1;
        }
#endif
    }
    ~Waker() {
        if (fd_ >= 0) close(fd_);
    }
    Waker(const Waker&) = delete;
    Waker& operator=(const Waker&) = delete;

    // Sleep up to `seconds`, less if a watched file changes.
    void wait(double seconds) {
#ifdef __linux__
        if (fd_ >= 0) {
            pollfd p{fd_, POLLIN, 0};
            if (poll(&p, 1, int(std::clamp(seconds, 0.0, 3600.0) * 1000)) > 0) {
                // A change is usually several writes: let them land, then take them as one.
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                char buf[4096];
                while (read(fd_, buf, sizeof buf) > 0) {
                }
            }
            return;
        }
#endif
        std::this_thread::sleep_for(std::chrono::duration<double>(std::min(seconds, 1.0)));
    }

private:
    int fd_ = -1;
};

void run() {
    wait_for_time_sync();
    std::string folder;
    std::map<std::string, fs::file_time_type> known;
    auto last_scan = Clock::now();
    fs::file_time_type config_mtime{};
    std::string look;  // settings that change how the current photo is drawn
    g_draw_in_child = true;
    Waker waker;
    double nap = 0;  // how long the next sleep may last if nothing changes
    for (;; waker.wait(nap)) {
        nap = 1;
        std::error_code ec;
        auto mtime = fs::last_write_time(config_path(), ec);
        bool changed = !ec && mtime != config_mtime;
        std::vector<std::string> errors;
        Settings s = load_settings(changed ? &errors : nullptr);
        if (changed) {
            config_mtime = mtime;
            fprintf(stderr, "config %s: folder=%s interval=%d scan=%d fit=%s saturation=%.2f orientation=%s flip=%d\n",
                    config_path().c_str(), s.folder.c_str(), s.interval, s.scan, s.fit.c_str(), s.saturation,
                    s.orientation.c_str(), s.flip);
            for (auto& e : errors) fprintf(stderr, "%s\n", e.c_str());

            // Redraw what's showing so the panel matches the new orientation, fit, etc.
            std::string now = s.orientation + (s.flip ? " flipped " : " ") + s.fit + " " + std::to_string(s.saturation);
            if (!look.empty() && now != look) {
                auto [path, _] = showing();
                if (!path.empty() && fs::exists(path)) {
                    fprintf(stderr, "redrawing %s (%s)\n", path.c_str(), now.c_str());
                    try {
                        display(path, s);
                    } catch (const std::exception& e) {
                        fprintf(stderr, "redraw failed: %s\n", e.what());
                    }
                }
            }
            look = now;
        }
        // The photo on the panel was rotated or deleted (from the web page or CLI).
        if (auto [path, deg] = showing(); !path.empty()) {
            std::error_code ex;
            if (!fs::exists(path, ex) && !ex) {
                fprintf(stderr, "%s is gone, moving on\n", path.c_str());
                if (s.mode == "single") {
                    s.mode = "folder";
                    save_state(s);
                }
                next(s);
                continue;
            }
            if (rotation_of(path) != deg) {
                fprintf(stderr, "redrawing %s rotated %d\n", path.c_str(), rotation_of(path));
                try {
                    display(path, s);
                } catch (const std::exception& e) {
                    fprintf(stderr, "redraw failed: %s\n", e.what());
                }
            }
        }
        if (s.folder != folder) {  // new folder: its existing photos aren't "new"
            folder = s.folder;
            known = list_images(folder);
            last_scan = Clock::now();
            fprintf(stderr, "watching %s: %zu images\n", folder.c_str(), known.size());
        }
        if (s.mode == "single") {
            nap = 300;  // nothing to do until a file changes; the photo is checked now and then
            continue;
        }

        if (s.scan > 0 && since(last_scan) >= s.scan) {
            last_scan = Clock::now();
            auto cur = list_images(folder);
            std::string newest;
            fs::file_time_type newest_t{};
            for (auto& [p, t] : cur)
                if (!known.count(p) && (newest.empty() || t > newest_t)) newest = p, newest_t = t;
            if (!newest.empty()) {
                std::this_thread::sleep_for(std::chrono::seconds(2));  // let the upload finish
                cur = list_images(folder);
            }
            known = cur;
            if (!newest.empty()) {
                fprintf(stderr, "new: %s\n", newest.c_str());
                show_and_mark(newest, s);
                continue;
            }
        }
        if (since_last_shown() >= s.interval) {
            next(s);
            continue;
        }
        // Until the next slide or folder check, whichever is first. Never long: the clock the
        // slides go by can be set while asleep.
        nap = s.interval - since_last_shown();
        if (s.scan > 0) nap = std::min(nap, s.scan - since(last_scan));
        nap = std::clamp(nap, 1.0, 300.0);
    }
}

int usage() {
    fprintf(stderr,
            "usage: blot <command>\n"
            "  show <file>              show one photo and stop the slideshow\n"
            "  next                     resume the slideshow with the next photo\n"
            "  run                      slideshow service: rotate, and show new photos\n"
            "  set key=value...         change config values (see below)\n"
            "  status                   print settings and what's showing\n"
            "  check                    validate the config file\n"
            "  preview <file> <out.png> render to a PNG instead of the panel\n"
            "  thumb <file> <out.jpg>   small JPEG for the web page\n"
            "  rotate <file> [cw|ccw|0|90|180|270]  turn a photo (default cw); the file isn't changed\n"
            "  delete <file>            move a photo into .deleted/ in its folder\n"
            "config (%s, or $BLOT_CONFIG):\n"
            "  folder=<dir>             photos to rotate through (default /var/lib/blot/photos)\n"
            "  interval=<seconds>       time per photo (default 300, min 30)\n"
            "  scan=<seconds>           how often to check for new photos; 0 = off (default 30)\n"
            "  fit=blur|crop            fit over a blurred background, or fill and crop\n"
            "  saturation=<0..1>        colour saturation (default 0.5)\n"
            "  orientation=landscape|portrait  how the frame hangs (default landscape)\n"
            "  flip=0|1                 frame is mounted upside down\n",
            config_path().c_str());
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::vector<std::string> args(argv + 1, argv + argc);
        if (args.empty()) return usage();
        const std::string& cmd = args[0];
        std::vector<std::string> errors;
        Settings s = load_settings(&errors);
        if (cmd == "show" && args.size() == 2) {
            s.mode = "single";
            s.single = fs::absolute(args[1]).string();
            save_state(s);
            display(s.single, s);
        } else if ((cmd == "next" || cmd == "resume") && args.size() == 1) {
            s.mode = "folder";
            save_state(s);
            next(s);
        } else if (cmd == "run" && args.size() == 1) {
            run();
        } else if (cmd == "set" && args.size() >= 2) {
            for (size_t i = 1; i < args.size(); i++)
                if (!is_config_key(args[i]) || !apply_setting(s, args[i])) throw std::runtime_error("bad setting: " + args[i]);
            save_config(s);
        } else if (cmd == "check" && args.size() == 1) {
            for (auto& e : errors) fprintf(stderr, "%s\n", e.c_str());
            printf("%s", format_settings(s).c_str());
            return errors.empty() ? 0 : 1;
        } else if (cmd == "status" && args.size() == 1) {
            printf("%sshowing=%s\n", format_settings(s).c_str(), showing().first.c_str());
        } else if (cmd == "rotate" && (args.size() == 2 || args.size() == 3)) {
            const std::string path = fs::absolute(args[1]).string();
            if (!fs::is_regular_file(path)) throw std::runtime_error("no such photo: " + path);
            const std::string how = args.size() == 3 ? args[2] : "cw";
            auto r = load_rotations();
            int deg = r.count(path) ? r[path] : 0;
            if (how == "cw") deg += 90;
            else if (how == "ccw") deg += 270;
            else if (how == "0" || how == "90" || how == "180" || how == "270") deg = std::stoi(how);
            else return usage();
            r[path] = deg % 360;
            if (!r[path]) r.erase(path);
            save_rotations(r);
            printf("%d\n", deg % 360);
        } else if (cmd == "delete" && args.size() == 2) {
            // Into a hidden .deleted folder beside the photo, which the slideshow skips.
            const fs::path path = fs::absolute(args[1]);
            if (!fs::is_regular_file(path)) throw std::runtime_error("no such photo: " + path.string());
            const fs::path bin = path.parent_path() / ".deleted";
            fs::create_directories(bin);
            fs::path dest = bin / path.filename();
            for (int i = 1; fs::exists(dest); i++)
                dest = bin / (path.stem().string() + "-" + std::to_string(i) + path.extension().string());
            fs::rename(path, dest);
            auto r = load_rotations();
            if (r.erase(path.string())) save_rotations(r);
            auto seen = load_seen();
            seen.erase(path.string());
            save_seen(seen);  // always written: the change in the state folder wakes the slideshow
            printf("%s\n", dest.c_str());
        } else if (cmd == "rotation" && args.size() == 2) {
            printf("%d\n", rotation_of(fs::absolute(args[1]).string()));
        } else if (cmd == "thumb" && args.size() == 3) {
            // Longest side 480 px. Loading at >= 360 px lets the JPEG decoder downscale 8x.
            Image img = load_rotated(fs::absolute(args[1]).string(), 360, 360);
            double k = 480.0 / std::max(img.w, img.h);
            if (k < 1)
                img = resize(img, std::max(1, int(std::floor(img.w * k + 0.5))),
                             std::max(1, int(std::floor(img.h * k + 0.5))));
            std::string tmp = args[2] + ".tmp";
            write_jpeg(tmp, img, 80);
            fs::rename(tmp, args[2]);
        } else if (cmd == "preview" && args.size() == 3) {
            Frame f = render(args[1], s);
            write_preview(args[2], f.idx, f.w, f.h, s.saturation);
        } else {
            return usage();
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "blot: %s\n", e.what());
        return 1;
    } catch (...) {
        fprintf(stderr, "blot: unknown error\n");
        return 1;
    }
    return 0;
}
