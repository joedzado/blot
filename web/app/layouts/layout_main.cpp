#include "styles.hpp"

#include "routes.hpp"

#include <cstdlib>
#include <revet/csrf.hpp>
#include <revet/htmx.hpp>
#include <revet/page.hpp>
#include <revet/web.hpp>

#include "scripts.hpp"

namespace {

// "Drawing..." dialog, driven by the /progress event stream (frame.js).
auto drawing_modal() -> html::Node {
    return html::dialog{
        html::attr.id("drawing"),
        styles::drawing,
        html::h2{"Drawing…"},
        html::p{html::attr.id("drawing-photo"), styles::muted},
        html::div{styles::bar, html::div{html::attr.id("drawing-bar"), styles::bar_fill}},
        html::div{
            styles::status,
            html::span{html::attr.id("drawing-step")},
            html::span{html::attr.id("drawing-left"), styles::muted},
        },
        html::form{html::attr.method("dialog"), styles::drawing_actions,
                   html::submit{styles::btn, styles::btn_quiet, "Hide"}},
    };
}

// Overlay shown while photos are dragged over the page (frame.js).
auto drop_zone() -> html::Node {
    return html::div{
        html::attr.id("dropzone"),
        styles::dropzone,
        html::attr.hidden(),
        html::div{styles::dropzone_box, html::p{html::attr.id("dropzone-msg")}},
    };
}

} // namespace

[[revet::export]]
auto layout_main(const web::Request& req, std::string_view title, html::Node inner) -> web::Response {
    // The proxy sets Remote-User for a signed-in visitor; show Sign out only when a logout URL is configured.
    const char* logout_env = std::getenv("BLOT_LOGOUT_URL");
    const std::string_view logout_url = logout_env != nullptr ? std::string_view(logout_env) : std::string_view{};
    const bool show_signout = !req.headers.get_view("remote-user").empty() && !logout_url.empty();
    return web::to_response(html::html_doc{
        html::lang("en"),
        // The empty icon stops the browser asking for /favicon.ico on every visit.
        html::standard_head({.title = title},
                            {html::link{html::attr.rel("icon"), html::attr("href", "data:,")}, scripts::frame_tag()}),
        html::body{
            web::csrf::htmx_headers(req),
            html::main_el{
                styles::page,
                html::header{
                    styles::top,
                    html::h1{styles::title, std::string(title)},
                    show_signout ? html::Node{html::form{
                                       styles::signout,
                                       html::attr.method("post"),
                                       html::attr.action(std::string(logout_url)),
                                       html::button{
                                           styles::btn,
                                           styles::btn_quiet,
                                           html::attr.type("submit"),
                                           "Sign out",
                                       },
                                   }}
                                 : html::Node{},
                },
                std::move(inner),
            },
            drawing_modal(),
            drop_zone(),
        },
    });
}
