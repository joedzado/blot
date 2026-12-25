#include "styles.hpp"

#include "routes.hpp"

#include <revet/csrf.hpp>
#include <revet/htmx.hpp>
#include <revet/sanitize.hpp>
#include <revet/web.hpp>

#include "frame.hpp"

namespace {

constexpr std::string_view delete_question = "Delete this photo? It moves to .deleted in the photo folder.";

// A button that posts a photo's filename as `f` with htmx (which sends a button's own name and value).
auto photo_button(std::string_view url, const std::string& name) -> html::Node {
    return html::fragment(htmx::attr::post(url), html::attr.name("f"), html::attr.value(name));
}

} // namespace

// A message at the top of the page. With `oob`, htmx puts it there alongside whatever else a
// response swaps. Success messages fade on their own (see app.css); errors stay until the next one.
[[revet::export]]
auto toast(std::string_view message, bool error, bool oob) -> html::Node {
    return html::div{
        html::attr.id("toast"),
        html::attr("role", "status"),
        oob ? htmx::attr::swap_oob() : html::Node{},
        message.empty() ? html::Node{}
                        : html::Node{html::div{
                              styles::toast,
                              error ? styles::toast_error : html::Node{},
                              std::string(message),
                          }},
    };
}

// A response that only shows a message: nothing else on the page changes.
[[revet::export]]
auto toast_only(std::string_view message, bool error) -> web::Response {
    auto resp = web::to_response(toast(message, error, true));
    htmx::reswap(resp, "none");
    return resp;
}

[[revet::export]]
auto photo_count(std::size_t n, bool oob) -> html::Node {
    return html::h2{html::attr.id("photo-count"), oob ? htmx::attr::swap_oob() : html::Node{},
                    std::format("Photos ({})", n)};
}

// One photo in the grid: tap to show it; rotate and delete in the corners. The grid sets the
// target (this tile) and the swap for all of them: rotate swaps in a new tile, delete removes it.
[[revet::export]]
auto photo_tile(const frame::Photo& p, int deg, bool current) -> html::Node {
    const std::string thumb = std::format("{}?f={}&thumb=1&v={}&r={}", std::string_view(urls::photo),
                                          sanitize::url_encode(p.name), p.mtime, deg);
    return html::div{
        styles::tile,
        html::attr.id(frame::tile_id(p.name)),
        html::button{
            styles::thumb,
            current ? html::Node{styles::thumb_current} : html::Node{},
            photo_button(urls::show, p.name),
            htmx::attr::swap("none"),
            html::attr.title(std::format("Show {}", p.name)),
            html::img{html::attr.src(thumb), html::attr.alt(""), html::attr.loading("lazy")},
        },
        html::button{
            styles::corner_btn,
            styles::corner_left,
            photo_button(urls::rotate, p.name),
            html::attr.title("Rotate clockwise"),
            html::attr.aria_label(std::format("Rotate {} clockwise", p.name)),
            "↻",
        },
        html::button{
            styles::corner_btn,
            styles::corner_right,
            styles::corner_btn_danger,
            photo_button(urls::remove, p.name),
            htmx::attr::confirm(delete_question),
            html::attr.title("Delete"),
            html::attr.aria_label(std::format("Delete {}", p.name)),
            "✕",
        },
    };
}

[[revet::export]]
auto photo_grid(const frame::Status& st, bool oob) -> html::Node {
    const auto photos = frame::photos(st.s.folder);
    const auto rot = frame::rotations();
    const std::filesystem::path folder = st.s.folder;
    frame::prune_thumbs_sometimes(folder, photos, rot);
    const auto tiles = html::list(photos, [&](const frame::Photo& p) -> html::Node {
        const auto path = folder / p.name;
        return photo_tile(p, frame::rotation_of(rot, path), path.string() == st.showing);
    });
    return html::section{
        styles::card,
        html::attr.id("photos"),
        oob ? htmx::attr::swap_oob() : html::Node{},
        photo_count(photos.size(), false),
        photos.empty() ? html::Node{html::p{styles::muted, "No photos in this folder."}}
                       : html::Node{html::div{
                             styles::grid,
                             htmx::attr::target("closest .tile"),
                             htmx::attr::swap_outer_html(),
                             tiles,
                         }},
    };
}

