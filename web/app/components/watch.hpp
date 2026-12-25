#pragma once
// Tells when a file in a folder is replaced, without polling: inotify on Linux. Elsewhere (a Mac
// running the page for development) there is no watch and the caller looks at the file's time.
#include <array>
#include <filesystem>
#include <string_view>

#ifdef __linux__
#include <revet/c_api.hpp>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace frame {

class FolderWatch {
public:
#ifdef __linux__
    // Programs here replace a file by renaming a new one over it, or write it in place.
    explicit FolderWatch(const std::filesystem::path& dir) : fd_(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) {
        if (fd_.valid() && inotify_add_watch(fd_.get(), dir.c_str(), IN_MOVED_TO | IN_CLOSE_WRITE) < 0) {
            fd_ = web::c_api::UniqueFd{};
        }
    }
    // A descriptor that turns readable when something in the folder changed; -1 with no watch.
    [[nodiscard]] auto fd() const noexcept -> int {
        return fd_.get();
    }
    // Read what happened since the last call: true if the file called `name` was replaced.
    [[nodiscard]] auto changed(std::string_view name) const -> bool {
        bool hit = false;
        alignas(inotify_event) std::array<char, 4096> buf{};
        for (ssize_t n = 0; (n = ::read(fd_.get(), buf.data(), buf.size())) > 0;) {
            for (ssize_t at = 0; at < n;) {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the kernel's record layout
                const auto* ev = reinterpret_cast<const inotify_event*>(buf.data() + at);
                hit = hit || (ev->len > 0 && name == static_cast<const char*>(ev->name));
                at += static_cast<ssize_t>(sizeof(inotify_event)) + static_cast<ssize_t>(ev->len);
            }
        }
        return hit;
    }

private:
    web::c_api::UniqueFd fd_;
#else
    explicit FolderWatch(const std::filesystem::path& /*dir*/) {}
    [[nodiscard]] auto fd() const noexcept -> int {
        return -1;
    }
    [[nodiscard]] auto changed(std::string_view /*name*/) const -> bool {
        return false;
    }
#endif
};

} // namespace frame
