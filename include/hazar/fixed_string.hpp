#pragma once

#include <array>
#include <cstddef>
#include <string_view>

namespace hazar {

template <std::size_t Size> struct FixedString {
  std::array<char, Size> value{};

  constexpr FixedString(const char (&text)[Size]) {
    for (std::size_t i = 0; i < Size; ++i) {
      value[i] = text[i];
    }
  }

  constexpr std::size_t size() const { return Size == 0 ? 0 : Size - 1; }

  constexpr const char* data() const { return value.data(); }

  constexpr std::string_view view() const { return std::string_view(data(), size()); }

  friend constexpr bool operator==(const FixedString&, const FixedString&) = default;
};

template <std::size_t Size> consteval FixedString<Size> fixed_string(const char (&text)[Size]) {
  return FixedString<Size>(text);
}

}
