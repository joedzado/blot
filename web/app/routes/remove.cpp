#include <revet/web.hpp>

namespace {

// Delete a photo: `blot delete` moves it into .deleted/ in the photo folder, so it can be recovered.
// The slideshow moves on if it was showing. Answers with nothing (which removes the tile) plus the
// new photo count.
auto render_post(const web::Request& req) -> web::Response {
    const auto st = frame::status();
    const auto path = frame::photo_path(st.s.folder, req.form.get("f"));
    if (path.empty() || !frame::blot({"delete", path.string()})) {
        return toast_only("Couldn't delete that photo.", true);
    }
    const auto left = frame::photos(st.s.folder);
    frame::prune_thumbs(st.s.folder, left, frame::rotations());
    return web::to_response(photo_count(left.size(), true));
}

} // namespace
