#include <hazar/unicode.hpp>
#include <hazar/utf8.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string_view name) {
  if (!condition) {
    std::cerr << name << ": failed\n";
    ++failures;
  }
}

void test_encode_decode() {
  struct Sample {
    char32_t codepoint;
    std::string_view bytes;
  };
  const std::vector<Sample> samples = {
      {'A', "A"},
      {0x00E9u, "\xC3\xA9"},
      {0x20ACu, "\xE2\x82\xAC"},
      {0x1F600u, "\xF0\x9F\x98\x80"},
  };
  for (const Sample& sample : samples) {
    check(hazar::utf8::is_scalar(sample.codepoint), "sample is scalar");
    check(hazar::utf8::encode(sample.codepoint) == sample.bytes, "encode bytes");
    std::string appended = "x";
    check(hazar::utf8::encode(sample.codepoint, appended), "encode append succeeds");
    check(appended == "x" + std::string(sample.bytes), "encode append bytes");
    const hazar::utf8::Decoded decoded = hazar::utf8::decode(sample.bytes, 0);
    check(decoded.valid, "decode valid");
    check(decoded.codepoint == sample.codepoint, "decode codepoint");
    check(decoded.length == sample.bytes.size(), "decode length");
  }

  std::string unchanged = "keep";
  check(!hazar::utf8::encode(0xD800u, unchanged), "reject surrogate encode");
  check(!hazar::utf8::encode(0x110000u, unchanged), "reject high encode");
  check(!hazar::utf8::encode(hazar::utf8::INVALID_CODEPOINT, unchanged),
        "reject invalid marker encode");
  check(unchanged == "keep", "reject encode does not append");
  check(!hazar::utf8::is_scalar(0xD800u), "surrogate not scalar");
  check(!hazar::utf8::is_scalar(0x110000u), "high codepoint not scalar");
  check(hazar::utf8::is_scalar(0u), "zero is scalar");
  check(hazar::utf8::is_scalar(0x10FFFFu), "max is scalar");
}

void test_malformed() {
  const std::vector<std::string> malformed = {
      "\x80", "\xC0\xAF", "\xE0\x80\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xE2\x82", "\xFF",
  };
  for (const std::string& bytes : malformed) {
    const hazar::utf8::Decoded decoded = hazar::utf8::decode(bytes, 0);
    check(!decoded.valid, "malformed rejected");
    check(decoded.length == 1, "malformed consumes one byte");
  }
  check(!hazar::utf8::decode("", 0).valid, "empty decode invalid");
  check(hazar::utf8::decode("abc", 3).length == 0, "end decode length zero");

  check(hazar::utf8::codepoint_count("abc") == 3, "ascii count");
  check(hazar::utf8::codepoint_count("hé😀") == 3, "multibyte count");
  check(hazar::utf8::codepoint_count("a\x80\xFFz") == 4, "invalid byte units count");
}

void test_iteration_and_slicing() {
  const std::string text = "a\xC3\xA9\xF0\x9F\x98\x80z";
  check(hazar::utf8::next_offset(text, 0) == 1, "next ascii");
  check(hazar::utf8::next_offset(text, 1) == 3, "next two byte");
  check(hazar::utf8::next_offset(text, 3) == 7, "next four byte");
  check(hazar::utf8::next_offset(text, text.size()) == text.size(), "next at end");

  const std::vector<char32_t> codepoints = hazar::utf8::to_codepoints(text);
  check(codepoints.size() == 4, "to_codepoints count");
  check(codepoints[0] == U'a' && codepoints[1] == 0xE9u && codepoints[2] == 0x1F600u &&
            codepoints[3] == U'z',
        "to_codepoints values");

  const std::vector<char32_t> invalid = hazar::utf8::to_codepoints("a\x80z");
  check(invalid.size() == 3 && invalid[1] == hazar::utf8::INVALID_CODEPOINT,
        "invalid marker preserved");
  check(hazar::utf8::from_codepoints(invalid) == "az", "invalid marker skipped on encode");
  check(hazar::utf8::from_codepoints(codepoints) == text, "from_codepoints roundtrip");

  check(hazar::utf8::byte_offset(text, 0) == 0, "byte offset zero");
  check(hazar::utf8::byte_offset(text, 2) == 3, "byte offset two");
  check(hazar::utf8::byte_offset(text, 4) == text.size(), "byte offset end");
  check(hazar::utf8::byte_offset(text, 99) == text.size(), "byte offset clamp");
  check(hazar::utf8::slice(text, 1, 2) == "\xC3\xA9\xF0\x9F\x98\x80", "slice interior");
  check(hazar::utf8::slice(text, 0, 1) == "a", "slice prefix");
  check(hazar::utf8::slice(text, 3, 10) == "z", "slice clamped count");
  check(hazar::utf8::slice(text, 4, 1).empty(), "slice at end");
}

