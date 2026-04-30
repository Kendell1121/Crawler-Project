#include "url.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* All buffers below assume URL <= 4096 bytes. Longer URLs are rejected. */
#define MAX_URL 4096

static int starts_with_icase(const char *s, const char *prefix) {
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

/* Split scheme://host[:port]/path?query into pieces (no allocations). */
static int split_url(const char *url, char *scheme, size_t scheme_sz,
                     char *host, size_t host_sz,
                     char *path, size_t path_sz) {
    const char *p = strstr(url, "://");
    if (!p) return -1;
    size_t slen = (size_t)(p - url);
    if (slen + 1 >= scheme_sz) return -1;
    for (size_t i = 0; i < slen; i++) scheme[i] = (char)tolower((unsigned char)url[i]);
    scheme[slen] = '\0';

    const char *hstart = p + 3;
    const char *hend = hstart;
    while (*hend && *hend != '/' && *hend != '?' && *hend != '#') hend++;
    size_t hlen = (size_t)(hend - hstart);
    if (hlen == 0 || hlen + 1 >= host_sz) return -1;
    for (size_t i = 0; i < hlen; i++) host[i] = (char)tolower((unsigned char)hstart[i]);
    host[hlen] = '\0';

    /* Strip default ports. */
    if (strcmp(scheme, "http") == 0) {
        size_t hl = strlen(host);
        if (hl > 3 && strcmp(host + hl - 3, ":80") == 0) host[hl - 3] = '\0';
    } else if (strcmp(scheme, "https") == 0) {
        size_t hl = strlen(host);
        if (hl > 4 && strcmp(host + hl - 4, ":443") == 0) host[hl - 4] = '\0';
    }

    const char *pstart = hend;
    const char *pend = pstart;
    while (*pend && *pend != '#') pend++;
    size_t plen = (size_t)(pend - pstart);
    if (plen + 1 >= path_sz) return -1;
    if (plen == 0) {
        strcpy(path, "/");
    } else {
        memcpy(path, pstart, plen);
        path[plen] = '\0';
    }
    return 0;
}

/* Collapse "/./" and "/foo/../" segments in a path. Operates in place. */
static void clean_path(char *path) {
    if (!path || !*path) return;
    char *out = path;
    char *segs[256];
    int   nsegs = 0;
    int   absolute = (path[0] == '/');

    char *p = absolute ? path + 1 : path;
    while (*p) {
        char *seg = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - seg);
        if (len == 1 && seg[0] == '.') {
            /* skip */
        } else if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            if (nsegs > 0) nsegs--;
        } else if (len > 0) {
            if (nsegs < 256) segs[nsegs++] = seg;
            seg[len] = '\0'; /* terminate so we can copy below; safe because we walk linearly */
        }
        if (*p == '/') { *p = '\0'; p++; }
    }

    if (absolute) *out++ = '/';
    for (int i = 0; i < nsegs; i++) {
        size_t l = strlen(segs[i]);
        memmove(out, segs[i], l);
        out += l;
        if (i + 1 < nsegs) *out++ = '/';
    }
    /* Preserve trailing slash for empty paths. */
    if (out == path) { *out++ = '/'; }
    *out = '\0';
}

char *url_normalize(const char *abs_url) {
    if (!abs_url) return NULL;
    if (strlen(abs_url) >= MAX_URL) return NULL;
    if (!starts_with_icase(abs_url, "http://") && !starts_with_icase(abs_url, "https://")) return NULL;

    char scheme[16], host[1024], path[MAX_URL];
    if (split_url(abs_url, scheme, sizeof scheme, host, sizeof host, path, sizeof path) != 0) return NULL;

    /* Separate query so we don't normalize across '?' */
    char *q = strchr(path, '?');
    char *query = NULL;
    if (q) { *q = '\0'; query = q + 1; }
    clean_path(path);

    char *out = malloc(MAX_URL);
    if (!out) return NULL;
    int n;
    if (query) {
        n = snprintf(out, MAX_URL, "%s://%s%s?%s", scheme, host, path, query);
    } else {
        n = snprintf(out, MAX_URL, "%s://%s%s", scheme, host, path);
    }
    if (n < 0 || n >= MAX_URL) { free(out); return NULL; }
    return out;
}

char *url_resolve(const char *base, const char *link) {
    if (!link) return NULL;
    /* Trim leading whitespace */
    while (*link && isspace((unsigned char)*link)) link++;
    if (!*link) return NULL;

    /* Already absolute? */
    if (starts_with_icase(link, "http://") || starts_with_icase(link, "https://")) {
        return url_normalize(link);
    }
    if (!base) return NULL;

    char scheme[16], host[1024], path[MAX_URL];
    if (split_url(base, scheme, sizeof scheme, host, sizeof host, path, sizeof path) != 0) return NULL;
    /* Drop query/fragment from base path. */
    char *q = strchr(path, '?');
    if (q) *q = '\0';

    char buf[MAX_URL];
    int n;
    if (link[0] == '/' && link[1] == '/') {
        /* protocol-relative */
        n = snprintf(buf, sizeof buf, "%s:%s", scheme, link);
    } else if (link[0] == '/') {
        n = snprintf(buf, sizeof buf, "%s://%s%s", scheme, host, link);
    } else if (link[0] == '#') {
        return NULL; /* fragment-only */
    } else if (link[0] == '?') {
        n = snprintf(buf, sizeof buf, "%s://%s%s%s", scheme, host, path, link);
    } else {
        /* Strip last path segment from base */
        char dir[MAX_URL];
        size_t pl = strlen(path);
        if (pl == 0) { strcpy(dir, "/"); }
        else {
            const char *slash = strrchr(path, '/');
            size_t dl = slash ? (size_t)(slash - path + 1) : 0;
            if (dl >= sizeof(dir)) return NULL;
            memcpy(dir, path, dl);
            dir[dl] = '\0';
            if (dl == 0) strcpy(dir, "/");
        }
        n = snprintf(buf, sizeof buf, "%s://%s%s%s", scheme, host, dir, link);
    }
    if (n < 0 || (size_t)n >= sizeof buf) return NULL;
    return url_normalize(buf);
}
