#include <revet/web.hpp>

namespace {

// A photo from the folder, by bare filename: /photo?f=IMG_0001.jpeg
// With &thumb=1, its thumbnail (frame.hpp), made on first request. The grid asks for thumbnails
// with the photo's time and rotation in the URL (&v=, &r=), so that address never changes its
// bytes and is cached for good.
auto render_get(const web::Request& req) -> web::Response {
    const auto st = frame::status();
    auto path = frame::photo_path(st.s.folder, req.query.get("f"));
    if (path.empty()) {
        return {.body = "Not Found", .content_type = "text/plain", .status = web::status::not_found};
    }
    bool versioned = false;
    if (req.query.get("thumb") == "1") {
        std::error_code ec;
        const auto mtime = frame::ticks(std::filesystem::last_write_time(path, ec));
        const auto dir = frame::state_dir() / "thumbs";
        const auto thumb =
            dir / frame::thumb_name(path.filename().string(), mtime, frame::rotation_of(frame::rotations(), path));
        if (!std::filesystem::exists(thumb, ec)) {
            std::filesystem::create_directories(dir, ec);
            (void)frame::blot({"thumb", path.string(), thumb.string()});
        }
        if (std::filesystem::exists(thumb, ec)) {
            path = thumb; // else fall back to the full photo
            versioned = !req.query.get("v").empty();
        }
    }
    web::Response resp{.body = frame::read_file(path),
                       .content_type = path.extension() == ".png" ? "image/png" : "image/jpeg"};
    resp.headers["Cache-Control"] = versioned ? "private, max-age=31536000, immutable" : "private, max-age=86400";
    return resp;
}

} // namespace
