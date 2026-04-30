#ifndef CRAWLER_URL_H
#define CRAWLER_URL_H

#include <stddef.h>

/*
 * Minimal URL helpers.
 *
 * url_normalize: produce a canonical form of an absolute URL.
 *   - lowercases the scheme and host
 *   - strips fragments (#...)
 *   - removes default ports (:80 for http, :443 for https)
 *   - replaces an empty path with "/"
 *
 * Returns a malloc'd string the caller must free, or NULL on failure
 * or non-http(s) scheme.
 */
char *url_normalize(const char *abs_url);

/*
 * Resolve a (possibly relative) link against a base URL.
 * Returns a malloc'd absolute URL the caller must free, or NULL on
 * failure or non-http(s) scheme. The result is also normalized.
 */
char *url_resolve(const char *base, const char *link);

#endif
