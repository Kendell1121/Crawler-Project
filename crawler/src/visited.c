#include "visited.h"

#include <stdlib.h>
#include <string.h>

static unsigned long fnv1a(const char *s) {
    unsigned long h = 1469598103934665603UL;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211UL;
    }
    return h;
}

int visited_init(visited_t *v, size_t nbuckets) {
    if (nbuckets == 0) return -1;
    v->buckets = calloc(nbuckets, sizeof(visited_entry_t *));
    if (!v->buckets) return -1;
    v->nbuckets = nbuckets;
    v->size = 0;
    pthread_mutex_init(&v->mu, NULL);
    return 0;
}

void visited_destroy(visited_t *v) {
    if (!v || !v->buckets) return;
    for (size_t i = 0; i < v->nbuckets; i++) {
        visited_entry_t *e = v->buckets[i];
        while (e) {
            visited_entry_t *next = e->next;
            free(e->url);
            free(e);
            e = next;
        }
    }
    free(v->buckets);
    v->buckets = NULL;
    pthread_mutex_destroy(&v->mu);
}

int visited_check_and_add(visited_t *v, const char *url) {
    if (!url) return -1;
    unsigned long h = fnv1a(url);
    size_t b = h % v->nbuckets;

    pthread_mutex_lock(&v->mu);
    for (visited_entry_t *e = v->buckets[b]; e; e = e->next) {
        if (strcmp(e->url, url) == 0) {
            pthread_mutex_unlock(&v->mu);
            return 1;
        }
    }
    visited_entry_t *ne = malloc(sizeof(*ne));
    if (!ne) {
        pthread_mutex_unlock(&v->mu);
        return -1;
    }
    ne->url = strdup(url);
    if (!ne->url) {
        free(ne);
        pthread_mutex_unlock(&v->mu);
        return -1;
    }
    ne->next = v->buckets[b];
    v->buckets[b] = ne;
    v->size++;
    pthread_mutex_unlock(&v->mu);
    return 0;
}

size_t visited_size(visited_t *v) {
    size_t s;
    pthread_mutex_lock(&v->mu);
    s = v->size;
    pthread_mutex_unlock(&v->mu);
    return s;
}
