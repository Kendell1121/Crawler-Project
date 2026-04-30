/*
 * indexer: receives (docid, depth, filepath, url) records from the
 * crawler over a UNIX socket, tokenizes each saved page, and writes
 * a persistent on-disk inverted index plus document map.
 *
 * On disk:
 *   <out>/docs.tsv      docid<TAB>url<TAB>filepath<TAB>depth
 *   <out>/dict.tsv      term<TAB>offset<TAB>df
 *   <out>/postings.bin  per term: uint32 df, then df * uint32 docids (sorted asc)
 *
 * USAGE: indexer --ipc <path> --out <dir>
 */

#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdint.h>
#include <sys/socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "ipc.h"
#include "log.h"

/* ----- doc map ----- */

typedef struct doc_entry {
    long  docid;
    char *url;
    char *filepath;
    int   depth;
    struct doc_entry *next;
} doc_entry_t;

#define DOC_BUCKETS 4096
static doc_entry_t *doc_map[DOC_BUCKETS];
static long         doc_count;

static void doc_add(long docid, const char *url, const char *filepath, int depth) {
    doc_entry_t *e = malloc(sizeof(*e));
    e->docid = docid;
    e->url = strdup(url);
    e->filepath = strdup(filepath);
    e->depth = depth;
    size_t b = (size_t)docid % DOC_BUCKETS;
    e->next = doc_map[b];
    doc_map[b] = e;
    doc_count++;
}

static void docs_free(void) {
    for (int i = 0; i < DOC_BUCKETS; i++) {
        doc_entry_t *e = doc_map[i];
        while (e) {
            doc_entry_t *n = e->next;
            free(e->url); free(e->filepath); free(e);
            e = n;
        }
        doc_map[i] = NULL;
    }
    doc_count = 0;
}

static int docs_dump(const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    /* Just flat-dump all entries; query loads them all. */
    for (int i = 0; i < DOC_BUCKETS; i++) {
        for (doc_entry_t *e = doc_map[i]; e; e = e->next) {
            fprintf(f, "%ld\t%s\t%s\t%d\n", e->docid, e->url, e->filepath, e->depth);
        }
    }
    fclose(f);
    return 0;
}

/* ----- inverted index ----- */

typedef struct {
    long  *docids;
    size_t len;
    size_t cap;
} postings_t;

typedef struct term_entry {
    char *term;
    postings_t p;
    long      last_docid; /* to dedupe within a doc */
    struct term_entry *next;
} term_entry_t;

#define TERM_BUCKETS (1 << 17) /* 131,072 */
static term_entry_t *term_map[TERM_BUCKETS];
static size_t        term_count;

static unsigned long fnv1a(const char *s) {
    unsigned long h = 1469598103934665603UL;
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211UL; }
    return h;
}

static term_entry_t *term_get_or_create(const char *term) {
    unsigned long h = fnv1a(term);
    size_t b = h % TERM_BUCKETS;
    for (term_entry_t *e = term_map[b]; e; e = e->next) {
        if (strcmp(e->term, term) == 0) return e;
    }
    term_entry_t *e = calloc(1, sizeof(*e));
    e->term = strdup(term);
    e->last_docid = -1;
    e->next = term_map[b];
    term_map[b] = e;
    term_count++;
    return e;
}

static void postings_append(postings_t *p, long docid) {
    if (p->len == p->cap) {
        size_t nc = p->cap ? p->cap * 2 : 8;
        p->docids = realloc(p->docids, nc * sizeof(long));
        p->cap = nc;
    }
    p->docids[p->len++] = docid;
}

static void terms_free(void) {
    for (size_t i = 0; i < TERM_BUCKETS; i++) {
        term_entry_t *e = term_map[i];
        while (e) {
            term_entry_t *n = e->next;
            free(e->term);
            free(e->p.docids);
            free(e);
            e = n;
        }
        term_map[i] = NULL;
    }
    term_count = 0;
}

/* ----- tokenization (HTML-aware: skips inside tags + script/style) ----- */

static int is_word_char(int c) { return isalnum(c) || c == '_'; }

