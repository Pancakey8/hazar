#include <unicode/uchar.h>

#include <cstdint>
#include <functional>
#include <iostream>
#include <utility>
#include <vector>

namespace {

using Predicate = std::function<bool(char32_t)>;

bool is_scalar(char32_t codepoint) {
  return codepoint <= 0x10FFFFu && !(codepoint >= 0xD800u && codepoint <= 0xDFFFu);
}

std::vector<std::pair<char32_t, char32_t>> collect_ranges(const Predicate& predicate) {
  std::vector<std::pair<char32_t, char32_t>> ranges;
  bool active = false;
  char32_t start = 0;
  for (char32_t codepoint = 0; codepoint <= 0x10FFFFu; ++codepoint) {
    const bool matches = is_scalar(codepoint) && predicate(codepoint);
    if (matches && !active) {
      active = true;
      start = codepoint;
    } else if (!matches && active) {
      ranges.emplace_back(start, codepoint - 1);
      active = false;
    }
  }
  if (active) {
    ranges.emplace_back(start, 0x10FFFFu);
  }
  return ranges;
}

void write_ranges(const char* name, const std::vector<std::pair<char32_t, char32_t>>& ranges) {
  std::cout << "inline constexpr Range " << name << "[] = {\n";
  for (const auto& [start, end] : ranges) {
    std::cout << "  {0x" << std::hex << static_cast<std::uint32_t>(start) << "u, 0x"
              << static_cast<std::uint32_t>(end) << "u},\n";
  }
  std::cout << std::dec << "};\n";
}

void write_cases(const char* name, const std::vector<std::pair<char32_t, char32_t>>& cases) {
  std::cout << "inline constexpr CaseEntry " << name << "[] = {\n";
  for (const auto& [from, to] : cases) {
    std::cout << "  {0x" << std::hex << static_cast<std::uint32_t>(from) << "u, 0x"
              << static_cast<std::uint32_t>(to) << "u},\n";
  }
  std::cout << std::dec << "};\n";
}

std::vector<std::pair<char32_t, char32_t>> collect_case(UChar32 (*mapping)(UChar32)) {
  std::vector<std::pair<char32_t, char32_t>> cases;
  for (char32_t codepoint = 0; codepoint <= 0x10FFFFu; ++codepoint) {
    if (!is_scalar(codepoint)) {
      continue;
    }
    const char32_t mapped = static_cast<char32_t>(mapping(static_cast<UChar32>(codepoint)));
    if (mapped != codepoint) {
      cases.emplace_back(codepoint, mapped);
    }
  }
  return cases;
}

bool has_property(char32_t codepoint, UProperty property) {
  return u_hasBinaryProperty(static_cast<UChar32>(codepoint), property) != 0;
}

bool numeric_type_is(char32_t codepoint, int32_t type) {
  return u_getIntPropertyValue(static_cast<UChar32>(codepoint), UCHAR_NUMERIC_TYPE) == type;
}

}

int main() {
  std::cout << "namespace hazar::unicode::tables {\n";
  std::cout << "struct Range {\n  char32_t start;\n  char32_t end;\n};\n";
  std::cout << "struct CaseEntry {\n  char32_t from;\n  char32_t to;\n};\n";
  write_ranges("xid_start",
               collect_ranges([](char32_t cp) { return has_property(cp, UCHAR_XID_START); }));
  write_ranges("xid_continue",
               collect_ranges([](char32_t cp) { return has_property(cp, UCHAR_XID_CONTINUE); }));
  write_ranges("white_space", collect_ranges([](char32_t cp) {
                 return u_isUWhiteSpace(static_cast<UChar32>(cp)) != 0;
               }));
  write_ranges("upper", collect_ranges(
                            [](char32_t cp) { return u_isupper(static_cast<UChar32>(cp)) != 0; }));
  write_ranges("lower", collect_ranges(
                            [](char32_t cp) { return u_islower(static_cast<UChar32>(cp)) != 0; }));
  write_ranges("alpha", collect_ranges(
                            [](char32_t cp) { return u_isalpha(static_cast<UChar32>(cp)) != 0; }));
  write_ranges("alnum", collect_ranges(
                            [](char32_t cp) { return u_isalnum(static_cast<UChar32>(cp)) != 0; }));
  write_ranges("decimal",
               collect_ranges([](char32_t cp) { return numeric_type_is(cp, U_NT_DECIMAL); }));
  write_ranges("digit",
               collect_ranges([](char32_t cp) { return numeric_type_is(cp, U_NT_DIGIT); }));
  write_ranges("numeric",
               collect_ranges([](char32_t cp) { return numeric_type_is(cp, U_NT_NUMERIC); }));
  write_cases("upper_map", collect_case(u_toupper));
  write_cases("lower_map", collect_case(u_tolower));
  std::cout << "}\n";
  return 0;
}
