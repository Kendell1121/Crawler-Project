#include "parse.h"

#include <ctype.h>
#include <string.h>

static int is_tag_start(const char *p, const char *end, const char *name) {
    /* p points at '<'. Returns 1 if next chars are <name and the next
     * char after is whitespace or '>' (case-insensitive). */
    if (p >= end || *p != '<') return 0;
    p++;
    while (*name && p < end) {
        if (tolower((unsigned char)*p) != tolower((unsigned char)*name)) return 0;
        p++; name++;
    }
    if (*name) return 0;
    if (p >= end) return 0;
    return (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '>' || *p == '/');
}

void parse_extract_links(const char *html, size_t len, parse_link_cb cb, void *user) {
    char href[8192];
    const char *p = html;
    const char *end = html + len;

    while (p < end) {
        if (*p != '<') { p++; continue; }
        if (!is_tag_start(p, end, "a")) {
            /* skip past this '<' */
            p++;
            continue;
        }
        /* Inside an <a ...> tag, scan for href= until '>' */
        const char *tag_end = memchr(p, '>', (size_t)(end - p));
        if (!tag_end) return;

        const char *q = p;
        while (q < tag_end) {
            /* Find next 'href' alpha-prefixed attribute. */
            if ((tolower((unsigned char)q[0]) == 'h') && q + 4 < tag_end &&
                tolower((unsigned char)q[1]) == 'r' &&
                tolower((unsigned char)q[2]) == 'e' &&
                tolower((unsigned char)q[3]) == 'f') {
                /* Make sure preceded by start-of-tag or whitespace */
                int ok = (q == p + 1) ||
                         q[-1] == ' ' || q[-1] == '\t' ||
                         q[-1] == '\n' || q[-1] == '\r';
                if (ok) {
                    const char *r = q + 4;
                    while (r < tag_end && (*r == ' ' || *r == '\t')) r++;
                    if (r < tag_end && *r == '=') {
                        r++;
                        while (r < tag_end && (*r == ' ' || *r == '\t')) r++;
                        if (r < tag_end) {
                            char quote = 0;
                            if (*r == '"' || *r == '\'') { quote = *r; r++; }
                            const char *vstart = r;
                            const char *vend;
                            if (quote) {
                                vend = memchr(r, quote, (size_t)(tag_end - r));
                                if (!vend) vend = tag_end;
                            } else {
                                vend = r;
                                while (vend < tag_end && *vend != ' ' && *vend != '\t' &&
                                       *vend != '\n' && *vend != '\r' && *vend != '>')
                                    vend++;
                            }
                            size_t vlen = (size_t)(vend - vstart);
                            if (vlen >= sizeof(href)) vlen = sizeof(href) - 1;
                            memcpy(href, vstart, vlen);
                            href[vlen] = '\0';
                            cb(href, user);
                            q = vend;
                        }
                    }
                }
            }
            q++;
        }

        p = tag_end + 1;
    }
}
