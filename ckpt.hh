#ifndef __CKPT_HH__
#define __CKPT_HH__
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <type_traits>
#include <vector>

/* Checkpoint streams. Each piece of machine state has a
 *   template <class A> void ckpt(A &a)
 * that names its fields with a.io(x); the same function writes (ckpt_out)
 * and reads (ckpt_in). Pointers, callbacks and file descriptors are not
 * state and are never saved. */
class ckpt_out {
public:
  explicit ckpt_out(FILE *f) : f(f) {}
  void bytes(const void *p, size_t n) { if (fwrite(p, 1, n, f) != n) throw std::runtime_error("checkpoint write"); }
  template <class T, typename std::enable_if<std::is_trivially_copyable<T>::value, int>::type = 0>
  void io(T &v) { bytes(&v, sizeof v); }
  template <class T> void io(std::vector<T> &v) {
    uint64_t n = v.size();
    io(n);
    for (auto &x : v) io(x);
  }
  template <class T> void io(std::deque<T> &v) {
    uint64_t n = v.size();
    io(n);
    for (auto &x : v) io(x);
  }
  void raw(void *p, size_t n) { bytes(p, n); }
private:
  FILE *f;
};

class ckpt_in {
public:
  explicit ckpt_in(FILE *f) : f(f) {}
  void bytes(void *p, size_t n) { if (fread(p, 1, n, f) != n) throw std::runtime_error("checkpoint read"); }
  template <class T, typename std::enable_if<std::is_trivially_copyable<T>::value, int>::type = 0>
  void io(T &v) { bytes(&v, sizeof v); }
  template <class T> void io(std::vector<T> &v) {
    uint64_t n;
    io(n);
    v.resize(n);
    for (auto &x : v) io(x);
  }
  template <class T> void io(std::deque<T> &v) {
    uint64_t n;
    io(n);
    v.resize(n);
    for (auto &x : v) io(x);
  }
  void raw(void *p, size_t n) { bytes(p, n); }
private:
  FILE *f;
};

#endif
