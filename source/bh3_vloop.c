/* bh3_vloop.c -- Thread-safe in-process virtual TCP loopback sockets for
 * Honkai Impact 3rd v7.0 offline server70 (127.0.0.1:8081 & 16100).
 * Uses Horizon OS libnx Mutex + CondVar for monotonic nanosecond timeouts. */
#include "bh3_vloop.h"
#include "hf_log.h"
#include "libc_shim.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define VL_RING_CAP   (1024u * 1024u)
#define VL_ACC_CAP    16

/* Bionic AArch64 errno constants */
#define VL_EAGAIN       11
#define VL_EBADF        9
#define VL_EINVAL       22
#define VL_EMFILE       24
#define VL_EPIPE        32
#define VL_EADDRINUSE   98
#define VL_ENOTCONN     107
#define VL_ECONNREFUSED 111
#define VL_ECONNRESET   104

/* Socket / poll / msg flags */
#define VL_MSG_PEEK     0x2
#define VL_MSG_DONTWAIT 0x40
#define VL_SOCK_NONBLK  0x800
#define VL_POLLIN       0x1
#define VL_POLLOUT      0x4
#define VL_POLLERR      0x8
#define VL_POLLHUP      0x10

#define VL_SHUT_RD      0
#define VL_SHUT_WR      1
#define VL_SHUT_RDWR    2

typedef enum {
  VL_IDLE = 0,
  VL_OPEN,
  VL_BOUND,
  VL_LISTENING,
  VL_CONNECTED,
  VL_CLOSED
} VlState;

typedef struct {
  int      used;
  VlState  state;
  int      domain;
  int      type;      /* SOCK_STREAM=1, SOCK_DGRAM=2 */
  int      proto;
  int      nonblock;
  uint16_t bound_port;
  uint16_t peer_port;

  int      peer_slot; /* -1 if disconnected */
  int      rx_eof;
  int      tx_shut;
  uint64_t rcv_timeout_ns;
  uint64_t snd_timeout_ns;

  uint8_t *rx_buf;
  size_t   rx_head;
  size_t   rx_tail;
  size_t   rx_count;

  int      acc_q[VL_ACC_CAP];
  int      acc_head;
  int      acc_tail;
  int      acc_cnt;
} VlSock;

static VlSock  g_vl[BH3_VLOOP_MAX];
static Mutex   g_vl_mtx;
static CondVar g_vl_cv;
static volatile int g_vl_inited = 0;
static uint16_t g_ephemeral_port = 41000;

static void vl_init_once(void) {
  if (__atomic_load_n(&g_vl_inited, __ATOMIC_ACQUIRE)) return;
  static Mutex init_mtx = 0;
  mutexLock(&init_mtx);
  if (!g_vl_inited) {
    mutexInit(&g_vl_mtx);
    condvarInit(&g_vl_cv);
    memset(g_vl, 0, sizeof(g_vl));
    for (int i = 0; i < BH3_VLOOP_MAX; i++) g_vl[i].peer_slot = -1;
    __atomic_store_n(&g_vl_inited, 1, __ATOMIC_RELEASE);
  }
  mutexUnlock(&init_mtx);
}

static uint64_t vl_now_ns(void) {
  return armTicksToNs(armGetSystemTick());
}

static int vl_fd_to_slot(int fd) {
  if (fd < BH3_VLOOP_FD_BASE || fd >= BH3_VLOOP_FD_BASE + BH3_VLOOP_MAX) return -1;
  return fd - BH3_VLOOP_FD_BASE;
}

int bh3_vloop_is_fd(int fd) {
  return vl_fd_to_slot(fd) >= 0;
}

static int vl_alloc_slot_locked(int domain, int type, int proto) {
  for (int i = 0; i < BH3_VLOOP_MAX; i++) {
    if (!g_vl[i].used) {
      VlSock *s = &g_vl[i];
      memset(s, 0, sizeof(*s));
      s->used      = 1;
      s->state     = VL_OPEN;
      s->domain    = domain;
      s->type      = (type & 0xF) ? (type & 0xF) : 1;
      s->proto     = proto;
      s->nonblock  = (type & VL_SOCK_NONBLK) ? 1 : 0;
      s->peer_slot = -1;
      return i;
    }
  }
  return -1;
}

