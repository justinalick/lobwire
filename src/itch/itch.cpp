// Out-of-line, non-hot-path pieces of the ITCH 5.0 parser. The decoder and
// replay loop are header-only (include/lobwire/itch/itch.hpp) so the
// handler call can inline.

#include <lobwire/itch/itch.hpp>

namespace lobwire::itch {

const char* to_string(Error e) noexcept {
  switch (e) {
    case Error::kOk:
      return "ok";
    case Error::kEmpty:
      return "empty";
    case Error::kUnknownType:
      return "unknown type";
    case Error::kLengthMismatch:
      return "length mismatch";
    case Error::kBadSide:
      return "bad side";
    case Error::kTruncated:
      return "truncated";
    case Error::kTrailingBytes:
      return "trailing bytes";
  }
  return "?";
}

}  // namespace lobwire::itch
