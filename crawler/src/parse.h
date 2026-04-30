#ifndef CRAWLER_PARSE_H
#define CRAWLER_PARSE_H

#include <stddef.h>

/*
 * Iterate over href="..." values inside <a ...> tags in an HTML buffer.
 * cb is called with each raw href value (NUL terminated, but lives in a
 * stack buffer that is overwritten on the next call). cb may copy it.
 */
typedef void (*parse_link_cb)(const char *href, void *user);

void parse_extract_links(const char *html, size_t len, parse_link_cb cb, void *user);

#endif