static void vl_free_ring_locked(VlSock *s) {
  if (s->rx_buf) {
    free(s->rx_buf);
    s->rx_buf = NULL;
  }
  s->rx_head = s->rx_tail = s->rx_count = 0;
}

static void vl_fill_sockaddr(void *addr, unsigned *addrlen, uint16_t port) {
  if (!addr || !addrlen || *addrlen < 16) return;
  uint8_t *b = (uint8_t *)addr;
  memset(b, 0, 16);
  b[0] = 2; b[1] = 0; /* AF_INET */
  b[2] = (uint8_t)(port >> 8);
  b[3] = (uint8_t)(port & 0xFF);
  b[4] = 127; b[5] = 0; b[6] = 0; b[7] = 1;
  *addrlen = 16;
}

static uint16_t vl_parse_port(const void *addr, unsigned addrlen) {
  if (!addr || addrlen < 4) return 0;
  const uint8_t *b = (const uint8_t *)addr;
  uint16_t fam = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
  if (fam == 2 /* AF_INET */ || fam == 10 /* AF_INET6 */) {
    return (uint16_t)(((uint16_t)b[2] << 8) | b[3]);
  }
  return 0;
}

static int vl_wait_timeout_locked(uint64_t deadline_ns, int has_deadline) {
  HfGcParkFrame pf;
  if (has_deadline) {
    uint64_t now = vl_now_ns();
    if (now >= deadline_ns) return -1;
    uint64_t rem = deadline_ns - now;
    if (rem > 50000000ULL) rem = 50000000ULL;
    HF_GC_PARK_ENTER(pf);
    Result rc = condvarWaitTimeout(&g_vl_cv, &g_vl_mtx, rem);
    HF_GC_PARK_EXIT_NX(pf, &g_vl_mtx);
    (void)rc;
    return (vl_now_ns() >= deadline_ns) ? -1 : 0;
  }
  HF_GC_PARK_ENTER(pf);
  condvarWaitTimeout(&g_vl_cv, &g_vl_mtx, 50000000ULL);
  HF_GC_PARK_EXIT_NX(pf, &g_vl_mtx);
  return 0;
}

static void vl_close_slot_locked(int slot) {
  VlSock *s = &g_vl[slot];
  if (!s->used) return;
  if (s->peer_slot >= 0 && s->peer_slot < BH3_VLOOP_MAX) {
    VlSock *peer = &g_vl[s->peer_slot];
    if (peer->used) {
      peer->rx_eof = 1;
      if (peer->peer_slot == slot) peer->peer_slot = -1;
    }
  }
  /* Close any queued unaccepted server sockets */
  while (s->acc_cnt > 0) {
    int cslot = s->acc_q[s->acc_head];
    s->acc_head = (s->acc_head + 1) % VL_ACC_CAP;
    s->acc_cnt--;
    if (cslot >= 0 && cslot < BH3_VLOOP_MAX && g_vl[cslot].used) {
      vl_close_slot_locked(cslot);
    }
  }
  vl_free_ring_locked(s);
  s->peer_slot = -1;
  s->state     = VL_CLOSED;
  s->used      = 0;
}

int bh3_vloop_socket(int domain, int type, int proto) {
  vl_init_once();
  mutexLock(&g_vl_mtx);
  int slot = vl_alloc_slot_locked(domain, type, proto);
  mutexUnlock(&g_vl_mtx);
  if (slot < 0) { errno = VL_EMFILE; return -1; }
  return BH3_VLOOP_FD_BASE + slot;
}

int bh3_vloop_socketpair(int domain, int type, int proto, int sv[2]) {
  if (!sv) { errno = VL_EINVAL; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  int a = vl_alloc_slot_locked(domain, type, proto);
  if (a < 0) { mutexUnlock(&g_vl_mtx); errno = VL_EMFILE; return -1; }
  int b = vl_alloc_slot_locked(domain, type, proto);
  if (b < 0) { g_vl[a].used = 0; mutexUnlock(&g_vl_mtx); errno = VL_EMFILE; return -1; }
  uint8_t *rb_a = (uint8_t *)malloc(VL_RING_CAP);
  uint8_t *rb_b = (uint8_t *)malloc(VL_RING_CAP);
  if (!rb_a || !rb_b) {
    free(rb_a); free(rb_b);
    g_vl[a].used = 0; g_vl[b].used = 0;
    mutexUnlock(&g_vl_mtx);
    errno = ENOMEM;
    return -1;
  }
  g_vl[a].rx_buf = rb_a; g_vl[a].state = VL_CONNECTED; g_vl[a].peer_slot = b;
  g_vl[b].rx_buf = rb_b; g_vl[b].state = VL_CONNECTED; g_vl[b].peer_slot = a;
  condvarWakeAll(&g_vl_cv);
  mutexUnlock(&g_vl_mtx);
  sv[0] = BH3_VLOOP_FD_BASE + a;
  sv[1] = BH3_VLOOP_FD_BASE + b;
  return 0;
}

int bh3_vloop_close(int fd) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  vl_close_slot_locked(slot);
  condvarWakeAll(&g_vl_cv);
  mutexUnlock(&g_vl_mtx);
  return 0;
}

