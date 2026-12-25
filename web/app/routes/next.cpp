#include <revet/htmx.hpp>
#include <revet/web.hpp>

namespace {

// Resume the slideshow with the next photo.
auto render_post(const web::Request& req) -> web::Response {
    const bool started = frame::draw({"next"});
    if (htmx::is_request(req)) {
        // The drawing dialog reports progress; nothing to swap.
        return started ? web::Response{.status = web::status::no_content}
                       : toast_only("The frame is still busy with earlier requests. Try again in a minute.", true);
    }
    return web::redirect(urls::index)
        .flash(started
                   ? Toast{.message = "Drawing the next photo. The panel takes about 30 seconds.", .kind = "success"}
                   : Toast{.message = "The frame is still busy with earlier requests.", .kind = "error"});
}

} // namespace
