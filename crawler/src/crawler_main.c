/*
 * crawler: multithreaded web crawler that fetches pages in parallel,
 * persists them under <out>/pages/, and forwards (docid, depth,
 * filepath, url) records to the indexer over a UNIX socket.
 *
 * USAGE: crawler --seed <url> --max-depth <D> --max-pages <N>
 *                -t <threads> --out <dir> --ipc <path>
 */

#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <getopt.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "bqueue.h"
#include "ipc.h"
#include "log.h"
#include "parse.h"
#include "url.h"
#include "visited.h"

#define DEFAULT_THREADS 8
#define DEFAULT_QUEUE_CAPACITY 4096
#define MAX_BODY_BYTES (4 * 1024 * 1024)
#define FETCH_TIMEOUT_S 15L

typedef struct {
    /* config */
    char *seed;
    int   max_depth;
    long  max_pages;
    int   threads;
    char *out_dir;
    char *pages_dir;
    char *ipc_path;
    int   ipc_fd;

    /* state */
    bqueue_t  q;
    visited_t visited;

    pthread_mutex_t state_mu;
    long  docid_next;
    long  pages_fetched;
    long  pages_failed;
    long  pages_skipped;
    int   stop;          /* set when --max-pages reached */
} crawler_t;

/* ----- libcurl write helpers ----- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} membuf_t;

static size_t mem_write_cb(void *ptr, size_t size, size_t nmemb, void *user) {
    membuf_t *m = user;
    size_t add = size * nmemb;
    if (m->len + add > MAX_BODY_BYTES) return 0; /* abort */
    if (m->len + add + 1 > m->cap) {
        size_t newcap = m->cap ? m->cap * 2 : 64 * 1024;
        while (newcap < m->len + add + 1) newcap *= 2;
        char *p = realloc(m->data, newcap);
        if (!p) return 0;
        m->data = p;
        m->cap = newcap;
    }
    memcpy(m->data + m->len, ptr, add);
    m->len += add;
    m->data[m->len] = '\0';
    return add;
}

/* ----- Link discovery context ----- */

typedef struct {
    crawler_t *c;
    const char *base_url;
    int        depth;
} link_ctx_t;

static void on_link(const char *href, void *user) {
    link_ctx_t *lc = user;
    crawler_t  *c  = lc->c;

    if (lc->depth >= c->max_depth) return;
    char *abs = url_resolve(lc->base_url, href);
    if (!abs) return;

    /* Cheap filter for non-html-ish suffixes that are unlikely to be useful. */
    const char *bad_suffix[] = {
        ".jpg", ".jpeg", ".png", ".gif", ".svg", ".webp", ".ico",
        ".css", ".js",   ".pdf", ".zip", ".tar", ".gz",   ".mp3",
        ".mp4", ".mov",  ".avi", ".woff", ".woff2", ".ttf", ".eot",
        NULL
    };
    /* strip query */
    char path_only[4096];
    snprintf(path_only, sizeof path_only, "%s", abs);
    char *q = strchr(path_only, '?');
    if (q) *q = '\0';
    size_t pl = strlen(path_only);
    for (int i = 0; bad_suffix[i]; i++) {
        size_t sl = strlen(bad_suffix[i]);
        if (pl >= sl) {
            int match = 1;
            for (size_t k = 0; k < sl; k++) {
                if (tolower((unsigned char)path_only[pl - sl + k]) != bad_suffix[i][k]) {
                    match = 0; break;
                }
            }
            if (match) { free(abs); return; }
        }
    }

    int seen = visited_check_and_add(&c->visited, abs);
    if (seen != 0) {
        if (seen == 1) {
            pthread_mutex_lock(&c->state_mu);
            c->pages_skipped++;
            pthread_mutex_unlock(&c->state_mu);
        }
        free(abs);
        return;
    }

    /* Don't enqueue if we've already hit max_pages. */
    pthread_mutex_lock(&c->state_mu);
    int stop = c->stop;
    pthread_mutex_unlock(&c->state_mu);
    if (stop) { free(abs); return; }

    if (bqueue_push(&c->q, abs, lc->depth + 1) < 0) {
        /* shutdown */
    }
    free(abs);
}

/* ----- Worker ----- */