int bh3_vloop_bind(int fd, const void *addr, unsigned addrlen) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  uint16_t port = vl_parse_port(addr, addrlen);
  mutexLock(&g_vl_mtx);
  VlSock *s = &g_vl[slot];
  if (!s->used) { mutexUnlock(&g_vl_mtx); errno = VL_EBADF; return -1; }
  if (port == 0) port = g_ephemeral_port++;
  s->bound_port = port;
  s->state = VL_BOUND;
  mutexUnlock(&g_vl_mtx);
  if (port == 8081 || port == 16100 || port == 80 || port == 443) {
    hf_log_printf("[vloop] bind(fd=%d, 127.0.0.1:%u)\n", fd, (unsigned)port);
  }
  return 0;
}

int bh3_vloop_listen(int fd, int backlog) {
  (void)backlog;
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  VlSock *s = &g_vl[slot];
  if (!s->used) { mutexUnlock(&g_vl_mtx); errno = VL_EBADF; return -1; }
  s->state = VL_LISTENING;
  uint16_t port = s->bound_port;
  condvarWakeAll(&g_vl_cv);
  mutexUnlock(&g_vl_mtx);
  hf_log_printf("[vloop] listen(fd=%d, port=%u)\n", fd, (unsigned)port);
  return 0;
}

int bh3_vloop_is_listening(uint16_t port) {
  vl_init_once();
  int yes = 0;
  mutexLock(&g_vl_mtx);
  for (int i = 0; i < BH3_VLOOP_MAX; i++) {
    if (g_vl[i].used && g_vl[i].state == VL_LISTENING && g_vl[i].bound_port == port) {
      yes = 1;
      break;
    }
  }
  mutexUnlock(&g_vl_mtx);
  return yes;
}