static void tokenize_and_index(const char *html, size_t len, long docid) {
    int in_tag = 0;
    int in_script = 0; /* skip <script>...</script> and <style>...</style> */
    char tok[128];
    int  tl = 0;
    size_t i = 0;
    while (i < len) {
        char ch = html[i];
        if (in_script) {
            /* search for closing tag */
            if (ch == '<' && i + 1 < len && html[i + 1] == '/') {
                /* check for </script or </style */
                const char *p = html + i + 2;
                if ((len - i - 2) >= 6 && (strncasecmp(p, "script", 6) == 0)) { in_script = 0; }
                else if ((len - i - 2) >= 5 && (strncasecmp(p, "style", 5) == 0)) { in_script = 0; }
            }
            i++;
            continue;
        }
        if (in_tag) {
            if (ch == '>') in_tag = 0;
            i++;
            continue;
        }
        if (ch == '<') {
            /* commit current token if any */
            if (tl > 0) {
                tok[tl] = '\0';
                if (tl >= 2) {
                    term_entry_t *te = term_get_or_create(tok);
                    if (te->last_docid != docid) {
                        postings_append(&te->p, docid);
                        te->last_docid = docid;
                    }
                }
                tl = 0;
            }
            /* check for script/style start */
            if (i + 1 < len) {
                const char *p = html + i + 1;
                size_t rem = len - i - 1;
                if (rem >= 6 && strncasecmp(p, "script", 6) == 0) in_script = 1;
                else if (rem >= 5 && strncasecmp(p, "style", 5) == 0) in_script = 1;
            }
            in_tag = 1;
            i++;
            continue;
        }
        if (is_word_char((unsigned char)ch)) {
            if (tl < (int)sizeof(tok) - 1) tok[tl++] = (char)tolower((unsigned char)ch);
            /* if too long, just truncate -- still valid token */
            i++;
        } else {
            if (tl > 0) {
                tok[tl] = '\0';
                if (tl >= 2) {
                    term_entry_t *te = term_get_or_create(tok);
                    if (te->last_docid != docid) {
                        postings_append(&te->p, docid);
                        te->last_docid = docid;
                    }
                }
                tl = 0;
            }
            i++;
        }
    }
    if (tl > 0) {
        tok[tl] = '\0';
        if (tl >= 2) {
            term_entry_t *te = term_get_or_create(tok);
            if (te->last_docid != docid) {
                postings_append(&te->p, docid);
                te->last_docid = docid;
            }
        }
    }
}

/* ----- index file I/O ----- */

static int cmp_long(const void *a, const void *b) {
    long la = *(const long *)a, lb = *(const long *)b;
    return (la < lb) ? -1 : (la > lb) ? 1 : 0;
}

static int cmp_term_ptr(const void *a, const void *b) {
    const term_entry_t *ea = *(const term_entry_t *const *)a;
    const term_entry_t *eb = *(const term_entry_t *const *)b;
    return strcmp(ea->term, eb->term);
}

static int flush_index(const char *out_dir) {
    char dictp[1024], postp[1024], docsp[1024];
    snprintf(dictp, sizeof dictp, "%s/dict.tsv", out_dir);
    snprintf(postp, sizeof postp, "%s/postings.bin", out_dir);
    snprintf(docsp, sizeof docsp, "%s/docs.tsv", out_dir);

    /* Collect all terms into an array and sort alphabetically. */
    term_entry_t **arr = malloc(term_count * sizeof(term_entry_t *));
    if (!arr && term_count) return -1;
    size_t idx = 0;
    for (size_t i = 0; i < TERM_BUCKETS; i++) {
        for (term_entry_t *e = term_map[i]; e; e = e->next) {
            arr[idx++] = e;
        }
    }
    qsort(arr, term_count, sizeof(term_entry_t *), cmp_term_ptr);

    FILE *fp = fopen(postp, "wb");
    if (!fp) { free(arr); return -1; }
    FILE *fd = fopen(dictp, "w");
    if (!fd) { fclose(fp); free(arr); return -1; }

    for (size_t i = 0; i < term_count; i++) {
        term_entry_t *e = arr[i];
        /* Sort docids ascending and dedupe (already deduped in tokenize). */
        qsort(e->p.docids, e->p.len, sizeof(long), cmp_long);
        long  off = ftell(fp);
        uint32_t df = (uint32_t)e->p.len;
        fwrite(&df, sizeof df, 1, fp);
        for (size_t k = 0; k < e->p.len; k++) {
            uint32_t did = (uint32_t)e->p.docids[k];
            fwrite(&did, sizeof did, 1, fp);
        }
        fprintf(fd, "%s\t%ld\t%u\n", e->term, off, df);
    }
    fclose(fp);
    fclose(fd);
    free(arr);

    if (docs_dump(docsp) != 0) return -1;
    return 0;
}

