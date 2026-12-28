#include <hazar/pipeline.hpp>

#include <cstddef>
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

void check_equal(std::string_view actual, std::string_view expected, std::string_view name) {
  if (actual != expected) {
    std::cerr << name << ": expected [" << expected << "] got [" << actual << "]\n";
    ++failures;
  }
}

void check_contains(std::string_view actual, std::string_view needle, std::string_view name) {
  if (actual.find(needle) == std::string_view::npos) {
    std::cerr << name << ": missing [" << needle << "] in [" << actual << "]\n";
    ++failures;
  }
}

bool skip_whitespace(std::string_view text, std::size_t& index) {
  while (index < text.size() && (text[index] == ' ' || text[index] == '\t' || text[index] == '\n' ||
                                 text[index] == '\r')) {
    ++index;
  }
  return true;
}

bool parse_string(std::string_view text, std::size_t& index) {
  if (index >= text.size() || text[index] != '"') {
    return false;
  }
  ++index;
  while (index < text.size()) {
    const char current = text[index++];
    if (current == '"') {
      return true;
    }
    if (current == '\\') {
      if (index >= text.size()) {
        return false;
      }
      const char escaped = text[index++];
      if (escaped == 'u') {
        if (index + 4 > text.size()) {
          return false;
        }
        for (int i = 0; i < 4; ++i) {
          const char hex = text[index++];
          const bool digit = hex >= '0' && hex <= '9';
          const bool lower = hex >= 'a' && hex <= 'f';
          const bool upper = hex >= 'A' && hex <= 'F';
          if (!digit && !lower && !upper) {
            return false;
          }
        }
      } else if (escaped != '"' && escaped != '\\' && escaped != '/' && escaped != 'b' &&
                 escaped != 'f' && escaped != 'n' && escaped != 'r' && escaped != 't') {
        return false;
      }
      continue;
    }
    if (static_cast<unsigned char>(current) < 0x20) {
      return false;
    }
  }
  return false;
}

bool parse_value(std::string_view text, std::size_t& index);

bool parse_array(std::string_view text, std::size_t& index) {
  if (index >= text.size() || text[index] != '[') {
    return false;
  }
  ++index;
  skip_whitespace(text, index);
  if (index < text.size() && text[index] == ']') {
    ++index;
    return true;
  }
  while (true) {
    if (!parse_value(text, index)) {
      return false;
    }
    skip_whitespace(text, index);
    if (index >= text.size()) {
      return false;
    }
    if (text[index] == ']') {
      ++index;
      return true;
    }
    if (text[index] != ',') {
      return false;
    }
    ++index;
    skip_whitespace(text, index);
  }
}

bool parse_object(std::string_view text, std::size_t& index) {
  if (index >= text.size() || text[index] != '{') {
    return false;
  }
  ++index;
  skip_whitespace(text, index);
  if (index < text.size() && text[index] == '}') {
    ++index;
    return true;
  }
  while (true) {
    if (!parse_string(text, index)) {
      return false;
    }
    skip_whitespace(text, index);
    if (index >= text.size() || text[index] != ':') {
      return false;
    }
    ++index;
    skip_whitespace(text, index);
    if (!parse_value(text, index)) {
      return false;
    }
    skip_whitespace(text, index);
    if (index >= text.size()) {
      return false;
    }
    if (text[index] == '}') {
      ++index;
      return true;
    }
    if (text[index] != ',') {
      return false;
    }
    ++index;
    skip_whitespace(text, index);
  }
}

bool parse_number(std::string_view text, std::size_t& index) {
  const std::size_t start = index;
  if (index < text.size() && text[index] == '-') {
    ++index;
  }
  if (index >= text.size() || text[index] < '0' || text[index] > '9') {
    return false;
  }
  while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
    ++index;
  }
  return index > start;
}

bool parse_value(std::string_view text, std::size_t& index) {
  skip_whitespace(text, index);
  if (index >= text.size()) {
    return false;
  }
  const char current = text[index];
  if (current == '"') {
    return parse_string(text, index);
  }
  if (current == '[') {
    return parse_array(text, index);
  }
  if (current == '{') {
    return parse_object(text, index);
  }
  if (current == '-' || (current >= '0' && current <= '9')) {
    return parse_number(text, index);
  }
  for (const std::string_view literal : {"true", "false", "null"}) {
    if (text.substr(index, literal.size()) == literal) {
      index += literal.size();
      return true;
    }
  }
  return false;
}

bool valid_json(std::string_view text) {
  std::size_t index = 0;
  if (!parse_value(text, index)) {
    return false;
  }
  skip_whitespace(text, index);
  return index == text.size();
}

void test_html_backend_run() {
  const hazar::pipeline::Result result = hazar::pipeline::run("hello *world*");
  check_equal(result.html, "hello <strong>world</strong>", "run html uses backend");
  check_equal(hazar::pipeline::run("").html, "", "empty run html");

  const hazar::pipeline::Result heading = hazar::pipeline::run("= Title");
  check_contains(heading.html, "<h1>Title</h1>", "heading through backend");
}