int bh3_vloop_connect(int fd, const void *addr, unsigned addrlen) {
  int cslot = vl_fd_to_slot(fd);
  if (cslot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  uint16_t port = vl_parse_port(addr, addrlen);
  const uint8_t *b = (const uint8_t *)addr;
  static int s_clogs = 0;
  if (addr && addrlen >= 8 && b[0] == 2 && s_clogs++ < 48) {
    hf_log_printf("[vloop] connect(fd=%d, %u.%u.%u.%u:%u)\n",
                  fd, (unsigned)b[4], (unsigned)b[5], (unsigned)b[6], (unsigned)b[7],
                  (unsigned)port);
  }
  mutexLock(&g_vl_mtx);
  VlSock *cli = &g_vl[cslot];
  if (!cli->used) { mutexUnlock(&g_vl_mtx); errno = VL_EBADF; return -1; }

  int lslot = -1;
  for (int i = 0; i < BH3_VLOOP_MAX; i++) {
    if (g_vl[i].used && g_vl[i].state == VL_LISTENING && g_vl[i].bound_port == port) {
      lslot = i;
      break;
    }
  }
  if (lslot < 0 || g_vl[lslot].acc_cnt >= VL_ACC_CAP) {
    mutexUnlock(&g_vl_mtx);
    errno = VL_ECONNREFUSED;
    return -1;
  }

  int sslot = vl_alloc_slot_locked(2, 1, 0);
  if (sslot < 0) {
    mutexUnlock(&g_vl_mtx);
    errno = VL_EMFILE;
    return -1;
  }

  uint8_t *rb_c = (uint8_t *)malloc(VL_RING_CAP);
  uint8_t *rb_s = (uint8_t *)malloc(VL_RING_CAP);
  if (!rb_c || !rb_s) {
    free(rb_c); free(rb_s);
    g_vl[sslot].used = 0;
    mutexUnlock(&g_vl_mtx);
    errno = ENOMEM;
    return -1;
  }

  if (cli->bound_port == 0) cli->bound_port = g_ephemeral_port++;
  cli->rx_buf     = rb_c;
  cli->rx_head    = cli->rx_tail = cli->rx_count = 0;
  cli->peer_slot  = sslot;
  cli->peer_port  = port;
  cli->rx_eof     = 0;
  cli->tx_shut    = 0;
  cli->state      = VL_CONNECTED;

  VlSock *srv     = &g_vl[sslot];
  srv->rx_buf     = rb_s;
  srv->rx_head    = srv->rx_tail = srv->rx_count = 0;
  srv->bound_port = port;
  srv->peer_slot  = cslot;
  srv->peer_port  = cli->bound_port;
  srv->rx_eof     = 0;
  srv->tx_shut    = 0;
  srv->state      = VL_CONNECTED;

  VlSock *lst = &g_vl[lslot];
  lst->acc_q[lst->acc_tail] = sslot;
  lst->acc_tail = (lst->acc_tail + 1) % VL_ACC_CAP;
  lst->acc_cnt++;

  condvarWakeAll(&g_vl_cv);
  mutexUnlock(&g_vl_mtx);
  return 0;
}

int bh3_vloop_accept(int fd, void *addr, unsigned *addrlen) {
  int lslot = vl_fd_to_slot(fd);
  if (lslot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  VlSock *lst = &g_vl[lslot];
  if (!lst->used || lst->state != VL_LISTENING) {
    mutexUnlock(&g_vl_mtx);
    errno = VL_EINVAL;
    return -1;
  }
  int has_dl = (lst->rcv_timeout_ns > 0);
  uint64_t dl = has_dl ? (vl_now_ns() + lst->rcv_timeout_ns) : 0;
  while (lst->used && lst->state == VL_LISTENING && lst->acc_cnt == 0) {
    if (lst->nonblock) {
      mutexUnlock(&g_vl_mtx);
      errno = VL_EAGAIN;
      return -1;
    }
    if (vl_wait_timeout_locked(dl, has_dl) != 0) {
      mutexUnlock(&g_vl_mtx);
      errno = VL_EAGAIN;
      return -1;
    }
  }
  if (!lst->used || lst->acc_cnt == 0) {
    mutexUnlock(&g_vl_mtx);
    errno = VL_EBADF;
    return -1;
  }
  int sslot = lst->acc_q[lst->acc_head];
  lst->acc_head = (lst->acc_head + 1) % VL_ACC_CAP;
  lst->acc_cnt--;
  uint16_t pport = g_vl[sslot].peer_port;
  condvarWakeAll(&g_vl_cv);
  mutexUnlock(&g_vl_mtx);
  vl_fill_sockaddr(addr, addrlen, pport);
  return BH3_VLOOP_FD_BASE + sslot;
}

ssize_t bh3_vloop_send(int fd, const void *buf, size_t len, int flags) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  if (!buf && len > 0) { errno = VL_EINVAL; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  VlSock *s = &g_vl[slot];
  if (!s->used) { mutexUnlock(&g_vl_mtx); errno = VL_EBADF; return -1; }
  if (s->type == 2) { mutexUnlock(&g_vl_mtx); return (ssize_t)len; }
  if (s->state != VL_CONNECTED) { mutexUnlock(&g_vl_mtx); errno = VL_ENOTCONN; return -1; }
  if (s->tx_shut || s->peer_slot < 0 || !g_vl[s->peer_slot].used) {
    mutexUnlock(&g_vl_mtx);
    errno = VL_EPIPE;
    return -1;
  }
  if (len == 0) { mutexUnlock(&g_vl_mtx); return 0; }

  int nb = s->nonblock || ((flags & VL_MSG_DONTWAIT) != 0);
  int has_dl = (s->snd_timeout_ns > 0);
  uint64_t dl = has_dl ? (vl_now_ns() + s->snd_timeout_ns) : 0;

  while (s->used && s->peer_slot >= 0 && g_vl[s->peer_slot].used && !s->tx_shut) {
    VlSock *peer = &g_vl[s->peer_slot];
    if (!peer->rx_buf) { mutexUnlock(&g_vl_mtx); errno = VL_EPIPE; return -1; }
    size_t space = VL_RING_CAP - peer->rx_count;
    if (space > 0) {
      size_t n = (len < space) ? len : space;
      size_t first = VL_RING_CAP - peer->rx_tail;
      if (first > n) first = n;
      memcpy(peer->rx_buf + peer->rx_tail, buf, first);
      if (n > first) {
        memcpy(peer->rx_buf, (const uint8_t *)buf + first, n - first);
      }
      peer->rx_tail = (peer->rx_tail + n) % VL_RING_CAP;
      peer->rx_count += n;
      condvarWakeAll(&g_vl_cv);
      mutexUnlock(&g_vl_mtx);
      return (ssize_t)n;
    }
    if (nb) { mutexUnlock(&g_vl_mtx); errno = VL_EAGAIN; return -1; }
    if (vl_wait_timeout_locked(dl, has_dl) != 0) {
      mutexUnlock(&g_vl_mtx);
      errno = VL_EAGAIN;
      return -1;
    }
  }
  mutexUnlock(&g_vl_mtx);
  errno = VL_EPIPE;
  return -1;
}

ssize_t bh3_vloop_recv(int fd, void *buf, size_t len, int flags) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  if (!buf && len > 0) { errno = VL_EINVAL; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  VlSock *s = &g_vl[slot];
  if (!s->used) { mutexUnlock(&g_vl_mtx); errno = VL_EBADF; return -1; }
  if (s->state != VL_CONNECTED) { mutexUnlock(&g_vl_mtx); errno = VL_ENOTCONN; return -1; }
  if (len == 0) { mutexUnlock(&g_vl_mtx); return 0; }

  int nb   = s->nonblock || ((flags & VL_MSG_DONTWAIT) != 0);
  int peek = ((flags & VL_MSG_PEEK) != 0);
  int has_dl = (s->rcv_timeout_ns > 0);
  uint64_t dl = has_dl ? (vl_now_ns() + s->rcv_timeout_ns) : 0;

  while (s->used && s->rx_count == 0 && !s->rx_eof) {
    if (nb) { mutexUnlock(&g_vl_mtx); errno = VL_EAGAIN; return -1; }
    if (vl_wait_timeout_locked(dl, has_dl) != 0) {
      mutexUnlock(&g_vl_mtx);
      errno = VL_EAGAIN;
      return -1;
    }
  }
  if (!s->used) { mutexUnlock(&g_vl_mtx); errno = VL_EBADF; return -1; }
  if (s->rx_count == 0 && s->rx_eof) {
    mutexUnlock(&g_vl_mtx);
    return 0; /* clean EOF */
  }
  size_t n = (len < s->rx_count) ? len : s->rx_count;
  size_t first = VL_RING_CAP - s->rx_head;
  if (first > n) first = n;
  memcpy(buf, s->rx_buf + s->rx_head, first);
  if (n > first) {
    memcpy((uint8_t *)buf + first, s->rx_buf, n - first);
  }
  if (!peek) {
    s->rx_head = (s->rx_head + n) % VL_RING_CAP;
    s->rx_count -= n;
    condvarWakeAll(&g_vl_cv);
  }
  mutexUnlock(&g_vl_mtx);
  return (ssize_t)n;
}

int bh3_vloop_shutdown(int fd, int how) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  VlSock *s = &g_vl[slot];
  if (!s->used) { mutexUnlock(&g_vl_mtx); errno = VL_EBADF; return -1; }
  if (how == VL_SHUT_WR || how == VL_SHUT_RDWR) {
    s->tx_shut = 1;
    if (s->peer_slot >= 0 && g_vl[s->peer_slot].used) {
      g_vl[s->peer_slot].rx_eof = 1;
    }
  }
  if (how == VL_SHUT_RD || how == VL_SHUT_RDWR) {
    s->rx_eof = 1;
  }
  condvarWakeAll(&g_vl_cv);
  mutexUnlock(&g_vl_mtx);
  return 0;
}

int bh3_vloop_setsockopt(int fd, int level, int optname, const void *optval, unsigned optlen) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  if (level == 1 /* SOL_SOCKET */ && optval && optlen >= 16) {
    struct VlTimeval { int64_t tv_sec; int64_t tv_usec; };
    const struct VlTimeval *tv = (const struct VlTimeval *)optval;
    uint64_t ns = 0;
    if (tv->tv_sec > 0 || tv->tv_usec > 0) {
      int64_t sec = tv->tv_sec > 0 ? tv->tv_sec : 0;
      int64_t usec = tv->tv_usec > 0 ? tv->tv_usec : 0;
      ns = (uint64_t)sec * 1000000000ULL + (uint64_t)usec * 1000ULL;
    }
    mutexLock(&g_vl_mtx);
    if (optname == 20 /* SO_RCVTIMEO */) g_vl[slot].rcv_timeout_ns = ns;
    else if (optname == 21 /* SO_SNDTIMEO */) g_vl[slot].snd_timeout_ns = ns;
    mutexUnlock(&g_vl_mtx);
  }
  return 0;
}

