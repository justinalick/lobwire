// UDP transport and BinaryFILE packing for the v0.5 replay
// (include/lobwire/feed/udp.hpp).

#include <lobwire/feed/udp.hpp>

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lobwire::feed {

const char* to_string(DatagramError e) noexcept {
  switch (e) {
    case DatagramError::kOk:
      return "ok";
    case DatagramError::kShort:
      return "shorter than a header";
    case DatagramError::kBadMagic:
      return "bad magic";
    case DatagramError::kBadVersion:
      return "bad version";
    case DatagramError::kBadFlags:
      return "bad flags";
    case DatagramError::kTruncated:
      return "message runs past the datagram";
    case DatagramError::kEmptyMessage:
      return "zero-length message";
    case DatagramError::kCountMismatch:
      return "message count mismatch";
  }
  return "?";
}

bool pack_binaryfile(std::span<const std::byte> file, std::size_t max_bytes, std::size_t max_messages, Packed& out,
                     std::string& error) {
  if (max_messages < 1 || max_messages > 65535) {
    error = "max_messages must be 1..65535";
    return false;
  }
  if (max_bytes < kHeaderSize + 3 || max_bytes > kMaxDatagram) {
    error = "max_bytes must be kHeaderSize + 3..kMaxDatagram";
    return false;
  }
  out = Packed{};
  out.bytes_.reserve(file.size() + file.size() / 8 + 64);

  std::size_t start = 0;   // current datagram's first byte in out.bytes_
  std::size_t count = 0;   // messages in it
  const auto open_datagram = [&] {
    start = out.bytes_.size();
    out.offsets_.push_back(start);
    out.bytes_.resize(start + kHeaderSize);
    count = 0;
  };
  const auto close_datagram = [&](std::uint8_t flags) {
    write_header(std::span<std::byte, kHeaderSize>(out.bytes_.data() + start, kHeaderSize),
                 Header{flags, static_cast<std::uint16_t>(count), 0, 0});
  };

  open_datagram();
  const std::size_t n = file.size();
  std::size_t pos = 0;
  while (pos < n) {
    if (n - pos < 2) {
      error = "file ends inside a length prefix";
      return false;
    }
    const std::size_t len = (std::size_t{std::to_integer<std::uint8_t>(file[pos])} << 8) |
                            std::to_integer<std::uint8_t>(file[pos + 1]);
    if (len == 0) {
      if (pos + 2 != n) {
        error = "bytes after the end-of-session marker";
        return false;
      }
      break;  // end of session; the end-of-stream datagram below stands for it
    }
    if (n - pos - 2 < len) {
      error = "file ends inside a message";
      return false;
    }
    if (kHeaderSize + 2 + len > max_bytes) {
      error = "a message does not fit in max_bytes";
      return false;
    }
    if (count == max_messages || out.bytes_.size() - start + 2 + len > max_bytes) {
      close_datagram(0);
      open_datagram();
    }
    out.bytes_.insert(out.bytes_.end(), file.begin() + static_cast<std::ptrdiff_t>(pos),
                      file.begin() + static_cast<std::ptrdiff_t>(pos + 2 + len));
    ++count;
    ++out.messages_;
    pos += 2 + len;
  }
  // A file without the marker (BinaryFILE allows it) gets the end datagram too.
  if (count > 0) {
    close_datagram(0);
    open_datagram();
  }
  close_datagram(kFlagEnd);  // the open, empty datagram becomes the end of stream
  out.offsets_.push_back(out.bytes_.size());
  return true;
}

namespace {

bool make_addr(const std::string& ipv4, std::uint16_t port, sockaddr_in& a, std::string& error) {
  std::memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  if (inet_pton(AF_INET, ipv4.c_str(), &a.sin_addr) != 1) {
    error = "not an IPv4 address: " + ipv4;
    return false;
  }
  return true;
}

std::string errno_text(const char* what) { return std::string(what) + ": " + std::strerror(errno); }

}  // namespace

std::unique_ptr<UdpSender> UdpSender::open(const std::string& ipv4, std::uint16_t port, std::string& error) {
  sockaddr_in a{};
  if (!make_addr(ipv4, port, a, error)) return nullptr;
  const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    error = errno_text("socket");
    return nullptr;
  }
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) {
    error = errno_text("connect");
    ::close(fd);
    return nullptr;
  }
  return std::unique_ptr<UdpSender>(new UdpSender(fd));
}

