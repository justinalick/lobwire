#include "itch_book_itchcpp.hpp"

#include <itch/book/book_manager.hpp>
#include <itch/parser.hpp>

namespace lobwire::itch::reference {

struct ItchcppBooks::Impl {
  ::itch::Parser parser;
  ::itch::book::BookManager books;
};

ItchcppBooks::ItchcppBooks() : impl_(std::make_unique<Impl>()) {}
ItchcppBooks::~ItchcppBooks() = default;

std::uint64_t ItchcppBooks::replay(std::span<const std::byte> file) {
  std::uint64_t n = 0;
  impl_->parser.parse(file, [&](const ::itch::Message& m) {
    impl_->books.process(m);
    ++n;
  });
  return n;
}

std::vector<LevelView> ItchcppBooks::depth(std::uint16_t locate, Side side) const {
  std::vector<LevelView> out;
  const ::itch::book::L3Book* b = impl_->books.book(locate);
  if (b == nullptr) return out;
  const auto s = side == Side::kBid ? ::itch::book::Side::buy : ::itch::book::Side::sell;
  for (const ::itch::book::DepthLevel& l : b->depth(s)) {
    out.push_back(LevelView{static_cast<Price4>(l.price.raw()), l.shares, l.order_count});
  }
  return out;
}

}  // namespace lobwire::itch::reference
