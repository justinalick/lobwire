// Tests for the v0.5 replay transport (include/lobwire/feed/).
//
// - Packing the fixture day into datagrams and parsing them back gives the
//   same messages in the same order, for several size limits.
// - Every malformed datagram is rejected before any message is delivered.
// - Sequence tracking counts gaps and stale datagrams.
// - The fixture day sent over UDP loopback arrives whole, in order, with no
//   gap, and every message decodes.

#include <lobwire/feed/datagram.hpp>
#include <lobwire/feed/udp.hpp>
#include <lobwire/itch/itch.hpp>

#include "support/itch_fixtures.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace lobwire::feed;
namespace fx = lobwire::itch::fixtures;
using Bytes = std::vector<std::byte>;

Bytes fixture_file() { return fx::to_binaryfile(fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch")); }

// Every message of every datagram, in order, as raw bytes; fails the test on
// a parse error.
std::vector<Bytes> unpack(Packed& p, std::vector<Header>* headers = nullptr) {
  std::vector<Bytes> out;
  for (std::size_t i = 0; i < p.datagrams(); ++i) {
    Header h;
    const DatagramError e =
        parse(p.datagram(i), h, [&](std::span<const std::byte> m) { out.emplace_back(m.begin(), m.end()); });
    EXPECT_EQ(e, DatagramError::kOk) << "datagram " << i << ": " << to_string(e);
    if (headers != nullptr) headers->push_back(h);
  }
  return out;
}

TEST(FeedDatagram, PackThenParseGivesTheSameMessages) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  const Bytes file = fx::to_binaryfile(msgs);
  for (auto [max_bytes, max_messages] : {std::pair<std::size_t, std::size_t>{1472, 65535}, {1472, 1}, {100, 3},
                                         {kHeaderSize + 2 + 50, 65535}, {kMaxDatagram, 65535}}) {
    Packed p;
    std::string err;
    ASSERT_TRUE(pack_binaryfile(file, max_bytes, max_messages, p, err)) << err;
    std::vector<Header> hs;
    EXPECT_EQ(unpack(p, &hs), msgs) << max_bytes << "/" << max_messages;
    EXPECT_EQ(p.messages(), msgs.size());
    ASSERT_GE(hs.size(), 2u);
    for (std::size_t i = 0; i + 1 < hs.size(); ++i) {
      EXPECT_EQ(hs[i].flags, 0) << i;
      EXPECT_GE(hs[i].count, 1u) << i;
      EXPECT_LE(hs[i].count, max_messages) << i;
      EXPECT_LE(p.datagram(i).size(), max_bytes) << i;
    }
    EXPECT_EQ(hs.back(), (Header{kFlagEnd, 0, 0, 0}));
    if (max_messages == 1) {
      EXPECT_EQ(p.datagrams(), msgs.size() + 1);
    }
  }
}

TEST(FeedDatagram, FileWithoutEndMarkerStillGetsAnEndDatagram) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  Packed p;
  std::string err;
  ASSERT_TRUE(pack_binaryfile(fx::to_binaryfile(msgs, false), 1472, 65535, p, err)) << err;
  std::vector<Header> hs;
  EXPECT_EQ(unpack(p, &hs), msgs);
  EXPECT_EQ(hs.back().flags, kFlagEnd);

  Packed empty;
  ASSERT_TRUE(pack_binaryfile({}, 1472, 65535, empty, err)) << err;
  ASSERT_EQ(empty.datagrams(), 1u);
  unpack(empty, &hs);
  EXPECT_EQ(hs.back(), (Header{kFlagEnd, 0, 0, 0}));
}

TEST(FeedDatagram, StampSetsSequenceAndIntendedTime) {
  Packed p;
  std::string err;
  ASSERT_TRUE(pack_binaryfile(fixture_file(), 1472, 65535, p, err)) << err;
  stamp(p.datagram(1), 0x0102030405060708ull, 0x1112131415161718ull);
  Header h;
  ASSERT_EQ(parse(p.datagram(1), h, [](std::span<const std::byte>) {}), DatagramError::kOk);
  EXPECT_EQ(h.seq, 0x0102030405060708ull);
  EXPECT_EQ(h.t0, 0x1112131415161718ull);
}

TEST(FeedDatagram, PackRejectsBadInput) {
  const Bytes file = fixture_file();
  Packed p;
  std::string err;
  EXPECT_FALSE(pack_binaryfile(std::span(file).first(file.size() - 5), 1472, 65535, p, err));  // cut message
  EXPECT_FALSE(pack_binaryfile(std::span(file).first(1), 1472, 65535, p, err));                // cut prefix
  Bytes trailing = file;
  trailing.push_back(std::byte{1});
  EXPECT_FALSE(pack_binaryfile(trailing, 1472, 65535, p, err));
  EXPECT_FALSE(pack_binaryfile(file, kHeaderSize + 2 + 10, 65535, p, err));  // messages up to 50 bytes
  EXPECT_FALSE(pack_binaryfile(file, 1472, 0, p, err));
  EXPECT_FALSE(pack_binaryfile(file, 1472, 65536, p, err));
  EXPECT_FALSE(pack_binaryfile(file, kMaxDatagram + 1, 65535, p, err));
}

