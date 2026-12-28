#pragma once

#include <cstdint>

namespace hazar::unicode {

bool is_xid_start(char32_t codepoint);
bool is_xid_continue(char32_t codepoint);
bool is_white_space(char32_t codepoint);
bool is_upper(char32_t codepoint);
bool is_lower(char32_t codepoint);
bool is_alpha(char32_t codepoint);
bool is_alnum(char32_t codepoint);
bool is_decimal(char32_t codepoint);
bool is_digit(char32_t codepoint);
bool is_numeric(char32_t codepoint);
char32_t to_upper(char32_t codepoint);
char32_t to_lower(char32_t codepoint);

}
