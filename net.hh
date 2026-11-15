#ifndef __NET_HH__
#define __NET_HH__
#include <cstdint>
#include <deque>
#include <vector>

/* Host side of the Ethernet: user-mode NAT through libslirp (the same
 * network qemu's "-netdev user" gives: guest 10.0.2.15 by DHCP, gateway
 * 10.0.2.2, DNS 10.0.2.3; outbound TCP/UDP only). No root needed. Frames
 * from the guest go in with send(); frames for the guest wait in rx.
 * Connection state is host state and is not checkpointed. */
class net_t {
public:
  net_t();
  ~net_t();
  bool ok() const { return slirp != nullptr; }
  void send(const uint8_t *frame, uint32_t len);
  /* service sockets and timers; waits up to timeout_ms for host traffic */
  void poll(int timeout_ms);
  std::deque<std::vector<uint8_t>> rx;

  /* for the slirp callbacks */
  struct timer_t { void (*cb)(void *); void *opaque; int64_t expire_ms; };
  std::vector<timer_t *> timers;

private:
  struct Slirp *slirp = nullptr;
};

#endif
