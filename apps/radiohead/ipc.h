// SPDX-License-Identifier: AGPL-3.0-or-later
/* ipc: newline-delimited JSON on a local socket, one message a line, with a
 * file descriptor passed alongside a message when there is one (SCM_RIGHTS).
 * The same whether the socket is a socketpair inside the app, as now, or a
 * Unix socket between two processes, as when the UI and the service are split. */
#ifndef RADIO_IPC_H
#define RADIO_IPC_H
#include <stddef.h>

#define IPC_MAX 16384             /* the longest message */

struct ipc {
    int fd;
    char buf[IPC_MAX * 2];
    size_t n;
    size_t consumed;              /* the line handed out last, still at the front */
    int passed;                   /* a descriptor that came with the last read, or -1 */
};

void ipc_init(struct ipc *c, int fd);
/* Send one message (with its newline). passfd: a descriptor to pass, or -1. 0, or -1. */
int ipc_send(struct ipc *c, const char *line, size_t len, int passfd);
/* Read what has arrived: 0, or -1 when the other end has gone. */
int ipc_read(struct ipc *c);
/* The next whole line, NUL terminated and without its newline, or NULL. It
 * stays valid until the next ipc_next or ipc_read. */
char *ipc_next(struct ipc *c, size_t *len);
/* The descriptor that came with the messages read so far, taken (or -1). */
int ipc_take_fd(struct ipc *c);
#endif
