#include <revet/web.hpp>

namespace {

auto render_get(const web::Request& req, web::Flash<Toast> flash) -> web::Response {
    const auto st = frame::status();
    return layout_main(
        req, "Photo frame",
        html::fragment(flash ? toast(flash->message, flash->kind == "error", false) : toast({}, false, false),
                       now_showing(req, st, false), photo_grid(st, false), upload_form(req), settings_form(req, st)));
}

} // namespace
