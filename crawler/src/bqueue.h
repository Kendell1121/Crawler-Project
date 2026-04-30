#ifndef CRAWLER_BQUEUE_H
#define CRAWLER_BQUEUE_H

#include <pthread.h>

/*
 * Thread-safe bounded queue of (url, depth) work items.
 * Producers block on enqueue when full; consumers block on
 * dequeue when empty. Both wake up cleanly on shutdown.
 *
 * Tracks pending work (queued + in-flight) so that the system can
 * decide when crawling is finished even though producers and
 * consumers are the same threads.
 */

typedef struct {
    char *url;
    int   depth;
} bq_item_t;

typedef struct {
    bq_item_t *items;       /* ring buffer */
    int        capacity;
    int        size;
    int        head;
    int        tail;

    int        pending;     /* queued + in-flight items */
    int        max_depth_seen; /* high-water mark of size, for stats */

    int        shutdown;

    pthread_mutex_t mu;
    pthread_cond_t  not_full;
    pthread_cond_t  not_empty;
} bqueue_t;

int  bqueue_init(bqueue_t *q, int capacity);
void bqueue_destroy(bqueue_t *q);

/* enqueue copies the URL string; returns 0 on success, -1 if shutdown. */
int  bqueue_push(bqueue_t *q, const char *url, int depth);

/*
 * Pop the next item. On success, *out is filled (caller frees out->url)
 * and pending is left incremented to reflect "in flight".
 * Returns 0 on success.
 * Returns 1 when the queue is empty AND there are no in-flight items
 *           AND no producer can ever add more (i.e., the crawl is done).
 * Returns -1 on shutdown.
 */
int  bqueue_pop(bqueue_t *q, bq_item_t *out);

/*
 * Mark one in-flight item as complete. Wakes blocked workers if
 * pending hit zero so they can observe end-of-work.
 */
void bqueue_done(bqueue_t *q);

void bqueue_shutdown(bqueue_t *q);

int  bqueue_high_water(bqueue_t *q);

#endif
