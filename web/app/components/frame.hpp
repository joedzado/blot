#pragma once
// Glue between the web page and `blot`. Settings and state are read in-process with the CLI's own
// reader (src/settings.cpp); every change goes through the `blot` CLI, so validation lives in one place.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <revet/log.hpp>
#include <revet/proc.hpp>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../../../src/settings.h"

namespace frame {

inline auto blot_bin() -> const std::string& {
    static const std::string bin = [] {
        const char* b = std::getenv("BLOT_BIN");
        return std::string(b != nullptr ? b : "/usr/local/bin/blot");
    }();
    return bin;
}

inline auto state_dir() -> const std::filesystem::path& {
    static const std::filesystem::path dir = ::state_dir();
    return dir;
}

namespace detail {
inline auto run(std::vector<std::string> args, std::chrono::seconds timeout) -> bool {
    args.insert(args.begin(), blot_bin());
    // `blot` prints a line or two; keep its last words for the log when it fails.
    const auto r =
        web::proc::run(args, {.timeout = timeout, .max_output_bytes = 16 * 1024, .max_err_bytes = 16 * 1024});
    if (!r.ok()) {
        const std::string_view err = r.err;
        web::log::warn("blot {} failed ({}): {}", args.size() > 1 ? args[1] : "", r.code,
                       err.substr(err.size() > 300 ? err.size() - 300 : 0));
    }
    return r.ok();
}
} // namespace detail

// Run `blot args...` and wait for it: true if it succeeded.
inline auto blot(std::vector<std::string> args) -> bool {
    return detail::run(std::move(args), std::chrono::seconds(60));
}

// Start a draw (`blot show`, `blot next`) without waiting: the panel takes ~40 s and the page follows
// it through /progress. Draws queue on the panel lock; at most `max_draws` may be running or waiting,
// so a burst of taps cannot pile up processes. False when the queue is full.
inline auto draw(std::vector<std::string> args) -> bool {
    static constexpr int max_draws = 4;
    static std::atomic<int> pending{0};
    if (pending.fetch_add(1) >= max_draws) {
        pending.fetch_sub(1);
        return false;
    }
    std::thread([args = std::move(args)]() mutable {
        (void)detail::run(std::move(args), std::chrono::seconds(600));
        pending.fetch_sub(1);
    }).detach();
    return true;
}

struct Status {
    Settings s;
    std::string showing; // path of the photo on the panel, empty before the first draw
};

inline auto status() -> Status {
    Status st{.s = load_settings(), .showing = {}};
    std::ifstream f(state_dir() / "current");
    std::getline(f, st.showing);
    return st;
}

inline auto is_image(const std::filesystem::path& p) -> bool {
    std::string ext = p.extension().string();
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return ext == ".jpg" || ext == ".jpeg" || ext == ".png";
}

struct Photo {
    std::string name;       // bare filename inside the folder
    std::int64_t mtime = 0; // file clock ticks: a version for its thumbnail
};

inline auto ticks(std::filesystem::file_time_type t) -> std::int64_t {
    return static_cast<std::int64_t>(t.time_since_epoch().count());
}

// Photos directly in the folder, newest first.
inline auto photos(const std::filesystem::path& folder) -> std::vector<Photo> {
    std::vector<Photo> found;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(folder, ec)) {
        std::string name = e.path().filename().string();
        if (name.starts_with('.') || !e.is_regular_file(ec) || !is_image(e.path())) {
            continue;
        }
        found.push_back({.name = std::move(name), .mtime = ticks(e.last_write_time(ec))});
    }
    std::ranges::sort(found, std::greater{}, &Photo::mtime);
    return found;
}

// Resolve a bare filename inside the folder; empty if it isn't one of its photos.
inline auto photo_path(const std::filesystem::path& folder, std::string_view name) -> std::filesystem::path {
    if (name.empty() || name.contains('/') || name.contains('\0') || name.starts_with('.')) {
        return {};
    }
    auto p = folder / name;
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec) && is_image(p) ? p : std::filesystem::path{};
}

// Clockwise degrees the user turned each photo, from `blot rotate` ("degrees path" lines).
inline auto rotations() -> std::map<std::string, int> {
    std::map<std::string, int> out;
    std::ifstream f(state_dir() / "rotations");
    int deg = 0;
    std::string path;
    while (f >> deg && std::getline(f >> std::ws, path)) {
        out[path] = deg;
    }
    return out;
}

inline auto rotation_of(const std::map<std::string, int>& rot, const std::filesystem::path& p) -> int {
    const auto it = rot.find(p.string());
    return it == rot.end() ? 0 : it->second;
}

// Stable element id for a photo's grid tile (filenames can hold any character).
inline auto tile_id(std::string_view name) -> std::string {
    std::uint64_t h = 1469598103934665603ULL; // FNV-1a
    for (const unsigned char c : name) {
        h = (h ^ c) * 1099511628211ULL;
    }
    return std::format("tile-{:016x}", h);
}

inline auto read_file(const std::filesystem::path& p) -> std::string {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) {
        return {};
    }
    std::string out(static_cast<std::size_t>(f.tellg()), '\0');
    f.seekg(0);
    f.read(out.data(), static_cast<std::streamsize>(out.size()));
    return out;
}

// ── Thumbnails ────────────────────────────────────────────────────────────────
// ~480 px JPEGs made by `blot thumb`, kept in $BLOT_STATE/thumbs. The name holds the photo's
// name, modification time and rotation, so a changed photo gets a new thumbnail.

inline auto thumb_name(std::string_view name, std::int64_t mtime, int deg) -> std::string {
    return std::format("{}.{}.r{}.jpg", name, mtime, deg);
}

// Remove every thumbnail that no longer matches a photo in the folder (deleted, replaced or
// rotated since), so the cache holds one file per photo and no more. `listed` and `rot` are the
// folder's photos and rotations as the caller already read them.
inline void prune_thumbs(const std::filesystem::path& folder, const std::vector<Photo>& listed,
                         const std::map<std::string, int>& rot) {
    std::set<std::string, std::less<>> keep;
    for (const auto& p : listed) {
        keep.insert(thumb_name(p.name, p.mtime, rotation_of(rot, folder / p.name)));
    }
    std::error_code ec;
    const auto now = std::filesystem::file_time_type::clock::now();
    for (const auto& e : std::filesystem::directory_iterator(state_dir() / "thumbs", ec)) {
        const std::string name = e.path().filename().string();
        if (keep.contains(name)) {
            continue;
        }
        // A .tmp is a thumbnail `blot thumb` is still writing, unless it is old: then it was abandoned.
        if (name.ends_with(".tmp") && now - e.last_write_time(ec) < std::chrono::hours(1)) {
            continue;
        }
        std::filesystem::remove(e.path(), ec);
    }
}

// The same, at most once every ten minutes: for the page view, which has the listing in hand.
inline void prune_thumbs_sometimes(const std::filesystem::path& folder, const std::vector<Photo>& listed,
                                   const std::map<std::string, int>& rot) {
    static std::atomic<std::int64_t> next{0};
    const auto now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (auto due = next.load(); now >= due && next.compare_exchange_strong(due, now + 600)) {
        prune_thumbs(folder, listed, rot);
    }
}

} // namespace frame
