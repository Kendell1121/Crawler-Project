#ifndef CRAWLER_IPC_H
#define CRAWLER_IPC_H

#include <stddef.h>

/*
 * IPC over UNIX domain socket.
 *
 * Wire format: one message per line, fields tab-separated.
 *   DOC\t<docid>\t<depth>\t<filepath>\t<url>\n
 *
 * The crawler is the client; the indexer is the server. The indexer
 * accepts one connection at a time and reads lines until EOF, then
 * flushes its index to disk.
 */

/* Server: bind/listen on a UNIX socket, returning listening fd. */
int  ipc_listen(const char *path);

/* Client: connect to UNIX socket, returning the connected fd. */
int  ipc_connect(const char *path);

/* Send "DOC\tdocid\tdepth\tfilepath\turl\n" on fd. Returns 0 on success. */
int  ipc_send_doc(int fd, long docid, int depth, const char *filepath, const char *url);

/* Read one newline-terminated line into buf (NUL-terminated, without newline).
 * Returns >0 on success (length), 0 on EOF, -1 on error.
 * State for buffering is in *state (must be zero-initialized). */
typedef struct {
    char  buf[8192];
    int   start;
    int   end;
} ipc_reader_t;

int  ipc_read_line(int fd, ipc_reader_t *r, char *out, size_t outsz);

#endif
