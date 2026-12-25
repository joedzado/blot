#include <revet/web.hpp>

namespace {

// Turn a photo 90° clockwise. Only the rotation is recorded; the file isn't changed. The slideshow
// redraws if it's the photo on the panel. Answers with the photo's updated grid tile.
auto render_post(const web::Request& req) -> web::Response {
    const auto st = frame::status();
    const std::string name = req.form.get("f");
    const auto path = frame::photo_path(st.s.folder, name);
    if (path.empty() || !frame::blot({"rotate", path.string(), "cw"})) {
        return toast_only("Couldn't rotate that photo.", true);
    }
    std::error_code ec;
    const frame::Photo photo{.name = name, .mtime = frame::ticks(std::filesystem::last_write_time(path, ec))};
    const auto rot = frame::rotations();
    frame::prune_thumbs(st.s.folder, frame::photos(st.s.folder), rot); // the old rotation's thumbnail
    return web::to_response(photo_tile(photo, frame::rotation_of(rot, path), st.showing == path.string()));
}

} // namespace
