#include <charconv>
#include <revet/htmx.hpp>
#include <revet/web.hpp>

namespace {

// Save settings with `blot set`, which validates them. From htmx: the form again with the values
// as saved, the result as a message, and Now showing (its countdown follows the interval).
auto render_post(const web::Request& req) -> web::Response {
    const bool hx = htmx::is_request(req);
    const auto fail = [&](std::string message) -> web::Response {
        if (hx) {
            return toast_only(message, true);
        }
        return web::redirect(urls::index).flash(Toast{.message = std::move(message), .kind = "error"});
    };
    const std::string folder = req.form.get("folder");
    std::error_code ec;
    if (!std::filesystem::is_directory(folder, ec)) {
        return fail(std::format("{} isn't a folder on the frame.", folder));
    }
    int interval_min = 0;
    const std::string minutes = req.form.get("interval_min");
    std::from_chars(minutes.data(), minutes.data() + minutes.size(), interval_min);
    interval_min = std::clamp(interval_min, 1, 24 * 60 * 365);

    const bool ok = frame::blot({
        "set",
        "folder=" + folder,
        std::format("interval={}", interval_min * 60),
        "scan=" + req.form.get("scan"),
        "fit=" + req.form.get("fit"),
        "saturation=" + req.form.get("saturation"),
        "orientation=" + req.form.get("orientation"),
        std::string("flip=") + (req.form.get("flip") == "1" ? "1" : "0"),
    });
    if (!ok) {
        return fail("Some settings were invalid and weren't saved.");
    }
    if (!hx) {
        return web::redirect(urls::index).flash(Toast{.message = "Settings saved.", .kind = "success"});
    }
    const auto st = frame::status();
    return web::to_response(
        html::fragment(settings_form(req, st), toast("Settings saved.", false, true), now_showing(req, st, true)));
}

} // namespace
