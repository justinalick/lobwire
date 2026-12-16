// bbalouki/itchcpp v1.6.4's full-market book (itch::book::BookManager) behind
// a small interface in lobwire's types, so tests and tools can compare final
// books without including itchcpp headers. Reference code, not hot path.
//
// itchcpp ignores invalid operations (duplicate add, unknown reference)
// instead of reporting them, so a comparison is meaningful only on streams
// that lobwire's Book accepts without error.

#pragma once

#include <lobwire/itch/book.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace lobwire::itch::reference {

class ItchcppBooks {
 public:
  ItchcppBooks();
  ~ItchcppBooks();
  ItchcppBooks(const ItchcppBooks&) = delete;
  ItchcppBooks& operator=(const ItchcppBooks&) = delete;

  // Parses BinaryFILE bytes with itchcpp's parser and feeds every message to
  // its BookManager. Returns the number of messages parsed.
  std::uint64_t replay(std::span<const std::byte> file);

  // All levels of one side, best first. Empty if the locate has no book.
  std::vector<LevelView> depth(std::uint16_t locate, Side side) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace lobwire::itch::reference
