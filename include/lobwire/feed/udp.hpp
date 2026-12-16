// UDP transport for the v0.5 replay: a sender that packs a BinaryFILE into
// lobwire datagrams (feed/datagram.hpp), and a recvmmsg receiver. Linux only.
//
// Setup (open, pack) allocates and is not hot path. UdpReceiver::poll and
// UdpSender::send are hot path: no allocation, exceptions or locks, one
// system call each. Definitions are in src/feed/udp.cpp: the system call
// dominates their cost, so inlining buys nothing.

#pragma once

#include <lobwire/feed/datagram.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace lobwire::feed {

// A BinaryFILE cut into datagrams, packed before any timed loop so the sender
// only stamps and sends. seq and t0 are zero until stamp().
class Packed {
 public:
  std::size_t datagrams() const noexcept { return offsets_.empty() ? 0 : offsets_.size() - 1; }
  std::span<std::byte> datagram(std::size_t i) noexcept {
    return std::span<std::byte>(bytes_).subspan(offsets_[i], offsets_[i + 1] - offsets_[i]);
  }
  std::uint64_t messages() const noexcept { return messages_; }

 private:
  friend bool pack_binaryfile(std::span<const std::byte>, std::size_t, std::size_t, Packed&, std::string&);
  std::vector<std::byte> bytes_;
  std::vector<std::size_t> offsets_;  // datagram i is bytes_[offsets_[i], offsets_[i + 1])
  std::uint64_t messages_ = 0;
};

// Packs every message of a BinaryFILE, in order, into datagrams of at most
// max_bytes bytes (header included) and at most max_messages messages, then
// appends one end-of-stream datagram. Messages are copied unchanged with
// their length prefix and are not decoded. Stops at a zero-length message
// (end of session). Returns false with a reason for a truncated file, bytes
// after the end of session, a message that cannot fit in max_bytes, or
// limits outside 1..65535 messages and kHeaderSize + 3..kMaxDatagram bytes.
// Not hot path.
bool pack_binaryfile(std::span<const std::byte> file, std::size_t max_bytes, std::size_t max_messages, Packed& out,
                     std::string& error);

class UdpSender {
 public:
  // Connects a UDP socket to ipv4:port. Returns nullptr with a reason on
  // failure. Not hot path.
  static std::unique_ptr<UdpSender> open(const std::string& ipv4, std::uint16_t port, std::string& error);
  ~UdpSender();
  UdpSender(const UdpSender&) = delete;
  UdpSender& operator=(const UdpSender&) = delete;

  // One send(2). Returns 0, or the errno on failure (for example ENOBUFS or,
  // after an ICMP port unreachable on loopback, ECONNREFUSED). Hot path.
  int send(std::span<const std::byte> datagram) noexcept;

 private:
  explicit UdpSender(int fd) noexcept : fd_(fd) {}
  int fd_;
};

class UdpReceiver {
 public:
  struct Options {
    std::string ipv4 = "127.0.0.1";
    std::uint16_t port = 0;          // 0: the kernel picks; read it back with port()
    std::size_t batch = 64;          // datagrams per recvmmsg call
    std::size_t max_datagram = 2048;  // per-datagram buffer; a larger datagram is reported, not cut silently
    int rcvbuf = 0;                  // SO_RCVBUF request in bytes; 0 keeps the system default
  };

  // Binds a non-blocking UDP socket and preallocates batch buffers. Returns
  // nullptr with a reason on failure. Not hot path.
  static std::unique_ptr<UdpReceiver> open(const Options& o, std::string& error);
  ~UdpReceiver();
  UdpReceiver(const UdpReceiver&) = delete;
  UdpReceiver& operator=(const UdpReceiver&) = delete;

  std::uint16_t port() const noexcept { return port_; }
  int rcvbuf() const noexcept { return rcvbuf_; }  // what the kernel granted

  // One non-blocking recvmmsg(2). Returns the number of datagrams received
  // (0 when none are waiting), or a negative errno. A datagram longer than
  // max_datagram makes poll return -EMSGSIZE instead of handing over a cut
  // copy. Spans from datagram() stay valid until the next poll. Hot path.
  int poll() noexcept;
  std::span<const std::byte> datagram(std::size_t i) const noexcept;

 private:
  struct Impl;
  explicit UdpReceiver(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
  std::uint16_t port_ = 0;
  int rcvbuf_ = 0;
};

}  // namespace lobwire::feed
