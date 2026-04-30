#include "ipc.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

int ipc_listen(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) { close(fd); errno = ENAMETOOLONG; return -1; }
    strcpy(addr.sun_path, path);

    unlink(path); /* best-effort cleanup of stale socket */
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) { close(fd); return -1; }
    if (listen(fd, 8) < 0) { close(fd); return -1; }
    return fd;
}

int ipc_connect(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) { close(fd); errno = ENAMETOOLONG; return -1; }
    strcpy(addr.sun_path, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) { close(fd); return -1; }
    return fd;
}

static int write_all(int fd, const char *buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, buf + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

int ipc_send_doc(int fd, long docid, int depth, const char *filepath, const char *url) {
    char line[8192];
    int n = snprintf(line, sizeof line, "DOC\t%ld\t%d\t%s\t%s\n",
                     docid, depth, filepath, url);
    if (n < 0 || (size_t)n >= sizeof line) return -1;
    return write_all(fd, line, (size_t)n);
}

int ipc_read_line(int fd, ipc_reader_t *r, char *out, size_t outsz) {
    size_t out_len = 0;
    for (;;) {
        /* Search current buffer for newline */
        for (int i = r->start; i < r->end; i++) {
            if (r->buf[i] == '\n') {
                size_t take = (size_t)(i - r->start);
                if (out_len + take >= outsz) take = outsz - out_len - 1;
                memcpy(out + out_len, r->buf + r->start, take);
                out_len += take;
                out[out_len] = '\0';
                r->start = i + 1;
                return (int)out_len;
            }
        }
        /* No newline. Drain what we have into out (but keep room for terminator). */
        size_t take = (size_t)(r->end - r->start);
        if (out_len + take >= outsz) take = outsz - out_len - 1;
        memcpy(out + out_len, r->buf + r->start, take);
        out_len += take;
        r->start = r->end = 0;

        ssize_t got = read(fd, r->buf, sizeof r->buf);
        if (got == 0) {
            if (out_len == 0) return 0;
            out[out_len] = '\0';
            return (int)out_len;
        }
        if (got < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        r->end = (int)got;
    }
}
