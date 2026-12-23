/* libslirp user-mode network (see net.hh) */
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <arpa/inet.h>
#include <poll.h>
#include <libslirp.h>
/* libslirp before 4.8 (Ubuntu 24.04 has 4.7) names these differently */
#if !SLIRP_CHECK_VERSION(4, 8, 0)
typedef ssize_t slirp_ssize_t;
typedef int slirp_os_socket;
#define register_poll_socket register_poll_fd
#define unregister_poll_socket unregister_poll_fd
#define slirp_pollfds_fill_socket slirp_pollfds_fill
#endif
#include "net.hh"

static int64_t host_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

static slirp_ssize_t cb_send(const void *buf, size_t len, void *opaque) {
  net_t *n = (net_t *)opaque;
  if (n->rx.size() < 512) {                 /* else drop; TCP retransmits */
    const uint8_t *p = (const uint8_t *)buf;
    n->rx.emplace_back(p, p + len);
  }
  return (slirp_ssize_t)len;
}
static void cb_guest_error(const char *msg, void *) { fprintf(stderr, "net: guest error: %s\n", msg); }
static int64_t cb_clock(void *) { return host_ns(); }
static void *cb_timer_new(SlirpTimerCb cb, void *cb_opaque, void *opaque) {
  net_t *n = (net_t *)opaque;
  auto *t = new net_t::timer_t{cb, cb_opaque, -1};
  n->timers.push_back(t);
  return t;
}
static void cb_timer_free(void *timer, void *opaque) {
  net_t *n = (net_t *)opaque;
  auto *t = (net_t::timer_t *)timer;
  n->timers.erase(std::remove(n->timers.begin(), n->timers.end(), t), n->timers.end());
  delete t;
}
static void cb_timer_mod(void *timer, int64_t expire_ms, void *) { ((net_t::timer_t *)timer)->expire_ms = expire_ms; }
static void cb_register_poll(slirp_os_socket, void *) {}
static void cb_unregister_poll(slirp_os_socket, void *) {}
static void cb_notify(void *) {}

net_t::net_t() {
  SlirpConfig cfg;
  memset(&cfg, 0, sizeof cfg);
  cfg.version = 4;
  cfg.in_enabled = true;
  inet_pton(AF_INET, "10.0.2.0", &cfg.vnetwork);
  inet_pton(AF_INET, "255.255.255.0", &cfg.vnetmask);
  inet_pton(AF_INET, "10.0.2.2", &cfg.vhost);
  inet_pton(AF_INET, "10.0.2.15", &cfg.vdhcp_start);
  inet_pton(AF_INET, "10.0.2.3", &cfg.vnameserver);
  cfg.vhostname = "q800";
  cfg.if_mtu = cfg.if_mru = 1500;
  static SlirpCb cb;
  memset(&cb, 0, sizeof cb);
  cb.send_packet = cb_send;
  cb.guest_error = cb_guest_error;
  cb.clock_get_ns = cb_clock;
  cb.timer_new = cb_timer_new;
  cb.timer_free = cb_timer_free;
  cb.timer_mod = cb_timer_mod;
  cb.register_poll_socket = cb_register_poll;
  cb.unregister_poll_socket = cb_unregister_poll;
  cb.notify = cb_notify;
  slirp = slirp_new(&cfg, &cb, this);
  if (!slirp) fprintf(stderr, "net: slirp_new failed\n");
  else fprintf(stderr, "net: user-mode network (slirp %s): guest 10.0.2.15, gateway 10.0.2.2, DNS 10.0.2.3\n", slirp_version_string());
}

net_t::~net_t() {
  if (slirp) slirp_cleanup(slirp);
}

void net_t::send(const uint8_t *frame, uint32_t len) {
  if (slirp) slirp_input(slirp, frame, (int)len);
}

struct poll_set { std::vector<struct pollfd> fds; };

static int add_poll(slirp_os_socket fd, int events, void *opaque) {
  poll_set *ps = (poll_set *)opaque;
  short ev = 0;
  if (events & SLIRP_POLL_IN) ev |= POLLIN;
  if (events & SLIRP_POLL_OUT) ev |= POLLOUT;
  if (events & SLIRP_POLL_PRI) ev |= POLLPRI;
  ps->fds.push_back({fd, ev, 0});
  return (int)ps->fds.size() - 1;
}

static int get_revents(int idx, void *opaque) {
  poll_set *ps = (poll_set *)opaque;
  short r = ps->fds[idx].revents;
  int ev = 0;
  if (r & POLLIN) ev |= SLIRP_POLL_IN;
  if (r & POLLOUT) ev |= SLIRP_POLL_OUT;
  if (r & POLLPRI) ev |= SLIRP_POLL_PRI;
  if (r & POLLERR) ev |= SLIRP_POLL_ERR;
  if (r & POLLHUP) ev |= SLIRP_POLL_HUP;
  return ev;
}

void net_t::poll(int timeout_ms) {
  if (!slirp) return;
  poll_set ps;
  uint32_t timeout = (uint32_t)timeout_ms;
  slirp_pollfds_fill_socket(slirp, &timeout, add_poll, &ps);
  int r = ::poll(ps.fds.data(), ps.fds.size(), std::min<int>((int)timeout, timeout_ms));
  slirp_pollfds_poll(slirp, r < 0, get_revents, &ps);
  int64_t now_ms = host_ns() / 1000000;
  for (size_t i = 0; i < timers.size(); i++) {      /* a callback may re-arm, not free */
    timer_t *t = timers[i];
    if (t->expire_ms >= 0 && t->expire_ms <= now_ms) {
      t->expire_ms = -1;
      t->cb(t->opaque);
    }
  }
}
