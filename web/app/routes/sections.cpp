#include <revet/web.hpp>

namespace {

// The two parts of the page a finished draw changes, for the page to swap in place (frame.js):
// Now showing as the response, the photo grid alongside it.
auto render_get(const web::Request& req) -> web::Response {
    const auto st = frame::status();
    return web::to_response(html::fragment(now_showing(req, st, false), photo_grid(st, true)));
}

} // namespace
