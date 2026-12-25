#include <revet/web.hpp>

namespace {

// The dithered image the panel is showing, as written by `blot`. The page asks for it with the
// file's time in the URL (?t=), so that address never changes its bytes and is cached for good.
auto render_get(const web::Request& req) -> web::Response {
    std::string png = frame::read_file(frame::state_dir() / "current.png");
    if (png.empty()) {
        return {.body = "Not Found", .content_type = "text/plain", .status = web::status::not_found};
    }
    web::Response resp{.body = std::move(png), .content_type = "image/png"};
    resp.headers["Cache-Control"] = req.query.get("t").empty() ? "no-cache" : "private, max-age=31536000, immutable";
    return resp;
}

} // namespace
