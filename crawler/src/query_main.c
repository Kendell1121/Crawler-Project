/*
 * query: search the on-disk inverted index built by `indexer`.
 *
 * USAGE:
 *   query --index <dir>                       (interactive prompt mode)
 *   query --index <dir> <term1> [term2 ...]   (one-shot mode)
 *
 * In interactive mode, type a query (one or more whitespace-separated terms)
 * at the `query>` prompt and press Enter. Empty line, "quit", "exit", or
 * EOF (Ctrl+D) exits. All terms are AND-combined.
 */

#include <ctype.h>
#include <getopt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    long  docid;
    char *url;
} doc_t;

static int cmp_doc(const void *a, const void *b) {
    long la = ((const doc_t *)a)->docid;
    long lb = ((const doc_t *)b)->docid;
    return (la < lb) ? -1 : (la > lb) ? 1 : 0;
}

static int load_docs(const char *path, doc_t **out, size_t *out_n) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t cap = 256, n = 0;
    doc_t *arr = malloc(cap * sizeof(doc_t));
    char line[8192];
    while (fgets(line, sizeof line, f)) {
        size_t l = strlen(line);
        while (l && (line[l-1] == '\n' || line[l-1] == '\r')) line[--l] = '\0';
        char *t1 = strchr(line, '\t');  if (!t1) continue;
        *t1 = '\0';
        char *t2 = strchr(t1+1, '\t');  if (!t2) continue;
        *t2 = '\0';
        long did = atol(line);
        const char *url = t1 + 1;
        if (n == cap) { cap *= 2; arr = realloc(arr, cap * sizeof(doc_t)); }
        arr[n].docid = did;
        arr[n].url = strdup(url);
        n++;
    }
    fclose(f);
    qsort(arr, n, sizeof(doc_t), cmp_doc);
    *out = arr;
    *out_n = n;
    return 0;
}

static const char *url_for(doc_t *docs, size_t n, long docid) {
    /* binary search */
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (docs[m].docid < docid) lo = m + 1;
        else if (docs[m].docid > docid) hi = m;
        else return docs[m].url;
    }
    return NULL;
}

/* Look up term in dict.tsv. Returns 0 on hit, fills *off and *df. */
static int dict_lookup(const char *dict_path, const char *term, long *off, uint32_t *df) {
    FILE *f = fopen(dict_path, "r");
    if (!f) return -1;
    char line[8192];
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        size_t l = strlen(line);
        while (l && (line[l-1] == '\n' || line[l-1] == '\r')) line[--l] = '\0';
        char *t1 = strchr(line, '\t');  if (!t1) continue;
        *t1 = '\0';
        if (strcmp(line, term) != 0) continue;
        char *t2 = strchr(t1+1, '\t'); if (!t2) continue;
        *t2 = '\0';
        *off = atol(t1+1);
        *df  = (uint32_t)strtoul(t2+1, NULL, 10);
        found = 1;
        break;
    }
    fclose(f);
    return found ? 0 : 1;
}

/* Read sorted-ascending postings list from postings.bin at offset. */
static int read_postings(const char *postings_path, long off, uint32_t **out, uint32_t *n) {
    FILE *f = fopen(postings_path, "rb");
    if (!f) return -1;
    if (fseek(f, off, SEEK_SET) != 0) { fclose(f); return -1; }
    uint32_t df;
    if (fread(&df, sizeof df, 1, f) != 1) { fclose(f); return -1; }
    uint32_t *buf = malloc(df * sizeof(uint32_t));
    if (df && fread(buf, sizeof(uint32_t), df, f) != df) { free(buf); fclose(f); return -1; }
    fclose(f);
    *out = buf;
    *n = df;
    return 0;
}

/* Intersect two sorted ascending arrays, returning a newly allocated array. */
static uint32_t *intersect(const uint32_t *a, uint32_t na,
                           const uint32_t *b, uint32_t nb,
                           uint32_t *out_n) {
    uint32_t *out = malloc((na < nb ? na : nb) * sizeof(uint32_t) + 4);
    uint32_t i = 0, j = 0, k = 0;
    while (i < na && j < nb) {
        if (a[i] == b[j]) { out[k++] = a[i]; i++; j++; }
        else if (a[i] < b[j]) i++;
        else j++;
    }
    *out_n = k;
    return out;
}

static char *to_lower_dup(const char *s) {
    char *r = strdup(s);
    for (char *p = r; *p; p++) *p = (char)tolower((unsigned char)*p);
    return r;
}

