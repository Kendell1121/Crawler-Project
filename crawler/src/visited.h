#ifndef CRAWLER_VISITED_H
#define CRAWLER_VISITED_H

#include <pthread.h>
#include <stddef.h>

/*
 * Thread-safe set of URL strings. check_and_add is atomic:
 * it returns 0 if the URL was inserted (i.e., was not present)
 * and 1 if the URL was already present.
 */

typedef struct visited_entry {
    char *url;
    struct visited_entry *next;
} visited_entry_t;

typedef struct {
    visited_entry_t **buckets;
    size_t            nbuckets;
    size_t            size;
    pthread_mutex_t   mu;
} visited_t;

int  visited_init(visited_t *v, size_t nbuckets);
void visited_destroy(visited_t *v);

/* returns 0 if newly added, 1 if already present, -1 on error */
int  visited_check_and_add(visited_t *v, const char *url);

size_t visited_size(visited_t *v);

#endif