int bh3_vloop_getsockopt(int fd, int level, int optname, void *optval, unsigned *optlen) {
  (void)level;
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  if (optval && optlen && *optlen >= 4) {
    mutexLock(&g_vl_mtx);
    int stype = g_vl[slot].type;
    mutexUnlock(&g_vl_mtx);
    int v = 0;
    if (optname == 3 /* SO_TYPE */) v = stype;
    else if (optname == 7 /* SO_SNDBUF */ || optname == 8 /* SO_RCVBUF */) v = (int)VL_RING_CAP;
    *(int *)optval = v;
    *optlen = 4;
  }
  return 0;
}

int bh3_vloop_getsockname(int fd, void *addr, unsigned *addrlen) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  uint16_t port = g_vl[slot].bound_port;
  mutexUnlock(&g_vl_mtx);
  if (port == 0) port = (uint16_t)(40000 + slot);
  vl_fill_sockaddr(addr, addrlen, port);
  return 0;
}

int bh3_vloop_getpeername(int fd, void *addr, unsigned *addrlen) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) { errno = VL_EBADF; return -1; }
  vl_init_once();
  mutexLock(&g_vl_mtx);
  if (!g_vl[slot].used || g_vl[slot].state != VL_CONNECTED) {
    mutexUnlock(&g_vl_mtx);
    errno = VL_ENOTCONN;
    return -1;
  }
  uint16_t port = g_vl[slot].peer_port;
  mutexUnlock(&g_vl_mtx);
  vl_fill_sockaddr(addr, addrlen, port);
  return 0;
}

