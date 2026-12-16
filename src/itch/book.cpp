// Out-of-line, non-hot-path pieces of the ITCH book
// (include/lobwire/itch/book.hpp).

#include <lobwire/itch/book.hpp>

namespace lobwire::itch {

const char* to_string(BookError e) noexcept {
  switch (e) {
    case BookError::kOk:
      return "ok";
    case BookError::kDuplicateOrder:
      return "duplicate order";
    case BookError::kUnknownOrder:
      return "unknown order";
    case BookError::kLocateMismatch:
      return "locate mismatch";
    case BookError::kOverfill:
      return "overfill";
    case BookError::kBadSide:
      return "bad side";
    case BookError::kOrderPoolFull:
      return "order pool full";
    case BookError::kLevelPoolFull:
      return "level pool full";
    case BookError::kLevelSlotsFull:
      return "level slots full";
  }
  return "?";
}

}  // namespace lobwire::itch
