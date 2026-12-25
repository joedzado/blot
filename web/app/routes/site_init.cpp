#include <revet/csrf.hpp>
#include <revet/security.hpp>
#include <revet/web.hpp>

#include "page_etag.hpp"

void site_init() {
    // Phone photos are often 3-10 MB, and several go up at once.
    web::config::max_body_bytes(64UL * 1024UL * 1024UL);
    web::use(web::security::middleware());
    web::use(web::csrf::middleware);
    // Last, so it sees the finished page: an unchanged page answers a revisit with 304.
    web::use(page_etag::middleware);
}
