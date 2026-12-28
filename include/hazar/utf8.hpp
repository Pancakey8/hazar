#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hazar::utf8 {

inline constexpr char32_t INVALID_CODEPOINT = 0xFFFFFFFFu;

struct Decoded {
  char32_t codepoint = INVALID_CODEPOINT;
  std::size_t length = 0;
  bool valid = false;
};

Decoded decode(std::string_view text, std::size_t offset);
bool is_scalar(char32_t codepoint);
bool encode(char32_t codepoint, std::string& out);
std::string encode(char32_t codepoint);
std::size_t codepoint_count(std::string_view text);
std::size_t next_offset(std::string_view text, std::size_t offset);
std::vector<char32_t> to_codepoints(std::string_view text);
std::string from_codepoints(std::span<const char32_t> codepoints);
bool is_name_start_at(std::string_view text, std::size_t offset);
bool is_name_continue_at(std::string_view text, std::size_t offset);
std::size_t byte_offset(std::string_view text, std::size_t codepoint_index);
std::string_view slice(std::string_view text, std::size_t start_codepoint,
                       std::size_t count_codepoints);

}
