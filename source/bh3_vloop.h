#ifndef BH3_VLOOP_H
#define BH3_VLOOP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* In-process virtual TCP loopback sockets for offline server70 (127.0.0.1:8081 & 16100).
 * Occupies fd range [BH3_VLOOP_FD_BASE .. BH3_VLOOP_FD_BASE + BH3_VLOOP_MAX - 1]. */
#define BH3_VLOOP_FD_BASE 512
#define BH3_VLOOP_MAX     64

int     bh3_vloop_is_fd(int fd);
int     bh3_vloop_socket(int domain, int type, int proto);
int     bh3_vloop_socketpair(int domain, int type, int proto, int sv[2]);
int     bh3_vloop_close(int fd);
int     bh3_vloop_bind(int fd, const void *addr, unsigned addrlen);
int     bh3_vloop_listen(int fd, int backlog);
int     bh3_vloop_accept(int fd, void *addr, unsigned *addrlen);
int     bh3_vloop_connect(int fd, const void *addr, unsigned addrlen);
ssize_t bh3_vloop_send(int fd, const void *buf, size_t len, int flags);
ssize_t bh3_vloop_recv(int fd, void *buf, size_t len, int flags);
int     bh3_vloop_shutdown(int fd, int how);
int     bh3_vloop_setsockopt(int fd, int level, int optname, const void *optval, unsigned optlen);
int     bh3_vloop_getsockopt(int fd, int level, int optname, void *optval, unsigned *optlen);
int     bh3_vloop_getsockname(int fd, void *addr, unsigned *addrlen);
int     bh3_vloop_getpeername(int fd, void *addr, unsigned *addrlen);
int     bh3_vloop_set_nonblock(int fd, int nb);
int     bh3_vloop_get_nonblock(int fd);
int     bh3_vloop_bytes_avail(int fd);
int     bh3_vloop_poll(void *fds_ptr, unsigned long nfds, int timeout_ms);
int     bh3_vloop_select(int nfds, void *rfds, void *wfds, void *efds, void *tv_ptr);
int     bh3_vloop_is_listening(uint16_t port);

#endif /* BH3_VLOOP_H */
