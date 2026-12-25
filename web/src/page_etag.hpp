#pragma once
// Pages carry a weak ETag made from their bytes. A revisit, or a boosted click back to a page that
// has not changed, sends If-None-Match and gets a 304 with no body (and no gzip work) instead of the
// whole page again. The page is still rendered; only the bytes and the compression are saved.
// A page that differs in any byte (new data, a fresh CSRF token, a CSP nonce) gets a new tag.
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <revet/web.hpp>
#include <string>

namespace page_etag {

namespace detail {
inline auto has_hx_header(const web::Response& resp) -> bool {
    for (const auto& kv : resp.headers.data) {
        const std::string_view k = kv.first;
        if (k.size() > 3 && (k[0] == 'h' || k[0] == 'H') && (k[1] == 'x' || k[1] == 'X') && k[2] == '-') {
            return true;
        }
    }
    return false;
}
} // namespace detail

// Register last in site_init (innermost), after CSRF and auth middleware.
inline auto middleware(const web::Request& req, const web::Next& next) -> web::Response {
    web::Response resp = next();
    // Async handlers return an empty sentinel here; files, errors, redirects and fragments that
    // drive htmx through response headers are left alone.
    if (req.method != web::Method::GET || resp.status.code != 200 || resp.body.empty() || resp.cached_file ||
        !resp.content_type.starts_with("text/html") || web::detail::has_header_ci(resp.headers, "ETag") ||
        web::detail::has_header_ci(resp.headers, "Cache-Control") || detail::has_hx_header(resp)) {
        return resp;
    }
    std::array<char, 24> buf{'W', '/', '"'};
    const std::uint64_t h = web::detail::etag_hash(resp.body);
    char* p = buf.data() + 3;
    char* const end = p + 16;
    std::fill(p, end, '0');
    const auto r = std::to_chars(p, end, h, 16);
    std::rotate(p, r.ptr, end); // right-align the hex digits behind the zero padding
    *end = '"';
    const std::string_view etag(buf.data(), 20);
    // no-cache: the browser keeps the page but asks every time, so a changed page is never stale.
    resp.headers["Cache-Control"] = "private, no-cache";
    if (const std::string_view inm = req.headers.get_view("if-none-match"); !inm.empty() && inm.contains(etag)) {
        resp.status = web::status::not_modified;
        resp.body.clear();
    }
    resp.headers["ETag"] = std::string(etag);
    return resp;
}

} // namespace page_etag