void test_unicode_properties() {
  check(hazar::unicode::is_xid_continue(U'_'), "underscore continue");
  check(hazar::unicode::is_xid_start(U'A'), "ascii upper start");
  check(!hazar::unicode::is_xid_start(U'5'), "digit not start");
  check(hazar::unicode::is_xid_continue(U'5'), "digit continue");
  check(hazar::unicode::is_xid_start(0x00E9u), "latin start");
  check(hazar::unicode::is_xid_start(0x03B1u), "greek start");
  check(hazar::unicode::is_xid_start(0x4E2Du), "cjk start");
  check(!hazar::unicode::is_xid_start(0x0301u), "combining not start");
  check(hazar::unicode::is_xid_continue(0x0301u), "combining continue");
  check(!hazar::unicode::is_xid_start(0x1F600u), "emoji not start");
  check(!hazar::unicode::is_xid_continue(0x1F600u), "emoji not continue");
  check(!hazar::unicode::is_xid_start(U'!'), "punctuation not start");

  check(hazar::utf8::is_name_start_at("_x", 0), "name start underscore helper");
  check(hazar::utf8::is_name_start_at("\xC3\xA9x", 0), "name start multibyte helper");
  check(hazar::utf8::is_name_continue_at("a\xCC\x81", 1), "name continue combining helper");
  check(!hazar::utf8::is_name_start_at("\x80x", 0), "name start invalid utf8");
  check(!hazar::utf8::is_name_continue_at("\x80x", 0), "name continue invalid utf8");

  check(hazar::unicode::is_white_space(U' '), "space is whitespace");
  check(hazar::unicode::is_white_space(0x00A0u), "nbsp is whitespace");
  check(hazar::unicode::is_white_space(0x2003u), "em space is whitespace");
  check(!hazar::unicode::is_white_space(U'a'), "letter not whitespace");
  check(hazar::unicode::is_upper(U'A') && !hazar::unicode::is_upper(U'a'), "upper predicate");
  check(hazar::unicode::is_lower(U'a') && !hazar::unicode::is_lower(U'A'), "lower predicate");
  check(hazar::unicode::is_alpha(0x03B1u) && !hazar::unicode::is_alpha(U'1'), "alpha predicate");
  check(hazar::unicode::is_alnum(U'5') && !hazar::unicode::is_alnum(U'!'), "alnum predicate");
  check(hazar::unicode::is_decimal(U'5'), "ascii decimal");
  check(hazar::unicode::is_digit(U'5'), "ascii decimal is digit");
  check(hazar::unicode::is_numeric(U'5'), "ascii decimal is numeric");
  check(hazar::unicode::is_digit(0x00B2u) && !hazar::unicode::is_decimal(0x00B2u),
        "superscript digit property");
  check(hazar::unicode::is_numeric(0x2160u) && !hazar::unicode::is_decimal(0x2160u),
        "roman numeral numeric property");
  check(!hazar::unicode::is_digit(0x2160u), "roman numeral not digit");
  check(hazar::unicode::is_decimal(0x0660u), "arabic-indic decimal digit");
  check(!hazar::unicode::is_digit(0x00BDu) && hazar::unicode::is_numeric(0x00BDu),
        "fraction numeric not digit");
  check(hazar::unicode::to_upper(U'a') == U'A', "ascii upper mapping");
  check(hazar::unicode::to_upper(0x00E9u) == 0x00C9u, "latin upper mapping");
  check(hazar::unicode::to_lower(U'A') == U'a', "ascii lower mapping");
  check(hazar::unicode::to_upper(0x1F600u) == 0x1F600u, "unmapped upper identity");
  check(hazar::unicode::to_lower(hazar::utf8::INVALID_CODEPOINT) == hazar::utf8::INVALID_CODEPOINT,
        "invalid mapping identity");
}

}

int main() {
  test_encode_decode();
  test_malformed();
  test_iteration_and_slicing();
  test_unicode_properties();
  if (failures > 0) {
    std::cerr << failures << " failure(s)\n";
    return 1;
  }
  std::cout << "utf8 tests passed\n";
  return 0;
}