void test_value_records() {
  const hazar::pipeline::Result result = hazar::pipeline::run("\\bold(\"hi\")");
  check_equal(result.html, "<strong>hi</strong>", "constructor html");
  check(result.values.size() == 2, "nested value record count");
  check(result.roots.size() == 1 && result.roots.front() == 0, "one root record");
  if (result.values.size() == 2) {
    const hazar::pipeline::ValueRecord& root = result.values[0];
    const hazar::pipeline::ValueRecord& child = result.values[1];
    check(root.parent == hazar::pipeline::no_parent, "root has no parent");
    check(root.type == hazar::ValueType::OBJECT, "root is object");
    check_equal(root.constructor, "bold", "root constructor name");
    check_equal(root.pretty, "\\bold(\"hi\")", "root pretty output");
    check(root.has_source && root.source_start == 1 && root.source_end == 11,
          "root source byte span");
    check(root.children.size() == 1 && root.children.front() == 1, "root child link");
    check(child.parent == 0, "child parent link");
    check(child.type == hazar::ValueType::STRING, "child is string");
    check_equal(child.text, "hi", "child raw string text");
    check_equal(child.pretty, "\"hi\"", "child pretty string");
    check(child.children.empty(), "child has no children");
    check(child.has_source && child.source_start >= root.source_start &&
              child.source_end <= root.source_end,
          "child source span inside root");
  }

  const hazar::pipeline::Result empty = hazar::pipeline::run("");
  check(empty.values.empty(), "empty run has no values");
  check(empty.roots.empty(), "empty run has no roots");

  const hazar::pipeline::Result character = hazar::pipeline::run("\\'a'");
  check_equal(character.html, "a", "char html text");
  check(character.values.size() == 1, "char record count");
  if (!character.values.empty()) {
    const hazar::pipeline::ValueRecord& record = character.values[0];
    check(record.type == hazar::ValueType::CHAR, "char record type");
    check_equal(record.text, "a", "char record text");
    check_equal(record.pretty, "'a'", "char record pretty");
  }
  const hazar::pipeline::Result escaped_char = hazar::pipeline::run("\\'<'");
  check_equal(escaped_char.html, "&lt;", "char html escapes");
  if (!escaped_char.values.empty()) {
    check_equal(escaped_char.values[0].text, "<", "char record raw less than");
    check_equal(escaped_char.values[0].pretty, "'<'", "char record pretty less than");
  }
  const hazar::pipeline::Result multibyte_char = hazar::pipeline::run("\\'é'");
  check_equal(multibyte_char.html, "é", "multibyte char html");
  if (!multibyte_char.values.empty()) {
    check_equal(multibyte_char.values[0].text, "é", "multibyte char record text");
  }
}

void test_diagnostics() {
  const hazar::pipeline::Result warning = hazar::pipeline::run("\\div(1, 0)");
  check_contains(warning.html, "backend-diagnostic--warning", "warning block");
  check_contains(warning.html, "division by zero", "warning message");
  bool found_warning = false;
  for (const hazar::pipeline::ValueRecord& record : warning.values) {
    if (record.constructor == "warn") {
      found_warning = true;
      check(record.children.size() == 1, "warning message child");
      if (!record.children.empty() && record.children.front() < warning.values.size()) {
        check_equal(warning.values[record.children.front()].text, "division by zero",
                    "warning child text");
      }
    }
  }
  check(found_warning, "warning record present");

  const hazar::pipeline::Result error = hazar::pipeline::run("\\at(1, 0)");
  check_contains(error.html, "backend-diagnostic--error", "error block");
  check_contains(error.html, "role=\"alert\"", "error role");
  check_contains(error.html, "at expects an array, object, or string", "error message");
  bool found_error = false;
  for (const hazar::pipeline::ValueRecord& record : error.values) {
    if (record.constructor == "error") {
      found_error = true;
      check(record.has_source, "error record has source span");
      if (!record.children.empty() && record.children.front() < error.values.size()) {
        check_equal(error.values[record.children.front()].text,
                    "at expects an array, object, or string", "error child text");
      }
    }
  }
  check(found_error, "error record present");
}

void test_json() {
  const hazar::pipeline::Result result = hazar::pipeline::run("say \"hi\" \\");
  const std::string json = hazar::pipeline::to_json(result);
  check(valid_json(json), "pipeline json is syntactically valid");
  check_contains(json, "\"html\":", "json html field");
  check_contains(json, "\"values\":", "json values field");
  check_contains(json, "\"roots\":", "json roots field");
  check_contains(json, "\\\"hi\\\"", "json escapes quotes");
  check_contains(json, "\\\\", "json escapes backslash");
  check(json.find('\n') == std::string::npos, "json escapes newline");

  const hazar::pipeline::Result newline = hazar::pipeline::run("\\error(\"line\\n\")");
  const std::string newline_json = hazar::pipeline::to_json(newline);
  check(valid_json(newline_json), "newline json is valid");
  check_contains(newline_json, "\\u000a", "json encodes control character");
  check(newline_json.find('\n') == std::string::npos, "newline json has no raw newline");
}

void test_run_only_errors() {
  const hazar::pipeline::Result name_error = hazar::pipeline::run("\\unknown(1)");
  check_contains(name_error.html, "unknown name: unknown", "unknown name run error");
  check_contains(name_error.html, "backend-diagnostic--error", "unknown name diagnostic class");
}

}

int main() {
  test_html_backend_run();
  test_value_records();
  test_diagnostics();
  test_json();
  test_run_only_errors();
  if (failures > 0) {
    std::cerr << failures << " failures\n";
    return 1;
  }
  return 0;
}