Bytes datagram(std::uint8_t flags, std::uint16_t count, const std::vector<Bytes>& framed_messages) {
  Bytes d(kHeaderSize);
  write_header(std::span<std::byte, kHeaderSize>(d.data(), kHeaderSize), Header{flags, count, 7, 9});
  for (const Bytes& m : framed_messages) d.insert(d.end(), m.begin(), m.end());
  return d;
}

Bytes framed(std::size_t len, std::size_t actual) {
  Bytes m{static_cast<std::byte>(len >> 8), static_cast<std::byte>(len & 0xff)};
  m.resize(2 + actual, std::byte{'S'});
  return m;
}

TEST(FeedDatagram, ParseRejectsMalformedDatagramsBeforeDeliveringAnything) {
  struct Case {
    const char* name;
    Bytes d;
    DatagramError want;
  };
  std::vector<Case> cases;
  cases.push_back({"good", datagram(0, 2, {framed(12, 12), framed(3, 3)}), DatagramError::kOk});
  cases.push_back({"short", Bytes(kHeaderSize - 1), DatagramError::kShort});
  Bytes bad_magic = datagram(0, 0, {});
  bad_magic[0] = std::byte{'X'};
  cases.push_back({"magic", bad_magic, DatagramError::kBadMagic});
  Bytes bad_version = datagram(0, 0, {});
  bad_version[4] = std::byte{2};
  cases.push_back({"version", bad_version, DatagramError::kBadVersion});
  cases.push_back({"unknown flag", datagram(2, 0, {}), DatagramError::kBadFlags});
  cases.push_back({"end with messages", datagram(kFlagEnd, 1, {framed(3, 3)}), DatagramError::kBadFlags});
  cases.push_back({"end with bytes", datagram(kFlagEnd, 0, {framed(3, 3)}), DatagramError::kBadFlags});
  cases.push_back({"cut prefix", datagram(0, 2, {framed(12, 12), Bytes{std::byte{0}}}), DatagramError::kTruncated});
  cases.push_back({"cut message", datagram(0, 2, {framed(12, 12), framed(12, 11)}), DatagramError::kTruncated});
  cases.push_back({"zero length", datagram(0, 2, {framed(12, 12), framed(0, 0)}), DatagramError::kEmptyMessage});
  cases.push_back({"count high", datagram(0, 3, {framed(12, 12), framed(3, 3)}), DatagramError::kCountMismatch});
  cases.push_back({"count low", datagram(0, 1, {framed(12, 12), framed(3, 3)}), DatagramError::kCountMismatch});
  cases.push_back({"empty, count 0", datagram(0, 0, {}), DatagramError::kOk});

  for (const Case& c : cases) {
    Header h;
    int delivered = 0;
    const DatagramError e = parse(c.d, h, [&](std::span<const std::byte>) { ++delivered; });
    EXPECT_EQ(e, c.want) << c.name << ": " << to_string(e);
    if (c.want != DatagramError::kOk) {
      EXPECT_EQ(delivered, 0) << c.name;
    }
  }
}

TEST(FeedDatagram, ParseRejectsEveryCutOfAGoodDatagram) {
  const Bytes d = datagram(0, 2, {framed(12, 12), framed(3, 3)});
  for (std::size_t n = 0; n < d.size(); ++n) {
    Header h;
    EXPECT_NE(parse(std::span(d).first(n), h, [](std::span<const std::byte>) {}), DatagramError::kOk) << n;
  }
}

TEST(FeedSequence, CountsGapsAndStaleDatagrams) {
  SequenceTracker t;
  using R = SequenceTracker::Result;
  EXPECT_EQ(t.accept(0), R::kInOrder);
  EXPECT_EQ(t.accept(1), R::kInOrder);
  EXPECT_EQ(t.accept(4), R::kGap);  // 2 and 3 lost
  EXPECT_EQ(t.missing(), 2u);
  EXPECT_EQ(t.accept(5), R::kInOrder);
  EXPECT_EQ(t.accept(3), R::kStale);  // late
  EXPECT_EQ(t.accept(5), R::kStale);  // repeated
  EXPECT_EQ(t.stale(), 2u);
  EXPECT_EQ(t.next(), 6u);
}

