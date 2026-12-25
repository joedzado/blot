#include <revet/htmx.hpp>
#include <revet/web.hpp>

namespace {

// Show one photo from the folder and stop the slideshow. Sent by htmx from the photo grid;
// the drawing dialog reports progress, so there is nothing to swap.
auto render_post(const web::Request& req) -> web::Response {
    const auto st = frame::status();
    const auto path = frame::photo_path(st.s.folder, req.form.get("f"));
    if (path.empty()) {
        return toast_only("That photo isn't in the folder.", true);
    }
    if (!frame::draw({"show", path.string()})) {
        return toast_only("The frame is still busy with earlier requests. Try again in a minute.", true);
    }
    return {.status = web::status::no_content};
}

} // namespace