// What the panel shows, with the same rotate and delete as the photo's grid tile (which they
// update) and the slideshow's next step.
[[revet::export]]
auto now_showing(const web::Request& req, const frame::Status& st, bool oob) -> html::Node {
    std::error_code ec;
    const auto drawn_png = std::filesystem::last_write_time(frame::state_dir() / "current.png", ec);
    const auto nothing = static_cast<bool>(ec);
    const bool single = st.s.mode == "single";
    // In single mode name the chosen photo even while it's still being drawn.
    const std::string name =
        std::filesystem::path(single && !st.s.single.empty() ? st.s.single : st.showing).filename().string();
    // Rotate/delete only apply to photos in the folder; they update its grid tile.
    const bool in_folder = !frame::photo_path(st.s.folder, name).empty();
    const auto tile = html::fragment(htmx::attr::target("#" + frame::tile_id(name)), htmx::attr::swap_outer_html());

    // When the slideshow moves on: `blot` draws once `current` is `interval` seconds old. The page
    // counts down to that time (frame.js), corrected by the clock difference /progress reports.
    namespace chrono = std::chrono;
    std::int64_t next_ms = 0;
    if (const auto drawn = std::filesystem::last_write_time(frame::state_dir() / "current", ec); !ec && !single) {
        next_ms =
            chrono::duration_cast<chrono::milliseconds>(chrono::file_clock::to_sys(drawn).time_since_epoch()).count() +
            (st.s.interval * std::int64_t{1000});
    }
    const html::Node countdown = single ? html::Node{html::span{styles::muted, " · Slideshow paused"}}
                                 : (next_ms != 0)
                                     ? html::Node{html::span{styles::muted, html::attr.id("next-in"),
                                                             html::attr.data("next", std::to_string(next_ms))}}
                                     : html::Node{};
    return html::section{
        styles::card,
        html::attr.id("now"),
        oob ? htmx::attr::swap_oob() : html::Node{},
        html::h2{"Now showing"},
        nothing ? html::Node{html::p{styles::muted, "Nothing drawn yet."}}
                : html::Node{html::img{
                      styles::preview,
                      html::attr.alt("What the frame is showing"),
                      html::attr.src(std::format("{}?t={}", std::string_view(urls::current), frame::ticks(drawn_png))),
                  }},
        html::div{
            styles::status,
            html::span{html::span{styles::muted, single ? "Single photo: " : "Slideshow · ", name}, countdown},
            html::div{
                styles::row,
                in_folder ? html::Node{html::button{
                                styles::btn,
                                styles::btn_quiet,
                                photo_button(urls::rotate, name),
                                tile,
                                "↻ Rotate",
                            }}
                          : html::Node{},
                in_folder ? html::Node{html::button{
                                styles::btn,
                                styles::btn_quiet,
                                photo_button(urls::remove, name),
                                tile,
                                htmx::attr::confirm(delete_question),
                                "✕ Delete",
                            }}
                          : html::Node{},
                html::form{
                    html::attr.post(),
                    html::attr.action(urls::next),
                    htmx::attr::post(urls::next),
                    htmx::attr::swap("none"),
                    web::csrf::field(req),
                    html::submit{styles::btn, single ? "Resume slideshow" : "Next photo"},
                },
            },
        },
    };
}