typedef struct {
    crawler_t *c;
    int        worker_id;
} worker_arg_t;

static int write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    fclose(f);
    return (w == len) ? 0 : -1;
}

static void *worker_main(void *arg) {
    worker_arg_t *wa = arg;
    crawler_t *c = wa->c;

    CURL *easy = curl_easy_init();
    if (!easy) {
        log_error("worker %d: curl_easy_init failed", wa->worker_id);
        return NULL;
    }

    char errbuf[CURL_ERROR_SIZE];
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(easy, CURLOPT_TIMEOUT, FETCH_TIMEOUT_S);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "Mozilla/5.0 (compatible; mt-crawler/0.1)");
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, errbuf);

    for (;;) {
        bq_item_t it;
        int r = bqueue_pop(&c->q, &it);
        if (r != 0) break; /* shutdown or done */

        /* Check max_pages cap before fetching */
        pthread_mutex_lock(&c->state_mu);
        int stop = c->stop;
        pthread_mutex_unlock(&c->state_mu);
        if (stop) {
            free(it.url);
            bqueue_done(&c->q);
            continue;
        }

        membuf_t body = (membuf_t){0};
        errbuf[0] = '\0';
        curl_easy_setopt(easy, CURLOPT_URL, it.url);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, &body);

        CURLcode cc = curl_easy_perform(easy);
        long code = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &code);

        if (cc != CURLE_OK || code < 200 || code >= 400 || body.len == 0) {
            log_warn("fetch FAIL [%d] %s :: code=%ld curl=%s",
                     wa->worker_id, it.url, code,
                     (cc != CURLE_OK) ? (errbuf[0] ? errbuf : curl_easy_strerror(cc)) : "no body");
            pthread_mutex_lock(&c->state_mu);
            c->pages_failed++;
            pthread_mutex_unlock(&c->state_mu);
            free(body.data);
            free(it.url);
            bqueue_done(&c->q);
            continue;
        }

        /* Reserve a docid */
        pthread_mutex_lock(&c->state_mu);
        long docid = c->docid_next++;
        c->pages_fetched++;
        long fetched_now = c->pages_fetched;
        if (c->max_pages > 0 && fetched_now >= c->max_pages) c->stop = 1;
        pthread_mutex_unlock(&c->state_mu);

        char filepath[1024];
        snprintf(filepath, sizeof filepath, "%s/%ld.html", c->pages_dir, docid);
        if (write_file(filepath, body.data, body.len) != 0) {
            log_warn("write FAIL [%d] %s", wa->worker_id, filepath);
        } else {
            log_info("OK   [%d] depth=%d docid=%ld %s (%zu bytes)",
                     wa->worker_id, it.depth, docid, it.url, body.len);
            if (c->ipc_fd >= 0) {
                if (ipc_send_doc(c->ipc_fd, docid, it.depth, filepath, it.url) < 0) {
                    log_warn("IPC send failed for docid=%ld", docid);
                }
            }
        }

        /* Extract links and enqueue (subject to depth & visited & cap) */
        link_ctx_t lc = { .c = c, .base_url = it.url, .depth = it.depth };
        parse_extract_links(body.data, body.len, on_link, &lc);

        free(body.data);
        free(it.url);
        bqueue_done(&c->q);
    }

    curl_easy_cleanup(easy);
    return NULL;
}

/* ----- CLI ----- */

static void usage(FILE *f) {
    fprintf(f, "USAGE: crawler --seed <url> --max-depth <D> --max-pages <N> -t <threads> --out <dir> --ipc <path>\n");
}

