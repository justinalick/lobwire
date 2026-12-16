// lobwire replay datagrams: how the v0.5 replay sender carries ITCH messages
// over UDP to the pipeline receiver.
//
// This is lobwire's own framing for one box, not an exchange protocol. Nasdaq
// delivers TotalView-ITCH over MoldUDP64; v0.5 leaves MoldUDP64 out of scope
// (docs/FEED.md). The payload uses the same u16 big-endian length prefix as
// BinaryFILE and MoldUDP64 message blocks, so ITCH messages are copied from a
// file unchanged.
//
// Layout (header little-endian: sender and receiver are the same box, and the
// project builds only for little-endian x86-64 and AArch64):
//
//   offset size field
//        0    4 magic    "LWIT"
//        4    1 version  1
//        5    1 flags    bit 0: end of stream (no messages follow, ever)
//        6    2 count    messages in this datagram
//        8    8 seq      datagram sequence number, from 0, +1 per datagram
//       16    8 t0       intended send time, in the sender's counter ticks
//       24    .. count x (u16 big-endian length, then that many bytes)
//
// t0 is when the timetable said the datagram should leave, not when it did.
// End-to-end latency measured from t0 includes any time the sender or the
// receiver fell behind, so a stall cannot hide its own backlog (coordinated
// omission). The sender and receiver share one counter only on one box.
//
// Everything here is hot path except the sender-side packing: no allocation,
// exceptions or locks.

#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace lobwire::feed {

static_assert(std::endian::native == std::endian::little, "lobwire datagram headers are little-endian");

inline constexpr std::array<std::byte, 4> kMagic{std::byte{'L'}, std::byte{'W'}, std::byte{'I'}, std::byte{'T'}};
inline constexpr std::uint8_t kVersion = 1;
inline constexpr std::uint8_t kFlagEnd = 1;
inline constexpr std::size_t kHeaderSize = 24;
// Largest UDP payload of one IPv4 datagram (65,535 - 20 IP - 8 UDP).
inline constexpr std::size_t kMaxDatagram = 65507;

struct Header {
  std::uint8_t flags = 0;
  std::uint16_t count = 0;
  std::uint64_t seq = 0;
  std::uint64_t t0 = 0;
  friend constexpr bool operator==(const Header&, const Header&) noexcept = default;
};

enum class DatagramError : std::uint8_t {
  kOk = 0,
  kShort,          // fewer than kHeaderSize bytes
  kBadMagic,       // first four bytes are not "LWIT"
  kBadVersion,     // version is not kVersion
  kBadFlags,       // unknown flag bit set, or end of stream with messages
  kTruncated,      // a length prefix or a message runs past the datagram
  kEmptyMessage,   // zero-length message (ITCH's end-of-session marker travels as the end flag)
  kCountMismatch,  // payload holds a different number of messages than count says
};

// Not hot path; defined in src/feed/udp.cpp.
const char* to_string(DatagramError e) noexcept;

namespace detail {

template <class T>
inline T load_le(const std::byte* p) noexcept {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

template <class T>
inline void store_le(std::byte* p, T v) noexcept {
  std::memcpy(p, &v, sizeof v);
}

}  // namespace detail

// Writes a header into the first kHeaderSize bytes of out.
inline void write_header(std::span<std::byte, kHeaderSize> out, const Header& h) noexcept {
  std::memcpy(out.data(), kMagic.data(), kMagic.size());
  out[4] = std::byte{kVersion};
  out[5] = std::byte{h.flags};
  detail::store_le<std::uint16_t>(out.data() + 6, h.count);
  detail::store_le<std::uint64_t>(out.data() + 8, h.seq);
  detail::store_le<std::uint64_t>(out.data() + 16, h.t0);
}

// Rewrites only seq and t0, for a datagram packed ahead of the timed loop.
inline void stamp(std::span<std::byte> datagram, std::uint64_t seq, std::uint64_t t0) noexcept {
  detail::store_le<std::uint64_t>(datagram.data() + 8, seq);
  detail::store_le<std::uint64_t>(datagram.data() + 16, t0);
}

// Validates a whole datagram and calls on_message(std::span<const std::byte>)
// for each message in order, without the length prefix. The framing is
// checked in full before the first call, so a malformed datagram delivers no
// message at all. Messages are not decoded here: pass each to
// lobwire::itch::decode.
//
// Hot path.
template <class OnMessage>
inline DatagramError parse(std::span<const std::byte> d, Header& h, OnMessage&& on_message) noexcept {
  if (d.size() < kHeaderSize) return DatagramError::kShort;
  if (std::memcmp(d.data(), kMagic.data(), kMagic.size()) != 0) return DatagramError::kBadMagic;
  if (std::to_integer<std::uint8_t>(d[4]) != kVersion) return DatagramError::kBadVersion;
  h.flags = std::to_integer<std::uint8_t>(d[5]);
  h.count = detail::load_le<std::uint16_t>(d.data() + 6);
  h.seq = detail::load_le<std::uint64_t>(d.data() + 8);
  h.t0 = detail::load_le<std::uint64_t>(d.data() + 16);
  if ((h.flags & ~kFlagEnd) != 0) return DatagramError::kBadFlags;
  if ((h.flags & kFlagEnd) != 0 && (h.count != 0 || d.size() != kHeaderSize)) return DatagramError::kBadFlags;

  // Pass 1: framing only.
  const std::size_t n = d.size();
  std::size_t pos = kHeaderSize;
  std::uint32_t seen = 0;
  while (pos < n) {
    if (n - pos < 2) return DatagramError::kTruncated;
    const std::size_t len = (std::size_t{std::to_integer<std::uint8_t>(d[pos])} << 8) |
                            std::to_integer<std::uint8_t>(d[pos + 1]);
    if (len == 0) return DatagramError::kEmptyMessage;
    if (n - pos - 2 < len) return DatagramError::kTruncated;
    pos += 2 + len;
    ++seen;
  }
  if (seen != h.count) return DatagramError::kCountMismatch;

  // Pass 2: deliver. The framing is known good.
  for (pos = kHeaderSize; pos < n;) {
    const std::size_t len = (std::size_t{std::to_integer<std::uint8_t>(d[pos])} << 8) |
                            std::to_integer<std::uint8_t>(d[pos + 1]);
    on_message(d.subspan(pos + 2, len));
    pos += 2 + len;
  }
  return DatagramError::kOk;
}

// Tracks datagram sequence numbers. v0.5 has no recovery: any datagram that
// is not exactly the next one (lost, repeated or reordered) ends the run, and
// the counts say what happened. Hot path.
class SequenceTracker {
 public:
  enum class Result : std::uint8_t { kInOrder, kGap, kStale };

  Result accept(std::uint64_t seq) noexcept {
    if (seq == next_) {
      ++next_;
      return Result::kInOrder;
    }
    if (seq > next_) {
      missing_ += seq - next_;
      next_ = seq + 1;
      return Result::kGap;
    }
    ++stale_;
    return Result::kStale;
  }

  std::uint64_t next() const noexcept { return next_; }
  std::uint64_t missing() const noexcept { return missing_; }  // datagrams skipped over by gaps
  std::uint64_t stale() const noexcept { return stale_; }      // repeated or late datagrams

 private:
  std::uint64_t next_ = 0;
  std::uint64_t missing_ = 0;
  std::uint64_t stale_ = 0;
};

}  // namespace lobwire::feed