// Uploads go out with htmx: the Photos section is replaced with the new list, no page reload.
// Photos dropped on the page are put into this form and sent the same way (frame.js).
[[revet::export]]
auto upload_form(const web::Request& req) -> html::Node {
    static constexpr html::id FILES{"files"};
    static constexpr html::id SHOW_NOW{"show-now"};
    return html::section{
        styles::card,
        html::h2{"Add photos"},
        html::form{
            html::attr.id("upload"),
            html::attr.post(),
            html::attr.action(urls::upload),
            html::attr.multipart(),
            htmx::attr::post(urls::upload),
            htmx::attr::encoding("multipart/form-data"),
            htmx::attr::target("#photos"),
            htmx::attr::swap_outer_html(),
            web::csrf::field(req),
            html::div{
                styles::row,
                html::file_input{FILES, html::attr.name("files"), html::attr.accept("image/jpeg,image/png"),
                                 html::attr.multiple(), html::attr.required()},
                html::label{
                    styles::row,
                    html::input{
                        SHOW_NOW,
                        html::attr.type("checkbox"),
                        html::attr.name("show_now"),
                        html::attr.value("1"),
                    },
                    "Show now",
                },
                html::submit{styles::btn, "Upload"},
            },
        },
        html::p{styles::muted, "JPEG or PNG, or drag photos anywhere onto this page. Saved to the photo folder."},
    };
}

[[revet::export]]
auto settings_form(const web::Request& req, const frame::Status& st) -> html::Node {
    const Settings& s = st.s;
    const auto field = [](std::string_view label, html::Node input) -> html::Node {
        return html::label{styles::field, html::span{styles::muted, label}, std::move(input)};
    };
    const auto choice = [](std::string_view value, std::string_view label, bool on) -> html::Node {
        return html::option{html::attr.value(value), on ? html::attr.selected() : html::Node{}, label};
    };
    return html::section{
        styles::card,
        html::attr.id("settings"),
        html::h2{"Settings"},
        html::form{
            html::attr.post(),
            html::attr.action(urls::settings),
            htmx::attr::post(urls::settings),
            htmx::attr::target("#settings"),
            htmx::attr::swap_outer_html(),
            web::csrf::field(req),
            html::div{
                styles::fields,
                field("Photo folder",
                      html::input{html::attr.name("folder"), html::attr.value(s.folder), html::attr.required()}),
                field("Minutes per photo",
                      html::input{
                          html::attr.type("number"),
                          html::attr.name("interval_min"),
                          html::attr.min("1"),
                          html::attr.value(std::to_string(std::max(1, s.interval / 60))),
                      }),
                field("Check for new photos every (seconds, 0 = never)",
                      html::input{
                          html::attr.type("number"),
                          html::attr.name("scan"),
                          html::attr.min("0"),
                          html::attr.value(std::to_string(s.scan)),
                      }),
                field("Fit",
                      html::select{
                          html::attr.name("fit"),
                          choice("blur", "Fit, blurred background", s.fit == "blur"),
                          choice("crop", "Fill screen, crop", s.fit == "crop"),
                      }),
                field("Frame hangs",
                      html::select{
                          html::attr.name("orientation"),
                          choice("landscape", "Landscape (wide)", s.orientation == "landscape"),
                          choice("portrait", "Portrait (tall)", s.orientation == "portrait"),
                      }),
                html::label{
                    styles::row,
                    html::input{
                        html::attr.type("checkbox"),
                        html::attr.name("flip"),
                        html::attr.value("1"),
                        s.flip ? html::attr.checked() : html::Node{},
                    },
                    "Upside down",
                },
                field("Colour saturation (0–1)",
                      html::input{
                          html::attr.type("number"),
                          html::attr.name("saturation"),
                          html::attr.min("0"),
                          html::attr.max("1"),
                          html::attr.step("0.1"),
                          html::attr.value(std::format("{}", s.saturation)),
                      }),
            },
            html::submit{styles::btn, "Save"},
        },
        html::p{styles::muted, "Saved to /etc/blot/blot.conf, which you can also edit or replace over SSH."},
    };
}
