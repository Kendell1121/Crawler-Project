#include "bqueue.h"

#include <stdlib.h>
#include <string.h>

int bqueue_init(bqueue_t *q, int capacity) {
    if (capacity <= 0) return -1;
    memset(q, 0, sizeof(*q));
    q->items = calloc((size_t)capacity, sizeof(bq_item_t));
    if (!q->items) return -1;
    q->capacity = capacity;
    pthread_mutex_init(&q->mu, NULL);
    pthread_cond_init(&q->not_full, NULL);
    pthread_cond_init(&q->not_empty, NULL);
    return 0;
}

void bqueue_destroy(bqueue_t *q) {
    if (!q) return;
    if (q->items) {
        for (int i = 0; i < q->size; i++) {
            int idx = (q->head + i) % q->capacity;
            free(q->items[idx].url);
        }
        free(q->items);
        q->items = NULL;
    }
    pthread_mutex_destroy(&q->mu);
    pthread_cond_destroy(&q->not_full);
    pthread_cond_destroy(&q->not_empty);
}

int bqueue_push(bqueue_t *q, const char *url, int depth) {
    pthread_mutex_lock(&q->mu);
    while (q->size == q->capacity && !q->shutdown) {
        pthread_cond_wait(&q->not_full, &q->mu);
    }
    if (q->shutdown) {
        pthread_mutex_unlock(&q->mu);
        return -1;
    }
    char *dup = strdup(url);
    if (!dup) {
        pthread_mutex_unlock(&q->mu);
        return -1;
    }
    q->items[q->tail].url = dup;
    q->items[q->tail].depth = depth;
    q->tail = (q->tail + 1) % q->capacity;
    q->size++;
    q->pending++;
    if (q->size > q->max_depth_seen) q->max_depth_seen = q->size;

    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->mu);
    return 0;
}

int bqueue_pop(bqueue_t *q, bq_item_t *out) {
    pthread_mutex_lock(&q->mu);
    for (;;) {
        if (q->shutdown) {
            pthread_mutex_unlock(&q->mu);
            return -1;
        }
        if (q->size > 0) {
            *out = q->items[q->head];
            q->items[q->head].url = NULL;
            q->head = (q->head + 1) % q->capacity;
            q->size--;
            /* pending stays incremented: item is now in-flight */
            pthread_cond_signal(&q->not_full);
            pthread_mutex_unlock(&q->mu);
            return 0;
        }
        /* Empty. If nothing is in flight, the crawl is done. */
        if (q->pending == 0) {
            /* Wake any other sleepers so they can also exit. */
            pthread_cond_broadcast(&q->not_empty);
            pthread_mutex_unlock(&q->mu);
            return 1;
        }
        pthread_cond_wait(&q->not_empty, &q->mu);
    }
}

void bqueue_done(bqueue_t *q) {
    pthread_mutex_lock(&q->mu);
    if (q->pending > 0) q->pending--;
    if (q->pending == 0 && q->size == 0) {
        pthread_cond_broadcast(&q->not_empty);
    }
    pthread_mutex_unlock(&q->mu);
}

void bqueue_shutdown(bqueue_t *q) {
    pthread_mutex_lock(&q->mu);
    q->shutdown = 1;
    pthread_cond_broadcast(&q->not_empty);
    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mu);
}

int bqueue_high_water(bqueue_t *q) {
    int v;
    pthread_mutex_lock(&q->mu);
    v = q->max_depth_seen;
    pthread_mutex_unlock(&q->mu);
    return v;
}