int bh3_vloop_set_nonblock(int fd, int nb) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) return -1;
  vl_init_once();
  mutexLock(&g_vl_mtx);
  g_vl[slot].nonblock = nb ? 1 : 0;
  mutexUnlock(&g_vl_mtx);
  return 0;
}

int bh3_vloop_get_nonblock(int fd) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) return 0;
  vl_init_once();
  mutexLock(&g_vl_mtx);
  int nb = g_vl[slot].nonblock;
  mutexUnlock(&g_vl_mtx);
  return nb;
}

int bh3_vloop_bytes_avail(int fd) {
  int slot = vl_fd_to_slot(fd);
  if (slot < 0) return 0;
  vl_init_once();
  mutexLock(&g_vl_mtx);
  int n = (int)g_vl[slot].rx_count;
  mutexUnlock(&g_vl_mtx);
  return n;
}

static short vl_revents_locked(int slot, short events) {
  VlSock *s = &g_vl[slot];
  if (!s->used) return VL_POLLERR;
  short rev = 0;
  if (events & VL_POLLIN) {
    if ((s->state == VL_LISTENING && s->acc_cnt > 0) ||
        (s->state == VL_CONNECTED && (s->rx_count > 0 || s->rx_eof))) {
      rev |= VL_POLLIN;
    }
  }
  if (events & VL_POLLOUT) {
    if (s->state == VL_CONNECTED && s->peer_slot >= 0 && !s->tx_shut &&
        g_vl[s->peer_slot].used && g_vl[s->peer_slot].rx_count < VL_RING_CAP) {
      rev |= VL_POLLOUT;
    }
  }
  if (s->state == VL_CONNECTED && s->rx_eof && s->rx_count == 0) {
    rev |= VL_POLLHUP;
  }
  return rev;
}