UdpSender::~UdpSender() { ::close(fd_); }

int UdpSender::send(std::span<const std::byte> datagram) noexcept {
  const ssize_t r = ::send(fd_, datagram.data(), datagram.size(), 0);
  if (r < 0) return errno;
  return static_cast<std::size_t>(r) == datagram.size() ? 0 : EMSGSIZE;
}

struct UdpReceiver::Impl {
  int fd = -1;
  std::size_t max_datagram = 0;
  std::vector<std::byte> buffers;
  std::vector<iovec> iovs;
  std::vector<mmsghdr> msgs;
  ~Impl() {
    if (fd >= 0) ::close(fd);
  }
};

UdpReceiver::UdpReceiver(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
UdpReceiver::~UdpReceiver() = default;

std::unique_ptr<UdpReceiver> UdpReceiver::open(const Options& o, std::string& error) {
  if (o.batch == 0 || o.batch > 1024 || o.max_datagram < kHeaderSize || o.max_datagram > kMaxDatagram) {
    error = "batch must be 1..1024 and max_datagram kHeaderSize..kMaxDatagram";
    return nullptr;
  }
  sockaddr_in a{};
  if (!make_addr(o.ipv4, o.port, a, error)) return nullptr;
  auto impl = std::make_unique<Impl>();
  impl->fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (impl->fd < 0) {
    error = errno_text("socket");
    return nullptr;
  }
  if (o.rcvbuf > 0 && ::setsockopt(impl->fd, SOL_SOCKET, SO_RCVBUF, &o.rcvbuf, sizeof o.rcvbuf) != 0) {
    error = errno_text("setsockopt(SO_RCVBUF)");
    return nullptr;
  }
  if (::bind(impl->fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) {
    error = errno_text("bind");
    return nullptr;
  }
  sockaddr_in bound{};
  socklen_t len = sizeof bound;
  if (::getsockname(impl->fd, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
    error = errno_text("getsockname");
    return nullptr;
  }
  int granted = 0;
  socklen_t glen = sizeof granted;
  if (::getsockopt(impl->fd, SOL_SOCKET, SO_RCVBUF, &granted, &glen) != 0) granted = -1;

  // One byte more than max_datagram per slot: a datagram that fills the slot
  // exactly is fine; one that needs the extra byte is too long (MSG_TRUNC
  // also says so, and both are checked).
  impl->max_datagram = o.max_datagram;
  const std::size_t slot = o.max_datagram + 1;
  impl->buffers.assign(o.batch * slot, std::byte{0});
  impl->iovs.resize(o.batch);
  impl->msgs.resize(o.batch);
  for (std::size_t i = 0; i < o.batch; ++i) {
    impl->iovs[i] = iovec{impl->buffers.data() + i * slot, slot};
    std::memset(&impl->msgs[i], 0, sizeof(mmsghdr));
    impl->msgs[i].msg_hdr.msg_iov = &impl->iovs[i];
    impl->msgs[i].msg_hdr.msg_iovlen = 1;
  }
  auto r = std::unique_ptr<UdpReceiver>(new UdpReceiver(std::move(impl)));
  r->port_ = ntohs(bound.sin_port);
  r->rcvbuf_ = granted;
  return r;
}

int UdpReceiver::poll() noexcept {
  Impl& m = *impl_;
  const int n = ::recvmmsg(m.fd, m.msgs.data(), static_cast<unsigned>(m.msgs.size()), MSG_DONTWAIT, nullptr);
  if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -errno;
  for (int i = 0; i < n; ++i) {
    const mmsghdr& h = m.msgs[static_cast<std::size_t>(i)];
    if ((h.msg_hdr.msg_flags & MSG_TRUNC) != 0 || h.msg_len > m.max_datagram) return -EMSGSIZE;
  }
  return n;
}

std::span<const std::byte> UdpReceiver::datagram(std::size_t i) const noexcept {
  return std::span<const std::byte>(impl_->buffers.data() + i * (impl_->max_datagram + 1), impl_->msgs[i].msg_len);
}

}  // namespace lobwire::feed