static void usage(FILE *f) {
    fprintf(f,
        "USAGE:\n"
        "  query --index <dir>                       (interactive prompt)\n"
        "  query --index <dir> <term1> [term2 ...]   (one-shot)\n");
}

/*
 * Run a single AND query of nterms lower-cased terms. Prints results to
 * stdout. Returns 0 on success (whether or not matches were found).
 */
static int run_query(const char *dictp, const char *postp,
                     doc_t *docs, size_t ndocs,
                     char **terms, int nterms) {
    uint32_t *acc = NULL;
    uint32_t  acc_n = 0;
    int first = 1;

    for (int a = 0; a < nterms; a++) {
        char *term = to_lower_dup(terms[a]);
        long off; uint32_t df;
        int rc = dict_lookup(dictp, term, &off, &df);
        if (rc != 0) {
            free(acc); acc = NULL; acc_n = 0;
            free(term);
            printf("No documents matched all query terms.\n");
            return 0;
        }
        uint32_t *plist = NULL; uint32_t pn = 0;
        if (read_postings(postp, off, &plist, &pn) != 0) {
            fprintf(stderr, "could not read postings for term '%s'\n", term);
            free(term); free(acc);
            return 1;
        }
        free(term);

        if (first) {
            acc = plist; acc_n = pn; first = 0;
        } else {
            uint32_t out_n = 0;
            uint32_t *ix = intersect(acc, acc_n, plist, pn, &out_n);
            free(acc); free(plist);
            acc = ix; acc_n = out_n;
        }
        if (acc_n == 0) {
            free(acc);
            printf("No documents matched all query terms.\n");
            return 0;
        }
    }

    printf("Found %u matching document%s (AND across terms):\n",
           acc_n, acc_n == 1 ? "" : "s");
    for (uint32_t i = 0; i < acc_n; i++) {
        const char *u = url_for(docs, ndocs, (long)acc[i]);
        printf("%u %s\n", acc[i], u ? u : "(unknown url)");
    }
    free(acc);
    return 0;
}

/* Split a line on whitespace into argv-style tokens. Modifies the line. */
static int tokenize(char *line, char **out, int max) {
    int n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        out[n++] = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) { *p = '\0'; p++; }
    }
    return n;
}

int main(int argc, char **argv) {
    const char *idx = NULL;
    static struct option opts[] = {
        {"index", required_argument, 0, 'i'},
        {"help",  no_argument,       0, 'h'},
        {0,0,0,0}
    };
    int opt;
    while ((opt = getopt_long(argc, argv, "i:h", opts, NULL)) != -1) {
        switch (opt) {
            case 'i': idx = optarg; break;
            case 'h': usage(stdout); return 0;
            default:  usage(stderr); return 2;
        }
    }
    if (!idx) { usage(stderr); return 2; }

    char dictp[1024], postp[1024], docsp[1024];
    snprintf(dictp, sizeof dictp, "%s/dict.tsv", idx);
    snprintf(postp, sizeof postp, "%s/postings.bin", idx);
    snprintf(docsp, sizeof docsp, "%s/docs.tsv", idx);

    doc_t *docs = NULL;
    size_t ndocs = 0;
    if (load_docs(docsp, &docs, &ndocs) != 0) {
        fprintf(stderr, "could not open %s\n", docsp);
        fprintf(stderr,
            "  (did you run the crawler+indexer first to build the index?)\n");
        return 1;
    }

    int rc = 0;

    if (optind < argc) {
        /* one-shot mode: terms on the command line */
        rc = run_query(dictp, postp, docs, ndocs,
                       &argv[optind], argc - optind);
    } else {
        /* interactive mode */
        printf("Loaded %zu documents from %s\n", ndocs, idx);
        printf("Enter one or more search terms separated by spaces.\n");
        printf("Type 'quit' or press Ctrl+D to exit.\n");

        char line[8192];
        for (;;) {
            printf("query> ");
            fflush(stdout);
            if (!fgets(line, sizeof line, stdin)) {
                printf("\n");
                break;
            }
            size_t l = strlen(line);
            while (l && (line[l-1] == '\n' || line[l-1] == '\r')) line[--l] = '\0';
            if (l == 0) continue;
            if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) break;

            char *toks[64];
            int  nt = tokenize(line, toks, 64);
            if (nt == 0) continue;

            (void)run_query(dictp, postp, docs, ndocs, toks, nt);
            printf("\n");
        }
    }

    for (size_t i = 0; i < ndocs; i++) free(docs[i].url);
    free(docs);
    return rc;
}
