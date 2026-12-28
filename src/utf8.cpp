#include <hazar/utf8.hpp>

#include <hazar/unicode.hpp>

#include <algorithm>
#include <limits>

namespace hazar::utf8 {
namespace {

bool is_continuation(unsigned char byte) { return (byte & 0xC0u) == 0x80u; }

Decoded invalid_byte() { return Decoded{INVALID_CODEPOINT, 1, false}; }

}

Decoded decode(std::string_view text, std::size_t offset) {
  if (offset >= text.size()) {
    return Decoded{};
  }
  const auto first = static_cast<unsigned char>(text[offset]);
  if (first < 0x80u) {
    return Decoded{static_cast<char32_t>(first), 1, true};
  }
  const std::size_t available = text.size() - offset;
  auto byte_at = [&](std::size_t index) {
    return static_cast<unsigned char>(text[offset + index]);
  };
  if (first >= 0xC2u && first <= 0xDFu) {
    if (available < 2 || !is_continuation(byte_at(1))) {
      return invalid_byte();
    }
    const char32_t codepoint =
        (static_cast<char32_t>(first & 0x1Fu) << 6u) | static_cast<char32_t>(byte_at(1) & 0x3Fu);
    return Decoded{codepoint, 2, true};
  }
  if (first >= 0xE0u && first <= 0xEFu) {
    if (available < 3 || !is_continuation(byte_at(1)) || !is_continuation(byte_at(2))) {
      return invalid_byte();
    }
    const unsigned char second = byte_at(1);
    if (first == 0xE0u && second < 0xA0u) {
      return invalid_byte();
    }
    if (first == 0xEDu && second > 0x9Fu) {
      return invalid_byte();
    }
    const char32_t codepoint = (static_cast<char32_t>(first & 0x0Fu) << 12u) |
                               (static_cast<char32_t>(second & 0x3Fu) << 6u) |
                               static_cast<char32_t>(byte_at(2) & 0x3Fu);
    return Decoded{codepoint, 3, true};
  }
  if (first >= 0xF0u && first <= 0xF4u) {
    if (available < 4 || !is_continuation(byte_at(1)) || !is_continuation(byte_at(2)) ||
        !is_continuation(byte_at(3))) {
      return invalid_byte();
    }
    const unsigned char second = byte_at(1);
    if (first == 0xF0u && second < 0x90u) {
      return invalid_byte();
    }
    if (first == 0xF4u && second > 0x8Fu) {
      return invalid_byte();
    }
    const char32_t codepoint = (static_cast<char32_t>(first & 0x07u) << 18u) |
                               (static_cast<char32_t>(second & 0x3Fu) << 12u) |
                               (static_cast<char32_t>(byte_at(2) & 0x3Fu) << 6u) |
                               static_cast<char32_t>(byte_at(3) & 0x3Fu);
    return Decoded{codepoint, 4, true};
  }
  return invalid_byte();
}

bool is_scalar(char32_t codepoint) {
  return codepoint <= 0x10FFFFu && !(codepoint >= 0xD800u && codepoint <= 0xDFFFu);
}

bool encode(char32_t codepoint, std::string& out) {
  if (!is_scalar(codepoint)) {
    return false;
  }
  if (codepoint <= 0x7Fu) {
    out.push_back(static_cast<char>(codepoint));
  } else if (codepoint <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (codepoint >> 6u)));
    out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
  } else if (codepoint <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (codepoint >> 12u)));
    out.push_back(static_cast<char>(0x80u | ((codepoint >> 6u) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (codepoint >> 18u)));
    out.push_back(static_cast<char>(0x80u | ((codepoint >> 12u) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((codepoint >> 6u) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
  }
  return true;
}

std::string encode(char32_t codepoint) {
  std::string out;
  (void)encode(codepoint, out);
  return out;
}

std::size_t codepoint_count(std::string_view text) {
  std::size_t count = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const Decoded decoded = decode(text, offset);
    offset += decoded.length;
    ++count;
  }
  return count;
}

std::size_t next_offset(std::string_view text, std::size_t offset) {
  if (offset >= text.size()) {
    return text.size();
  }
  const Decoded decoded = decode(text, offset);
  return offset + decoded.length;
}

std::vector<char32_t> to_codepoints(std::string_view text) {
  std::vector<char32_t> result;
  result.reserve(text.size());
  std::size_t offset = 0;
  while (offset < text.size()) {
    const Decoded decoded = decode(text, offset);
    result.push_back(decoded.valid ? decoded.codepoint : INVALID_CODEPOINT);
    offset += decoded.length;
  }
  return result;
}

std::string from_codepoints(std::span<const char32_t> codepoints) {
  std::string result;
  for (const char32_t codepoint : codepoints) {
    (void)encode(codepoint, result);
  }
  return result;
}

bool is_name_start_at(std::string_view text, std::size_t offset) {
  const Decoded decoded = decode(text, offset);
  return decoded.valid && (decoded.codepoint == U'_' || unicode::is_xid_start(decoded.codepoint));
}

bool is_name_continue_at(std::string_view text, std::size_t offset) {
  const Decoded decoded = decode(text, offset);
  return decoded.valid && unicode::is_xid_continue(decoded.codepoint);
}

std::size_t byte_offset(std::string_view text, std::size_t codepoint_index) {
  std::size_t offset = 0;
  std::size_t index = 0;
  while (offset < text.size() && index < codepoint_index) {
    offset += decode(text, offset).length;
    ++index;
  }
  if (index < codepoint_index) {
    return text.size();
  }
  return offset;
}

std::string_view slice(std::string_view text, std::size_t start_codepoint,
                       std::size_t count_codepoints) {
  const std::size_t start = byte_offset(text, start_codepoint);
  if (count_codepoints == 0 || start >= text.size()) {
    return {};
  }
  const std::size_t remaining = std::numeric_limits<std::size_t>::max() - start_codepoint;
  const std::size_t bounded_count = std::min(count_codepoints, remaining);
  const std::size_t end =
      bounded_count == remaining ? text.size() : byte_offset(text, start_codepoint + bounded_count);
  return text.substr(start, end - start);
}

}