/* ----- service loop ----- */

static volatile sig_atomic_t g_stop = 0;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

static int read_file(const char *path, char **out_buf, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return -1; }
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return -1; }
    size_t r = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[r] = '\0';
    *out_buf = buf;
    *out_len = r;
    return 0;
}

static int handle_message(const char *line) {
    /* Format: DOC\t<docid>\t<depth>\t<filepath>\t<url> */
    if (strncmp(line, "DOC\t", 4) != 0) return -1;
    const char *p = line + 4;
    char *end;

    long docid = strtol(p, &end, 10);
    if (*end != '\t') return -1;
    p = end + 1;
    int depth = (int)strtol(p, &end, 10);
    if (*end != '\t') return -1;
    p = end + 1;
    const char *fp_start = p;
    const char *tab = strchr(fp_start, '\t');
    if (!tab) return -1;
    size_t fl = (size_t)(tab - fp_start);
    char filepath[1024];
    if (fl >= sizeof filepath) return -1;
    memcpy(filepath, fp_start, fl);
    filepath[fl] = '\0';
    const char *url = tab + 1;

    doc_add(docid, url, filepath, depth);

    char *body = NULL; size_t blen = 0;
    if (read_file(filepath, &body, &blen) == 0) {
        tokenize_and_index(body, blen, docid);
        free(body);
    } else {
        log_warn("could not read page %s for docid %ld: %s", filepath, docid, strerror(errno));
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *ipc = NULL;
    const char *out = NULL;

    static struct option opts[] = {
        {"ipc", required_argument, 0, 'i'},
        {"out", required_argument, 0, 'o'},
        {"help", no_argument,      0, 'h'},
        {0,0,0,0}
    };
    int opt;
    while ((opt = getopt_long(argc, argv, "i:o:h", opts, NULL)) != -1) {
        switch (opt) {
            case 'i': ipc = optarg; break;
            case 'o': out = optarg; break;
            case 'h':
                fprintf(stdout, "USAGE: indexer --ipc <path> --out <dir>\n");
                return 0;
            default:
                fprintf(stderr, "USAGE: indexer --ipc <path> --out <dir>\n");
                return 2;
        }
    }
    if (!ipc || !out) {
        fprintf(stderr, "USAGE: indexer --ipc <path> --out <dir>\n");
        return 2;
    }

    mkdir(out, 0775);

    /* Make SIGPIPE non-fatal; flush on SIGINT/SIGTERM.
     * Use sigaction without SA_RESTART so accept() returns EINTR on signal. */
    signal(SIGPIPE, SIG_IGN);
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0; /* no SA_RESTART */
        sigaction(SIGINT,  &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
    }

    int lfd = ipc_listen(ipc);
    if (lfd < 0) {
        log_error("ipc_listen(%s): %s", ipc, strerror(errno));
        return 1;
    }
    log_info("indexer listening on %s, output dir %s", ipc, out);

    long total_docs = 0;

    while (!g_stop) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            log_warn("accept: %s", strerror(errno));
            continue;
        }
        log_info("accepted crawler connection");

        ipc_reader_t rd = {0};
        char line[8192];
        long session_docs = 0;
        for (;;) {
            int r = ipc_read_line(cfd, &rd, line, sizeof line);
            if (r <= 0) break;
            if (handle_message(line) == 0) {
                session_docs++;
                total_docs++;
                if (session_docs % 25 == 0) {
                    log_info("indexed %ld docs (terms=%zu)", session_docs, term_count);
                }
            }
        }
        close(cfd);
        log_info("crawler disconnected; flushing index (%ld docs this session, %ld total)",
                 session_docs, total_docs);
        if (flush_index(out) != 0) {
            log_error("flush_index failed: %s", strerror(errno));
        } else {
            log_info("flushed: docs=%ld terms=%zu", doc_count, term_count);
        }
    }

    close(lfd);
    unlink(ipc);

    log_info("shutting down; final flush");
    flush_index(out);

    docs_free();
    terms_free();
    return 0;
}