int bh3_vloop_poll(void *fds_ptr, unsigned long nfds, int timeout_ms) {
  struct VlPollFd { int fd; short events; short revents; };
  struct VlPollFd *pf = (struct VlPollFd *)fds_ptr;
  if (!pf || nfds == 0) {
    if (timeout_ms > 0) svcSleepThread((uint64_t)(timeout_ms > 20 ? 20 : timeout_ms) * 1000000ULL);
    return 0;
  }
  vl_init_once();
  int has_dl = (timeout_ms >= 0);
  uint64_t dl = has_dl ? (vl_now_ns() + (uint64_t)timeout_ms * 1000000ULL) : 0;

  mutexLock(&g_vl_mtx);
  for (;;) {
    int ready = 0;
    for (unsigned long i = 0; i < nfds; i++) {
      pf[i].revents = 0;
      int slot = vl_fd_to_slot(pf[i].fd);
      if (slot >= 0) {
        short rev = vl_revents_locked(slot, pf[i].events);
        pf[i].revents = rev;
        if (rev) ready++;
      }
    }
    if (ready > 0 || timeout_ms == 0) {
      mutexUnlock(&g_vl_mtx);
      return ready;
    }
    if (vl_wait_timeout_locked(dl, has_dl) != 0) {
      mutexUnlock(&g_vl_mtx);
      return 0;
    }
  }
}

static int vl_fdset_test(const uint64_t *bits, int fd) {
  if (!bits || fd < 0 || fd >= 1024) return 0;
  return (int)((bits[fd >> 6] >> (fd & 63)) & 1ULL);
}

static void vl_fdset_set(uint64_t *bits, int fd) {
  if (!bits || fd < 0 || fd >= 1024) return;
  bits[fd >> 6] |= (1ULL << (fd & 63));
}

int bh3_vloop_select(int nfds, void *rfds, void *wfds, void *efds, void *tv_ptr) {
  vl_init_once();
  uint64_t in_r[16], in_w[16];
  memset(in_r, 0, sizeof(in_r));
  memset(in_w, 0, sizeof(in_w));
  int words = (nfds > 0) ? ((nfds + 63) / 64) : 0;
  if (words > 16) words = 16;
  if (rfds && words > 0) memcpy(in_r, rfds, (size_t)words * 8u);
  if (wfds && words > 0) memcpy(in_w, wfds, (size_t)words * 8u);

  int has_dl = 0;
  uint64_t dl = 0;
  int zero_to = 0;
  if (tv_ptr) {
    struct VlTimeval { int64_t tv_sec; int64_t tv_usec; };
    const struct VlTimeval *tv = (const struct VlTimeval *)tv_ptr;
    int64_t us = tv->tv_sec * 1000000LL + tv->tv_usec;
    if (us <= 0) {
      zero_to = 1;
    } else {
      has_dl = 1;
      dl = vl_now_ns() + (uint64_t)us * 1000ULL;
    }
  }

  mutexLock(&g_vl_mtx);
  for (;;) {
    uint64_t out_r[16], out_w[16], out_e[16];
    memset(out_r, 0, sizeof(out_r));
    memset(out_w, 0, sizeof(out_w));
    memset(out_e, 0, sizeof(out_e));
    int ready = 0;
    for (int i = 0; i < BH3_VLOOP_MAX; i++) {
      int fd = BH3_VLOOP_FD_BASE + i;
      if (fd >= nfds) break;
      int want_r = vl_fdset_test(in_r, fd);
      int want_w = vl_fdset_test(in_w, fd);
      if (!want_r && !want_w) continue;
      short ev = (want_r ? VL_POLLIN : 0) | (want_w ? VL_POLLOUT : 0);
      short rev = vl_revents_locked(i, ev);
      if (want_r && (rev & (VL_POLLIN | VL_POLLHUP))) { vl_fdset_set(out_r, fd); ready++; }
      if (want_w && (rev & VL_POLLOUT))               { vl_fdset_set(out_w, fd); ready++; }
    }
    if (ready > 0 || zero_to) {
      if (rfds && words > 0) memcpy(rfds, out_r, (size_t)words * 8u);
      if (wfds && words > 0) memcpy(wfds, out_w, (size_t)words * 8u);
      if (efds && words > 0) memcpy(efds, out_e, (size_t)words * 8u);
      mutexUnlock(&g_vl_mtx);
      return ready;
    }
    if (vl_wait_timeout_locked(dl, has_dl) != 0) {
      if (rfds && words > 0) memset(rfds, 0, (size_t)words * 8u);
      if (wfds && words > 0) memset(wfds, 0, (size_t)words * 8u);
      if (efds && words > 0) memset(efds, 0, (size_t)words * 8u);
      mutexUnlock(&g_vl_mtx);
      return 0;
    }
  }
}
