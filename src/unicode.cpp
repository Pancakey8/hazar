#include <hazar/unicode.hpp>

#include <hazar/utf8.hpp>

#ifdef HAZAR_USE_ICU
#include <unicode/uchar.h>
#else
#include <algorithm>
#include <iterator>

#include "unicode_tables.inc"
#endif

namespace hazar::unicode {
namespace {

#ifndef HAZAR_USE_ICU
template <std::size_t Size>
bool in_ranges(const tables::Range (&ranges)[Size], char32_t codepoint) {
  std::size_t low = 0;
  std::size_t high = Size;
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2;
    const tables::Range& range = ranges[middle];
    if (codepoint < range.start) {
      high = middle;
    } else if (codepoint > range.end) {
      low = middle + 1;
    } else {
      return true;
    }
  }
  return false;
}

template <std::size_t Size>
char32_t map_case(const tables::CaseEntry (&entries)[Size], char32_t codepoint) {
  std::size_t low = 0;
  std::size_t high = Size;
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2;
    const tables::CaseEntry& entry = entries[middle];
    if (codepoint < entry.from) {
      high = middle;
    } else if (codepoint > entry.from) {
      low = middle + 1;
    } else {
      return entry.to;
    }
  }
  return codepoint;
}
#endif

}

bool is_xid_start(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_hasBinaryProperty(static_cast<UChar32>(codepoint), UCHAR_XID_START) != 0;
#else
  return in_ranges(tables::xid_start, codepoint);
#endif
}

bool is_xid_continue(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_hasBinaryProperty(static_cast<UChar32>(codepoint), UCHAR_XID_CONTINUE) != 0;
#else
  return in_ranges(tables::xid_continue, codepoint);
#endif
}

bool is_white_space(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_isUWhiteSpace(static_cast<UChar32>(codepoint)) != 0;
#else
  return in_ranges(tables::white_space, codepoint);
#endif
}

bool is_upper(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_isupper(static_cast<UChar32>(codepoint)) != 0;
#else
  return in_ranges(tables::upper, codepoint);
#endif
}

bool is_lower(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_islower(static_cast<UChar32>(codepoint)) != 0;
#else
  return in_ranges(tables::lower, codepoint);
#endif
}

bool is_alpha(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_isalpha(static_cast<UChar32>(codepoint)) != 0;
#else
  return in_ranges(tables::alpha, codepoint);
#endif
}

bool is_alnum(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_isalnum(static_cast<UChar32>(codepoint)) != 0;
#else
  return in_ranges(tables::alnum, codepoint);
#endif
}

bool is_decimal(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  return u_getIntPropertyValue(static_cast<UChar32>(codepoint), UCHAR_NUMERIC_TYPE) == U_NT_DECIMAL;
#else
  return in_ranges(tables::decimal, codepoint);
#endif
}

bool is_digit(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  const int32_t type = u_getIntPropertyValue(static_cast<UChar32>(codepoint), UCHAR_NUMERIC_TYPE);
  return type == U_NT_DECIMAL || type == U_NT_DIGIT;
#else
  return in_ranges(tables::decimal, codepoint) || in_ranges(tables::digit, codepoint);
#endif
}

bool is_numeric(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return false;
  }
#ifdef HAZAR_USE_ICU
  const int32_t type = u_getIntPropertyValue(static_cast<UChar32>(codepoint), UCHAR_NUMERIC_TYPE);
  return type == U_NT_DECIMAL || type == U_NT_DIGIT || type == U_NT_NUMERIC;
#else
  return in_ranges(tables::decimal, codepoint) || in_ranges(tables::digit, codepoint) ||
         in_ranges(tables::numeric, codepoint);
#endif
}

char32_t to_upper(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return codepoint;
  }
#ifdef HAZAR_USE_ICU
  return static_cast<char32_t>(u_toupper(static_cast<UChar32>(codepoint)));
#else
  return map_case(tables::upper_map, codepoint);
#endif
}

char32_t to_lower(char32_t codepoint) {
  if (!utf8::is_scalar(codepoint)) {
    return codepoint;
  }
#ifdef HAZAR_USE_ICU
  return static_cast<char32_t>(u_tolower(static_cast<UChar32>(codepoint)));
#else
  return map_case(tables::lower_map, codepoint);
#endif
}

}
