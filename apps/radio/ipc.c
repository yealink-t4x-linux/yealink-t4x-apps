// SPDX-License-Identifier: AGPL-3.0-or-later
/* ipc: JSON lines on a local socket. See ipc.h. */
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "ipc.h"

void ipc_init(struct ipc *c, int fd)
{
    c->fd = fd;
    c->n = 0;
    c->consumed = 0;
    c->passed = -1;
}

static void drop_consumed(struct ipc *c)
{
    if (!c->consumed) return;
    memmove(c->buf, c->buf + c->consumed, c->n - c->consumed);
    c->n -= c->consumed;
    c->consumed = 0;
}

int ipc_send(struct ipc *c, const char *line, size_t len, int passfd)
{
    struct iovec iov = {(void *)line, len};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    if (passfd >= 0) {
        memset(cbuf, 0, sizeof cbuf);
        m.msg_control = cbuf;
        m.msg_controllen = sizeof cbuf;
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &passfd, sizeof(int));
    }
    for (;;) {
        ssize_t r = sendmsg(c->fd, &m, MSG_NOSIGNAL);
        if (r == (ssize_t)len) return 0;
        if (r < 0 && errno == EINTR) continue;
        return -1;   /* a seqpacket socket sends all or nothing; a stream socket this small, the same in practice */
    }
}

int ipc_read(struct ipc *c)
{
    drop_consumed(c);
    if (c->n >= sizeof c->buf - 1) c->n = 0;   /* a line too long: throw it all away */
    struct iovec iov = {c->buf + c->n, sizeof c->buf - 1 - c->n};
    char cbuf[CMSG_SPACE(sizeof(int) * 4)];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    ssize_t r = recvmsg(c->fd, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (r == 0) return -1;
    if (r < 0) return errno == EAGAIN || errno == EINTR ? 0 : -1;
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
        int nfd = (int)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < nfd; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(h) + i * sizeof(int), sizeof fd);
            if (c->passed >= 0) close(c->passed);
            c->passed = fd;
        }
    }
    c->n += (size_t)r;
    return 0;
}

char *ipc_next(struct ipc *c, size_t *len)
{
    drop_consumed(c);
    char *nl = memchr(c->buf, '\n', c->n);
    if (!nl) return NULL;
    *nl = 0;
    *len = (size_t)(nl - c->buf);
    c->consumed = *len + 1;
    return c->buf;
}

int ipc_take_fd(struct ipc *c)
{
    int fd = c->passed;
    c->passed = -1;
    return fd;
}
