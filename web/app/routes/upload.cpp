#include <revet/htmx.hpp>
#include <revet/upload.hpp>

namespace {

auto route_guards() -> std::vector<web::Middleware> {
    return {
        uploads::allow({
            .validated_dir = std::filesystem::path(uploads::files::validated_dir),
            .types = {web::FileType::jpeg, web::FileType::png},
            .check_magic = true,
        }),
    };
}

// Move uploads into the photo folder; optionally show the first one. From htmx (the form and
// photos dropped on the page): the Photos section with the new list, and the result as a message.
auto render_post(const web::Request& req) -> web::Response {
    const bool hx = htmx::is_request(req);
    const auto& files = web::Context::current().files;
    if (files.empty()) {
        return hx ? toast_only("No photos were sent.", true) : web::redirect(urls::index);
    }

    const auto st = frame::status();
    const std::filesystem::path folder = st.s.folder;
    std::vector<std::filesystem::path> saved;
    std::string failed;
    for (const auto& f : files) {
        // Never overwrite: IMG_0001.jpeg -> IMG_0001-1.jpeg
        auto dest = folder / f.filename;
        for (int i = 1; std::filesystem::exists(dest); i++) {
            dest = folder / std::format("{}-{}{}", f.path.stem().string(), i, f.path.extension().string());
        }
        // The folder is usually a network share, so copy rather than rename.
        std::error_code ec;
        std::filesystem::copy_file(f.path, dest, ec);
        std::error_code ignored;
        std::filesystem::remove(f.path, ignored);
        if (ec) {
            failed = ec.message();
        } else {
            saved.push_back(std::move(dest));
        }
    }
    std::string msg;
    if (saved.empty()) {
        msg = std::format("Couldn't save to {}: {}", folder.string(), failed);
        return hx ? toast_only(msg, true) : web::redirect(urls::index).flash(Toast{.message = msg, .kind = "error"});
    }
    msg = saved.size() == 1 ? std::format("Added {}.", saved.front().filename().string())
                            : std::format("Added {} photos.", saved.size());
    if (req.form.get("show_now") == "1") {
        msg += frame::draw({"show", saved.front().string()}) ? " Drawing it now; the panel takes about 30 seconds."
                                                             : " The frame is busy, so it wasn't drawn.";
    }
    if (!failed.empty()) {
        msg += std::format(" Some files failed: {}", failed);
    }
    if (!hx) {
        return web::redirect(urls::index).flash(Toast{.message = msg, .kind = failed.empty() ? "success" : "error"});
    }
    return web::to_response(html::fragment(photo_grid(st, false), toast(msg, !failed.empty(), true)));
}

} // namespace