// The fixture day over 127.0.0.1, one message per datagram so the run has
// over 1,500 datagrams. The receiver busy-polls on this thread while a second
// thread sends. The sender keeps at most 64 datagrams in flight, waiting for
// the receiver's count, so a starved receiver on a loaded CI runner cannot
// overflow even a default socket buffer: loopback drops when the buffer is
// full, and loss is not what this test is about.
TEST(FeedUdp, LoopbackDeliversEveryMessageInOrder) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  Packed p;
  std::string err;
  ASSERT_TRUE(pack_binaryfile(fx::to_binaryfile(msgs), 1472, 1, p, err)) << err;

  UdpReceiver::Options o;
  o.rcvbuf = 1 << 20;
  auto rx = UdpReceiver::open(o, err);
  ASSERT_NE(rx, nullptr) << err;
  ASSERT_NE(rx->port(), 0);
  auto tx = UdpSender::open("127.0.0.1", rx->port(), err);
  ASSERT_NE(tx, nullptr) << err;

  // Datagrams the receiver has taken. Acquire/release is more than this
  // needs (only the count is shared), but costs nothing here.
  std::atomic<std::size_t> received{0};
  std::atomic<bool> stop{false};  // the receiver gave up; the sender must not wait for it
  int send_error = 0;
  std::thread sender([&] {
    for (std::size_t i = 0; i < p.datagrams(); ++i) {
      stamp(p.datagram(i), i, 1000 + i);
      if (const int e = tx->send(p.datagram(i)); e != 0) {
        send_error = e;
        return;
      }
      while (i + 1 >= received.load(std::memory_order_acquire) + 64) {
        if (stop.load(std::memory_order_acquire)) return;
        std::this_thread::yield();
      }
    }
  });

  std::vector<Bytes> got;
  SequenceTracker seq;
  std::uint64_t decoded = 0;
  bool ended = false;
  int poll_error = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!ended && std::chrono::steady_clock::now() < deadline) {
    const int n = rx->poll();
    if (n < 0) {
      poll_error = n;
      break;
    }
    for (int i = 0; i < n; ++i) {
      Header h;
      const DatagramError e = parse(rx->datagram(static_cast<std::size_t>(i)), h, [&](std::span<const std::byte> m) {
        got.emplace_back(m.begin(), m.end());
        if (lobwire::itch::decode(m, [](const auto&) {}) == lobwire::itch::Error::kOk) ++decoded;
      });
      EXPECT_EQ(e, DatagramError::kOk) << to_string(e);
      EXPECT_EQ(seq.accept(h.seq), SequenceTracker::Result::kInOrder) << h.seq;
      EXPECT_EQ(h.t0, 1000 + h.seq);
      ended = (h.flags & kFlagEnd) != 0;
    }
    received.fetch_add(static_cast<std::size_t>(n), std::memory_order_release);
  }
  stop.store(true, std::memory_order_release);
  sender.join();
  EXPECT_EQ(send_error, 0);
  EXPECT_EQ(poll_error, 0);
  EXPECT_TRUE(ended) << "no end-of-stream datagram within 20 s";
  EXPECT_EQ(seq.missing(), 0u);
  EXPECT_EQ(seq.next(), p.datagrams());
  EXPECT_EQ(got, msgs);
  EXPECT_EQ(decoded, msgs.size());
}

TEST(FeedUdp, OversizedDatagramIsReportedNotCut) {
  std::string err;
  UdpReceiver::Options o;
  o.max_datagram = 64;
  auto rx = UdpReceiver::open(o, err);
  ASSERT_NE(rx, nullptr) << err;
  auto tx = UdpSender::open("127.0.0.1", rx->port(), err);
  ASSERT_NE(tx, nullptr) << err;
  const auto wait = [&] {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    int n = 0;
    while (n == 0 && std::chrono::steady_clock::now() < deadline) n = rx->poll();
    return n;
  };
  // A datagram that fills the buffer exactly is delivered whole...
  ASSERT_EQ(tx->send(Bytes(64)), 0);
  ASSERT_EQ(wait(), 1);
  EXPECT_EQ(rx->datagram(0).size(), 64u);
  // ...one byte more is an error, never a cut copy.
  ASSERT_EQ(tx->send(Bytes(65)), 0);
  EXPECT_EQ(wait(), -EMSGSIZE);
}

TEST(FeedUdp, OpenRejectsBadOptions) {
  std::string err;
  UdpReceiver::Options o;
  o.ipv4 = "not an address";
  EXPECT_EQ(UdpReceiver::open(o, err), nullptr);
  o = UdpReceiver::Options{};
  o.batch = 0;
  EXPECT_EQ(UdpReceiver::open(o, err), nullptr);
  EXPECT_EQ(UdpSender::open("300.1.1.1", 9, err), nullptr);
}

}  // namespace