int main(int argc, char **argv) {
    crawler_t c = {0};
    c.threads = DEFAULT_THREADS;
    c.max_depth = 3;
    c.max_pages = 100;
    c.ipc_fd = -1;
    pthread_mutex_init(&c.state_mu, NULL);

    static struct option opts[] = {
        {"seed",      required_argument, 0, 's'},
        {"max-depth", required_argument, 0, 'd'},
        {"max-pages", required_argument, 0, 'p'},
        {"threads",   required_argument, 0, 't'},
        {"out",       required_argument, 0, 'o'},
        {"ipc",       required_argument, 0, 'i'},
        {"help",      no_argument,       0, 'h'},
        {0,0,0,0}
    };
    int opt;
    while ((opt = getopt_long(argc, argv, "s:d:p:t:o:i:h", opts, NULL)) != -1) {
        switch (opt) {
            case 's': c.seed = optarg; break;
            case 'd': c.max_depth = atoi(optarg); break;
            case 'p': c.max_pages = atol(optarg); break;
            case 't': c.threads = atoi(optarg); break;
            case 'o': c.out_dir = optarg; break;
            case 'i': c.ipc_path = optarg; break;
            case 'h': usage(stdout); return 0;
            default:  usage(stderr); return 2;
        }
    }
    if (!c.seed || !c.out_dir) { usage(stderr); return 2; }
    if (c.threads <= 0) c.threads = DEFAULT_THREADS;
    if (c.max_depth < 0) c.max_depth = 0;

    /* Prepare output directories. */
    mkdir(c.out_dir, 0775);
    char pages[1024];
    snprintf(pages, sizeof pages, "%s/pages", c.out_dir);
    mkdir(pages, 0775);
    c.pages_dir = strdup(pages);

    /* Connect to indexer if requested. */
    if (c.ipc_path) {
        c.ipc_fd = ipc_connect(c.ipc_path);
        if (c.ipc_fd < 0) {
            log_warn("could not connect to indexer at %s: %s -- continuing without IPC",
                     c.ipc_path, strerror(errno));
        } else {
            log_info("connected to indexer at %s", c.ipc_path);
        }
    }

    /* Init data structures. */
    if (bqueue_init(&c.q, DEFAULT_QUEUE_CAPACITY) < 0) {
        log_error("queue init failed");
        return 1;
    }
    if (visited_init(&c.visited, 1 << 16) < 0) {
        log_error("visited init failed");
        return 1;
    }

    /* Seed. */
    char *seed_norm = url_normalize(c.seed);
    if (!seed_norm) {
        log_error("invalid seed URL: %s", c.seed);
        return 1;
    }
    visited_check_and_add(&c.visited, seed_norm);
    bqueue_push(&c.q, seed_norm, 0);
    free(seed_norm);

    /* libcurl global init. */
    curl_global_init(CURL_GLOBAL_DEFAULT);

    /* Spawn pool. */
    pthread_t *threads = calloc((size_t)c.threads, sizeof(pthread_t));
    worker_arg_t *args = calloc((size_t)c.threads, sizeof(worker_arg_t));

    struct timeval t0; gettimeofday(&t0, NULL);
    log_info("crawl starting: seed=%s threads=%d max_depth=%d max_pages=%ld",
             c.seed, c.threads, c.max_depth, c.max_pages);

    for (int i = 0; i < c.threads; i++) {
        args[i].c = &c;
        args[i].worker_id = i;
        if (pthread_create(&threads[i], NULL, worker_main, &args[i]) != 0) {
            log_error("pthread_create failed for worker %d", i);
            threads[i] = 0;
        }
    }
    for (int i = 0; i < c.threads; i++) {
        if (threads[i]) pthread_join(threads[i], NULL);
    }

    struct timeval t1; gettimeofday(&t1, NULL);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_usec - t0.tv_usec) / 1e6;

    /* Final summary */
    fprintf(stdout, "\n=== Crawl summary ===\n");
    fprintf(stdout, "  pages fetched : %ld\n", c.pages_fetched);
    fprintf(stdout, "  pages failed  : %ld\n", c.pages_failed);
    fprintf(stdout, "  links skipped : %ld   (already visited)\n", c.pages_skipped);
    fprintf(stdout, "  unique URLs   : %zu\n", visited_size(&c.visited));
    fprintf(stdout, "  max queue size: %d / %d\n", bqueue_high_water(&c.q), DEFAULT_QUEUE_CAPACITY);
    fprintf(stdout, "  runtime       : %.2fs\n", secs);
    fflush(stdout);

    if (c.ipc_fd >= 0) close(c.ipc_fd);
    bqueue_destroy(&c.q);
    visited_destroy(&c.visited);
    free(c.pages_dir);
    free(threads); free(args);
    curl_global_cleanup();
    pthread_mutex_destroy(&c.state_mu);
    return 0;
}
