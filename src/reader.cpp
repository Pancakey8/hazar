#include <hazar/reader.hpp>

#include <hazar/vm.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace hazar {
namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool is_name_start(char c) {
  const auto byte = static_cast<unsigned char>(c);
  return (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || byte == '_' ||
         byte >= 0x80;
}

bool is_name_continue(char c) {
  const auto byte = static_cast<unsigned char>(c);
  return is_name_start(c) || (byte >= '0' && byte <= '9');
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

void append_utf8(std::string& out, std::uint32_t codepoint) {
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
}

bool is_diagnostic(const VM& vm, const Value& value) {
  if (!value.is_object() || value.object == nullptr) {
    return false;
  }
  const SymbolId symbol = value.object->ctor_symbol;
  return (vm.warn_symbol && symbol == *vm.warn_symbol) ||
         (vm.error_symbol && symbol == *vm.error_symbol);
}

struct DepthGuard {
  std::size_t& depth;
  explicit DepthGuard(std::size_t& value) : depth(value) { ++depth; }
  ~DepthGuard() { --depth; }
};

struct ReaderContext final : ReadContext {
  Reader& reader;

  explicit ReaderContext(Reader& value) : reader(value) {}

  bool at_end() const override { return reader.at_end(); }
  char peek() const override { return reader.peek(); }
  std::string_view remaining() const override { return reader.remaining(); }
  bool starts_with(std::string_view text) const override { return reader.starts_with(text); }
  bool at_beginning_of_line() const override { return reader.at_beginning_of_line(); }
  void advance(std::size_t count) override { reader.advance(count); }
  void skip_ws() override { reader.skip_ws(); }
  void read_line_contents(VM& vm, std::vector<Value>& emissions,
                          std::vector<Value>& warnings) override {
    reader.read_line_contents(vm, emissions, warnings);
  }
  void fail_handler() override { reader.fail_handler(); }
  SourceLocation current_location() const override { return reader.current_location(); }
  std::string_view source_text() const override { return reader.source_text(); }
};

void split_emissions(const VM& vm, const std::vector<Value>& emitted, std::vector<Value>& values,
                     std::vector<Value>& warnings) {
  std::size_t split = emitted.size();
  while (split > 0 && is_diagnostic(vm, emitted[split - 1])) {
    --split;
  }
  values.insert(values.end(), emitted.begin(),
                emitted.begin() + static_cast<std::ptrdiff_t>(split));
  warnings.insert(warnings.end(), emitted.begin() + static_cast<std::ptrdiff_t>(split),
                  emitted.end());
}

}

Reader::Reader(std::string input) : source(std::move(input)) {}

void Reader::read(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  ReaderContext context(*this);
  ReadContextScope context_scope(vm, context);
  was_interrupted = false;
  handler_failed_flag = false;
  active_escape_start.reset();
  failure.reset();
  read_document(vm, emissions);
}

bool Reader::failure_pending() const { return failure.has_value(); }

void Reader::fail(std::string message) {
  if (!failure) {
    failure = ReadFailure{std::move(message), position};
    return;
  }
  if (position > failure->position) {
    failure->position = position;
  }
}

void Reader::clear_failure() { failure.reset(); }

bool Reader::interrupted() const { return was_interrupted; }

std::string_view Reader::source_text() const { return source; }

bool Reader::at_end() const { return position >= source.size(); }

char Reader::peek() const { return source[position]; }

std::string_view Reader::remaining() const { return std::string_view(source).substr(position); }

bool Reader::starts_with(std::string_view text) const { return remaining().starts_with(text); }

bool Reader::at_beginning_of_line() const { return beginning_of_line; }

Reader::State Reader::save_state() const { return State{position, beginning_of_line}; }

void Reader::restore_state(State state) {
  position = state.position;
  beginning_of_line = state.beginning_of_line;
}

void Reader::advance(std::size_t count) {
  const std::size_t end = position + count > source.size() ? source.size() : position + count;
  for (std::size_t i = position; i < end; ++i) {
    beginning_of_line = source[i] == '\n';
  }
  position = end;
}

char Reader::next_char() {
  if (at_end()) {
    return '\0';
  }
  const char c = peek();
  advance(1);
  return c;
}

void Reader::skip_ws() {
  while (!at_end() && is_ws(peek())) {
    advance(1);
  }
}

std::optional<std::size_t> Reader::marker_length() const {
  std::size_t i = position;
  while (i < source.size() && (source[i] == ' ' || source[i] == '\t')) {
    ++i;
  }
  if (i + 2 > source.size() || source[i] != ':' || source[i + 1] != ':') {
    return std::nullopt;
  }
  i += 2;
  while (i < source.size() && (source[i] == ' ' || source[i] == '\t')) {
    ++i;
  }
  if (i < source.size()) {
    if (source[i] == '\r') {
      ++i;
      if (i < source.size() && source[i] == '\n') {
        ++i;
      }
    } else if (source[i] == '\n') {
      ++i;
    } else {
      return std::nullopt;
    }
  }
  return i - position;
}

std::optional<Reader::StatementStart> Reader::statement_start() {
  if (!beginning_of_line) {
    return std::nullopt;
  }
  const State saved = save_state();
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  if (at_end() || peek() != ':' || position + 1 >= source.size() || source[position + 1] != ':') {
    restore_state(saved);
    return std::nullopt;
  }
  advance(2);
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  std::vector<std::string> flags;
  while (!at_end() && peek() != '\n' && peek() != '\r') {
    auto name = parse_name();
    if (!name) {
      restore_state(saved);
      return std::nullopt;
    }
    flags.push_back(std::move(*name));
    while (!at_end() && (peek() == ' ' || peek() == '\t')) {
      advance(1);
    }
  }
  if (!at_end()) {
    if (peek() == '\r') {
      advance(1);
      if (!at_end() && peek() == '\n') {
        advance(1);
      }
    } else if (peek() == '\n') {
      advance(1);
    }
  }
  const std::size_t length = position - saved.position;
  restore_state(saved);
  return StatementStart{length, std::move(flags)};
}

void Reader::read_document(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  std::string plain;
  std::optional<std::size_t> plain_start;
  while (!at_end() && !was_interrupted) {
    if (beginning_of_line) {
      if (const auto start = statement_start()) {
        flush_plain(vm, plain, plain_start, emissions, position);
        read_statement_block(vm, emissions, *start);
        continue;
      }
    }
    if (peek() == '\\') {
      flush_plain(vm, plain, plain_start, emissions, position);
      handle_backslash(vm, emissions, emissions);
      continue;
    }
    if (try_wrap_escape(vm, plain, plain_start, emissions, emissions)) {
      continue;
    }
    if (try_reading_escape(vm, plain, plain_start, emissions, emissions)) {
      continue;
    }
    const std::size_t char_position = position;
    const char c = peek();
    advance(1);
    append_plain(plain, plain_start, c, char_position);
  }
  if (!was_interrupted) {
    flush_plain(vm, plain, plain_start, emissions, position);
  }
}

void Reader::read_statement_block(VM& vm, std::vector<Value>& emissions,
                                  const StatementStart& start) {
  GCRoot emissions_root(vm.heap, &emissions);
  const std::size_t block_start = position;
  advance(start.length);
  bool quiet = false;
  for (const std::string& flag : start.flags) {
    if (flag == "quiet") {
      quiet = true;
    }
  }
  std::vector<Value> contents;
  GCRoot contents_root(vm.heap, &contents);
  const SourceLocation marker_location = make_location(block_start, block_start + start.length);
  for (const std::string& flag : start.flags) {
    if (flag != "quiet") {
      std::string message = "Unused flag: ";
      message.append(flag);
      push_warning(vm, contents, message, marker_location);
    }
  }
  while (!at_end() && !was_interrupted) {
    if (beginning_of_line) {
      if (const auto closing = marker_length()) {
        advance(*closing);
        break;
      }
    }
    if (is_ws(peek())) {
      advance(1);
      continue;
    }
    std::vector<Value> parsed;
    GCRoot parsed_root(vm.heap, &parsed);
    if (parse_statement(vm, parsed)) {
      std::vector<Value> statement_values;
      std::vector<Value> statement_diagnostics;
      GCRoot statement_values_root(vm.heap, &statement_values);
      GCRoot statement_diagnostics_root(vm.heap, &statement_diagnostics);
      split_emissions(vm, parsed, statement_values, statement_diagnostics);
      contents.insert(contents.end(), statement_diagnostics.begin(), statement_diagnostics.end());
      contents.insert(contents.end(), statement_values.begin(), statement_values.end());
      continue;
    }
    if (!failure) {
      fail("invalid statement");
    }
    const std::string message = failure->message;
    clear_failure();
    collapse_statement_context();
    push_reader_error(vm, emissions, message, make_location(block_start, position));
    return;
  }
  if (contents.empty()) {
    return;
  }
  const SourceLocation location = make_location(block_start, position);
  const std::span<const Value> fields(contents.data(), contents.size());
  Value block = make_ctor(vm, "do", fields, location);
  if (quiet) {
    const std::array<Value, 1> wrapped{block};
    block = make_ctor(vm, "quiet", wrapped, location);
  }
  emissions.push_back(block);
}

void Reader::collapse_statement_context() {
  while (!at_end()) {
    if (beginning_of_line) {
      if (const auto closing = marker_length()) {
        advance(*closing);
        return;
      }
    }
    advance(1);
  }
}

void Reader::push_reader_error(VM& vm, std::vector<Value>& emissions, std::string_view message,
                               SourceLocation location) {
  GCRoot emissions_root(vm.heap, &emissions);
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const std::array<Value, 1> fields{message_value};
  emissions.push_back(make_ctor(vm, "error", fields, location));
}

bool Reader::read_wrap_content(VM& vm, std::vector<Value>& content, std::vector<Value>& warnings,
                               std::string_view closing) {
  GCRoot content_root(vm.heap, &content);
  GCRoot warnings_root(vm.heap, &warnings);
  std::string plain;
  std::optional<std::size_t> plain_start;
  const std::size_t content_start = position;
  while (!at_end() && !was_interrupted) {
    if (starts_with(closing)) {
      if (position == content_start) {
        return false;
      }
      flush_plain(vm, plain, plain_start, content, position);
      advance(closing.size());
      return true;
    }
    if (peek() == '\n' || peek() == '\r') {
      return false;
    }
    if (peek() == '\\') {
      flush_plain(vm, plain, plain_start, content, position);
      handle_backslash(vm, content, warnings);
      continue;
    }
    if (try_wrap_escape(vm, plain, plain_start, content, warnings)) {
      continue;
    }
    if (try_reading_escape(vm, plain, plain_start, content, warnings)) {
      continue;
    }
    const std::size_t char_position = position;
    const char c = peek();
    advance(1);
    append_plain(plain, plain_start, c, char_position);
  }
  return false;
}

bool Reader::try_wrap_escape(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                             std::vector<Value>& emissions, std::vector<Value>& warnings) {
  GCRoot emissions_root(vm.heap, &emissions);
  GCRoot warnings_root(vm.heap, &warnings);
  const auto match = vm.wrap_escapes.match_longest(remaining());
  if (!match) {
    return false;
  }
  const std::size_t match_start = position;
  const std::string closing(source.data() + position, match->length);
  advance(match->length);
  const State after_open = save_state();
  std::vector<Value> content;
  std::vector<Value> content_warnings;
  GCRoot content_root(vm.heap, &content);
  GCRoot content_warnings_root(vm.heap, &content_warnings);
  const std::optional<std::string> previous_closing = wrap_closing;
  wrap_closing = closing;
  const bool wrapped = read_wrap_content(vm, content, content_warnings, closing);
  wrap_closing = previous_closing;
  if (wrapped) {
    flush_plain(vm, plain, plain_start, emissions, match_start);
    const std::size_t previous_start = active_escape_start.value_or(0);
    const bool had_active = active_escape_start.has_value();
    active_escape_start = match_start;
    const SourceLocation call_site = current_location();
    std::vector<Value> emitted;
    GCRoot emitted_root(vm.heap, &emitted);
    const Result result = match->value.invoke(vm, std::span<Value>(content), emitted, call_site);
    if (had_active) {
      active_escape_start = previous_start;
    } else {
      active_escape_start.reset();
    }
    split_emissions(vm, emitted, emissions, warnings);
    warnings.insert(warnings.end(), content_warnings.begin(), content_warnings.end());
    if (!result.is_normal()) {
      was_interrupted = true;
    }
    return true;
  }
  if (was_interrupted) {
    return true;
  }
  restore_state(after_open);
  if (plain.empty()) {
    plain_start = match_start;
  }
  plain.append(closing);
  return true;
}

bool Reader::try_reading_escape(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                                std::vector<Value>& emissions, std::vector<Value>& warnings) {
  GCRoot emissions_root(vm.heap, &emissions);
  GCRoot warnings_root(vm.heap, &warnings);
  const auto match = vm.read_escapes.match_longest(remaining());
  if (!match) {
    return false;
  }
  if (!match->value.allow_inline && !beginning_of_line) {
    return false;
  }
  flush_plain(vm, plain, plain_start, emissions, position);
  const std::size_t match_start = position;
  const std::string sequence(source.data() + position, match->length);
  advance(match->length);
  const State after_match = save_state();
  const std::size_t previous_start = active_escape_start.value_or(0);
  const bool had_active = active_escape_start.has_value();
  active_escape_start = match_start;
  handler_failed_flag = false;
  const SourceLocation call_site = current_location();
  std::vector<Value> emitted;
  GCRoot emitted_root(vm.heap, &emitted);
  const Result result = match->value.handler.invoke(vm, std::span<Value>{}, emitted, call_site);
  const bool failed = handler_failed_flag;
  handler_failed_flag = false;
  if (had_active) {
    active_escape_start = previous_start;
  } else {
    active_escape_start.reset();
  }
  if (failed) {
    restore_state(after_match);
    if (plain.empty()) {
      plain_start = match_start;
    }
    plain.append(sequence);
    return true;
  }
  split_emissions(vm, emitted, emissions, warnings);
  if (!result.is_normal()) {
    was_interrupted = true;
  }
  return true;
}

void Reader::handle_backslash(VM& vm, std::vector<Value>& emissions, std::vector<Value>& warnings) {
  GCRoot emissions_root(vm.heap, &emissions);
  GCRoot warnings_root(vm.heap, &warnings);
  const std::size_t start = position;
  if (position + 1 < source.size() && source[position + 1] == '\\') {
    advance(2);
    const auto location = make_location(start, position);
    emissions.push_back(Value::from_string(vm.heap.allocate_string("\\"), location));
    return;
  }
  const State saved = save_state();
  advance(1);
  std::vector<Value> parsed;
  GCRoot parsed_root(vm.heap, &parsed);
  if (parse_expression(vm, parsed) && !parsed.empty()) {
    parsed.front().source = make_location(start, position);
    emissions.push_back(std::move(parsed.front()));
    warnings.insert(warnings.end(), parsed.begin() + 1, parsed.end());
    return;
  }
  if (!failure) {
    fail("invalid expression");
  }
  const std::size_t failure_position = std::max(failure->position, saved.position + 1);
  const std::string message = failure->message;
  restore_state(saved);
  advance(std::min(failure_position, source.size()) - saved.position);
  push_reader_error(vm, emissions, message, make_location(saved.position, position));
  clear_failure();
}

void Reader::flush_plain(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                         std::vector<Value>& emissions, std::size_t end) {
  GCRoot emissions_root(vm.heap, &emissions);
  if (plain.empty()) {
    return;
  }
  const SourceLocation location = plain_start ? make_location(*plain_start, end) : SourceLocation{};
  emissions.push_back(Value::from_string(vm.heap.allocate_string(plain), location));
  plain.clear();
  plain_start.reset();
}

void Reader::append_plain(std::string& plain, std::optional<std::size_t>& plain_start, char c,
                          std::size_t char_position) {
  if (!plain_start) {
    plain_start = char_position;
  }
  plain.push_back(c);
}

void Reader::skip_to_line_end() {
  while (!at_end() && peek() != '\n') {
    advance(1);
  }
  if (!at_end() && peek() == '\n') {
    advance(1);
  }
}

bool Reader::parse_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  if (parse_assignment_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_let_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_fun_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_type_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_emit_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_throw_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_exit_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_label_statement(vm, emissions)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_comment()) {
    return true;
  }
  restore_state(saved);
  if (parse_expression(vm, emissions)) {
    return true;
  }
  restore_state(saved);
  return false;
}

bool Reader::parse_comment() {
  if (at_end() || peek() != '#') {
    return false;
  }
  skip_to_line_end();
  return true;
}

bool Reader::parse_let_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  if (!remaining().starts_with("let") || position + 3 >= source.size() ||
      !is_ws(source[position + 3])) {
    return false;
  }
  advance(3);
  skip_ws();
  const std::size_t name_start = position;
  auto name = parse_name();
  if (!name) {
    fail("let: expected a name");
    restore_state(saved);
    return false;
  }
  const std::size_t name_end = position;
  skip_ws();
  if (at_end() || peek() != '=') {
    fail("let: expected '='");
    restore_state(saved);
    return false;
  }
  advance(1);
  skip_ws();
  std::vector<Value> expression;
  GCRoot expression_root(vm.heap, &expression);
  if (!parse_expression(vm, expression) || expression.empty()) {
    if (!failure) {
      fail("let: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const Value name_value =
      Value::from_symbol(vm.intern(*name), make_location(name_start, name_end));
  const std::array<Value, 2> fields{name_value, expression.front()};
  emissions.push_back(make_ctor(vm, "let", fields, location));
  emissions.insert(emissions.end(), expression.begin() + 1, expression.end());
  return true;
}

bool Reader::parse_fun_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  bool is_macro = false;
  if (remaining().starts_with("fun") && position + 3 < source.size() &&
      is_ws(source[position + 3])) {
    advance(3);
  } else if (remaining().starts_with("macro") && position + 5 < source.size() &&
             is_ws(source[position + 5])) {
    is_macro = true;
    advance(5);
  } else {
    return false;
  }
  skip_ws();
  const std::size_t name_start = position;
  auto name = parse_name();
  if (!name) {
    fail("fun: expected a name");
    restore_state(saved);
    return false;
  }
  const std::size_t name_end = position;
  skip_ws();
  if (at_end() || peek() != '(') {
    fail("fun: expected '('");
    restore_state(saved);
    return false;
  }
  advance(1);
  skip_ws();
  std::vector<SymbolId> required;
  std::vector<SymbolId> optional;
  std::optional<SymbolId> rest_name;
  bool has_rest = false;
  if (!at_end() && peek() == ')') {
    advance(1);
  } else {
    bool in_optional = false;
    while (true) {
      if (remaining().starts_with("..")) {
        advance(2);
        has_rest = true;
        skip_ws();
        if (!at_end() && peek() != ')') {
          auto parsed_rest = parse_name();
          if (!parsed_rest) {
            fail("fun: expected a rest argument name");
            restore_state(saved);
            return false;
          }
          rest_name = vm.intern(*parsed_rest);
        }
        skip_ws();
        if (at_end() || peek() != ')') {
          fail("fun: expected ')'");
          restore_state(saved);
          return false;
        }
        advance(1);
        break;
      }
      auto parameter = parse_name();
      if (!parameter) {
        fail("fun: expected an argument name");
        restore_state(saved);
        return false;
      }
      bool is_optional = false;
      if (!at_end() && peek() == '?') {
        advance(1);
        is_optional = true;
        in_optional = true;
      }
      if (in_optional && !is_optional) {
        fail("fun: required argument after optional argument");
        restore_state(saved);
        return false;
      }
      (is_optional ? optional : required).push_back(vm.intern(*parameter));
      skip_ws();
      if (at_end()) {
        fail("fun: expected ')'");
        restore_state(saved);
        return false;
      }
      if (peek() == ',') {
        advance(1);
        skip_ws();
        continue;
      }
      if (peek() == ')') {
        advance(1);
        break;
      }
      fail("fun: expected ',' or ')'");
      restore_state(saved);
      return false;
    }
  }
  std::vector<SymbolId> parameters = required;
  parameters.insert(parameters.end(), optional.begin(), optional.end());
  if (rest_name) {
    parameters.push_back(*rest_name);
  }
  for (std::size_t i = 0; i < parameters.size(); ++i) {
    for (std::size_t j = i + 1; j < parameters.size(); ++j) {
      if (parameters[i] == parameters[j]) {
        fail("fun: duplicate argument name");
        restore_state(saved);
        return false;
      }
    }
  }
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  if (at_end() || peek() != '{') {
    fail("fun: expected a body");
    restore_state(saved);
    return false;
  }
  std::vector<Value> statements;
  GCRoot statements_root(vm.heap, &statements);
  bool raw = false;
  if (!parse_body(vm, statements, false, raw)) {
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const SourceLocation name_location = make_location(name_start, name_end);
  std::vector<Value> fields;
  GCRoot fields_root(vm.heap, &fields);
  fields.push_back(Value::from_symbol(vm.intern(*name), name_location));
  std::vector<Value> required_values;
  GCRoot required_values_root(vm.heap, &required_values);
  for (const SymbolId symbol : required) {
    required_values.push_back(Value::from_symbol(symbol));
  }
  fields.push_back(make_ctor(vm, "array", required_values, location));
  std::vector<Value> optional_values;
  GCRoot optional_values_root(vm.heap, &optional_values);
  for (const SymbolId symbol : optional) {
    optional_values.push_back(Value::from_symbol(symbol));
  }
  fields.push_back(make_ctor(vm, "array", optional_values, location));
  if (!has_rest) {
    fields.push_back(Value::nil(location));
  } else if (rest_name) {
    fields.push_back(Value::from_symbol(*rest_name, location));
  } else {
    fields.push_back(Value::from_bool(true, location));
  }
  fields.push_back(make_ctor(vm, "block", statements, location));
  emissions.push_back(make_ctor(vm, is_macro ? "defmacro" : "defun", fields, location));
  return true;
}

bool Reader::parse_type_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  if (!remaining().starts_with("type") || position + 4 >= source.size() ||
      !is_ws(source[position + 4])) {
    return false;
  }
  advance(4);
  if (body_depth > 0) {
    skip_ws();
    fail("type: definitions must be top level");
    restore_state(saved);
    return false;
  }
  skip_ws();
  const std::size_t name_start = position;
  auto name = parse_name();
  if (!name) {
    fail("type: expected a name");
    restore_state(saved);
    return false;
  }
  const std::size_t name_end = position;
  skip_ws();
  if (at_end() || peek() != '(') {
    fail("type: expected '('");
    restore_state(saved);
    return false;
  }
  advance(1);
  skip_ws();
  struct TypeField {
    SymbolId name;
    std::optional<SymbolId> hint;
  };
  std::vector<TypeField> required;
  std::vector<TypeField> optional;
  std::optional<SymbolId> rest_name;
  bool has_rest = false;
  if (!at_end() && peek() == ')') {
    advance(1);
  } else {
    bool in_optional = false;
    while (true) {
      if (remaining().starts_with("..")) {
        advance(2);
        has_rest = true;
        skip_ws();
        if (!at_end() && peek() != ')') {
          auto parsed_rest = parse_name();
          if (!parsed_rest) {
            fail("type: expected a rest field name");
            restore_state(saved);
            return false;
          }
          rest_name = vm.intern(*parsed_rest);
        }
        skip_ws();
        if (at_end() || peek() != ')') {
          fail("type: expected ')'");
          restore_state(saved);
          return false;
        }
        advance(1);
        break;
      }
      auto field_name = parse_name();
      if (!field_name) {
        fail("type: expected a field name");
        restore_state(saved);
        return false;
      }
      bool is_optional = false;
      if (!at_end() && peek() == '?') {
        advance(1);
        is_optional = true;
        in_optional = true;
      }
      if (in_optional && !is_optional) {
        fail("type: required field after optional field");
        restore_state(saved);
        return false;
      }
      skip_ws();
      std::optional<SymbolId> hint;
      if (!at_end() && peek() == ':') {
        advance(1);
        skip_ws();
        auto hint_name = parse_name();
        if (!hint_name) {
          fail("type: expected a type hint");
          restore_state(saved);
          return false;
        }
        hint = vm.intern(*hint_name);
      }
      TypeField field{vm.intern(*field_name), hint};
      (is_optional ? optional : required).push_back(field);
      skip_ws();
      if (at_end()) {
        fail("type: expected ')'");
        restore_state(saved);
        return false;
      }
      if (peek() == ',') {
        advance(1);
        skip_ws();
        continue;
      }
      if (peek() == ')') {
        advance(1);
        break;
      }
      fail("type: expected ',' or ')'");
      restore_state(saved);
      return false;
    }
  }
  std::vector<SymbolId> field_names;
  for (const TypeField& field : required) {
    field_names.push_back(field.name);
  }
  for (const TypeField& field : optional) {
    field_names.push_back(field.name);
  }
  if (rest_name) {
    field_names.push_back(*rest_name);
  }
  for (std::size_t i = 0; i < field_names.size(); ++i) {
    for (std::size_t j = i + 1; j < field_names.size(); ++j) {
      if (field_names[i] == field_names[j]) {
        fail("type: duplicate field name");
        restore_state(saved);
        return false;
      }
    }
  }
  const SourceLocation location = make_location(saved.position, position);
  const SourceLocation name_location = make_location(name_start, name_end);
  std::vector<Value> fields;
  GCRoot fields_root(vm.heap, &fields);
  fields.push_back(Value::from_symbol(vm.intern(*name), name_location));
  auto append_fields = [&](const std::vector<TypeField>& entries) {
    std::vector<Value> descriptors;
    GCRoot descriptors_root(vm.heap, &descriptors);
    for (const TypeField& field : entries) {
      std::array<Value, 2> parts{Value::from_symbol(field.name),
                                 field.hint ? Value::from_symbol(*field.hint) : Value::nil()};
      descriptors.push_back(make_ctor(vm, "array", parts, location));
    }
    return make_ctor(vm, "array", descriptors, location);
  };
  fields.push_back(append_fields(required));
  fields.push_back(append_fields(optional));
  if (!has_rest) {
    fields.push_back(Value::nil(location));
  } else if (rest_name) {
    fields.push_back(Value::from_symbol(*rest_name, location));
  } else {
    fields.push_back(Value::from_bool(true, location));
  }
  emissions.push_back(make_ctor(vm, "type", fields, location));
  return true;
}

bool Reader::parse_assignment_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  const std::size_t name_start = position;
  auto name = parse_name();
  if (!name) {
    return false;
  }
  const std::size_t name_end = position;
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  if (at_end() || peek() != '=' || (position + 1 < source.size() && source[position + 1] == '=')) {
    restore_state(saved);
    return false;
  }
  advance(1);
  skip_ws();
  std::vector<Value> expression;
  GCRoot expression_root(vm.heap, &expression);
  if (!parse_expression(vm, expression) || expression.empty()) {
    if (!failure) {
      fail("assignment: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const Value name_value =
      Value::from_symbol(vm.intern(*name), make_location(name_start, name_end));
  const std::array<Value, 2> fields{name_value, expression.front()};
  emissions.push_back(make_ctor(vm, "set", fields, location));
  emissions.insert(emissions.end(), expression.begin() + 1, expression.end());
  return true;
}

bool Reader::parse_emit_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  if (!remaining().starts_with("emit")) {
    return false;
  }
  const State saved = save_state();
  if (position + 4 >= source.size() || !is_ws(source[position + 4])) {
    return false;
  }
  advance(4);
  skip_ws();
  std::vector<Value> expression;
  GCRoot expression_root(vm.heap, &expression);
  if (!parse_expression(vm, expression) || expression.empty()) {
    if (!failure) {
      fail("emit: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const std::array<Value, 1> fields{expression.front()};
  emissions.push_back(make_ctor(vm, "emit", fields, location));
  emissions.insert(emissions.end(), expression.begin() + 1, expression.end());
  return true;
}

bool Reader::parse_throw_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  if (!remaining().starts_with("throw")) {
    return false;
  }
  const State saved = save_state();
  if (position + 5 >= source.size() || !is_ws(source[position + 5])) {
    return false;
  }
  advance(5);
  skip_ws();
  std::vector<Value> expression;
  GCRoot expression_root(vm.heap, &expression);
  if (!parse_expression(vm, expression) || expression.empty()) {
    if (!failure) {
      fail("throw: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const std::array<Value, 1> fields{expression.front()};
  emissions.push_back(make_ctor(vm, "throw", fields, location));
  emissions.insert(emissions.end(), expression.begin() + 1, expression.end());
  return true;
}

bool Reader::parse_exit_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  if (!remaining().starts_with("exit")) {
    return false;
  }
  const std::size_t keyword_end = position + 4;
  if (keyword_end < source.size()) {
    const char next = source[keyword_end];
    if (!is_ws(next) && next != '}') {
      return false;
    }
  }
  const State saved = save_state();
  advance(4);
  bool has_operand = false;
  {
    std::size_t i = position;
    while (i < source.size() && (source[i] == ' ' || source[i] == '\t')) {
      ++i;
    }
    if (i < source.size() && source[i] != '\n' && source[i] != '\r' && source[i] != '}') {
      has_operand = true;
    }
  }
  if (!has_operand) {
    const SourceLocation location = make_location(saved.position, position);
    emissions.push_back(make_ctor(vm, "exit", {}, location));
    return true;
  }
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  bool dynamic = false;
  if (!at_end() && peek() == '@') {
    dynamic = true;
    advance(1);
  }
  auto name = parse_name();
  if (!name) {
    fail("exit: expected a name");
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const Value name_value = Value::from_symbol(vm.intern(*name), location);
  if (dynamic) {
    const std::array<Value, 2> fields{name_value, Value::from_bool(true)};
    emissions.push_back(make_ctor(vm, "exit", fields, location));
  } else {
    const std::array<Value, 1> fields{name_value};
    emissions.push_back(make_ctor(vm, "exit", fields, location));
  }
  return true;
}

bool Reader::parse_label_statement(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  const std::size_t name_start = position;
  auto name = parse_name();
  if (!name) {
    return false;
  }
  const std::size_t name_end = position;
  if (at_end() || peek() != ':') {
    restore_state(saved);
    return false;
  }
  advance(1);
  skip_ws();
  const std::size_t body_start = position;
  bool raw = false;
  std::vector<Value> statements;
  GCRoot statements_root(vm.heap, &statements);
  if (!parse_body(vm, statements, true, raw)) {
    restore_state(saved);
    return false;
  }
  const SourceLocation body_location = make_location(body_start, position);
  const SourceLocation name_location = make_location(name_start, name_end);
  Value body =
      make_ctor(vm, raw ? "rawblock" : "block",
                std::span<const Value>(statements.data(), statements.size()), body_location);
  const Value name_value = Value::from_symbol(vm.intern(*name), name_location);
  const std::array<Value, 2> fields{name_value, body};
  emissions.push_back(make_ctor(vm, "label", fields, make_location(saved.position, position)));
  return true;
}

bool Reader::parse_body(VM& vm, std::vector<Value>& statements, bool allow_raw, bool& raw) {
  GCRoot statements_root(vm.heap, &statements);
  DepthGuard depth_guard(body_depth);
  raw = false;
  if (at_end()) {
    fail("expected a body");
    return false;
  }
  if (peek() == '{') {
    advance(1);
  } else if (allow_raw && remaining().starts_with("@{")) {
    raw = true;
    advance(2);
  } else {
    fail("expected a body");
    return false;
  }
  while (true) {
    skip_ws();
    if (at_end()) {
      fail("unterminated body");
      return false;
    }
    if (peek() == '}') {
      advance(1);
      return true;
    }
    std::vector<Value> statement;
    GCRoot statement_root(vm.heap, &statement);
    if (!parse_statement(vm, statement)) {
      if (!failure) {
        fail("expected a statement");
      }
      return false;
    }
    statements.insert(statements.end(), statement.begin(), statement.end());
  }
}

bool Reader::parse_match_expression(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  if (!remaining().starts_with("match")) {
    return false;
  }
  if (position + 5 >= source.size() || !is_ws(source[position + 5])) {
    return false;
  }
  advance(5);
  skip_ws();
  std::vector<Value> subject;
  GCRoot subject_root(vm.heap, &subject);
  if (!parse_expression(vm, subject, false) || subject.empty()) {
    if (!failure) {
      fail("match: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  skip_ws();
  if (at_end() || peek() != '{') {
    fail("match: expected '{'");
    restore_state(saved);
    return false;
  }
  const std::size_t block_start = position;
  advance(1);
  skip_ws();
  std::vector<Value> branches;
  GCRoot branches_root(vm.heap, &branches);
  std::vector<Value> trailing;
  GCRoot trailing_root(vm.heap, &trailing);
  branches.push_back(subject.front());
  while (!at_end() && peek() != '}') {
    Value pattern = Value::nil();
    GCRoot pattern_root(vm.heap, pattern);
    std::vector<SymbolId> binders;
    std::vector<Value> pattern_warnings;
    GCRoot pattern_warnings_root(vm.heap, &pattern_warnings);
    if (!parse_bind_pattern(vm, pattern, binders, pattern_warnings)) {
      if (!failure) {
        fail("match: expected a pattern");
      }
      restore_state(saved);
      return false;
    }
    for (std::size_t i = 0; i < binders.size(); ++i) {
      for (std::size_t j = i + 1; j < binders.size(); ++j) {
        if (binders[i] == binders[j]) {
          fail("match: duplicate binding name");
          restore_state(saved);
          return false;
        }
      }
    }
    pattern_root.set(pattern);
    skip_ws();
    if (!remaining().starts_with("->")) {
      fail("match: expected '->'");
      restore_state(saved);
      return false;
    }
    advance(2);
    skip_ws();
    std::vector<Value> statements;
    GCRoot statements_root(vm.heap, &statements);
    bool raw = false;
    if (!parse_body(vm, statements, false, raw)) {
      restore_state(saved);
      return false;
    }
    const SourceLocation body_location = make_location(block_start, position);
    const Value body = make_ctor(
        vm, "block", std::span<const Value>(statements.data(), statements.size()), body_location);
    branches.push_back(pattern);
    branches.push_back(body);
    trailing.insert(trailing.end(), pattern_warnings.begin(), pattern_warnings.end());
    skip_ws();
    if (at_end()) {
      fail("match: expected '}'");
      restore_state(saved);
      return false;
    }
    if (peek() == ',') {
      advance(1);
      skip_ws();
      continue;
    }
    if (peek() != '}') {
      fail("match: expected ',' or '}'");
      restore_state(saved);
      return false;
    }
  }
  if (at_end()) {
    fail("match: expected '}'");
    restore_state(saved);
    return false;
  }
  advance(1);
  const SourceLocation location = make_location(saved.position, position);
  const Value match =
      make_ctor(vm, "match", std::span<const Value>(branches.data(), branches.size()), location);
  emissions.push_back(match);
  emissions.insert(emissions.end(), subject.begin() + 1, subject.end());
  emissions.insert(emissions.end(), trailing.begin(), trailing.end());
  return true;
}

bool Reader::parse_bind_pattern(VM& vm, Value& pattern, std::vector<SymbolId>& binders,
                                std::vector<Value>& warnings) {
  if (at_end()) {
    return false;
  }
  const std::size_t start = position;
  auto keyword = [&](std::string_view word) {
    if (!remaining().starts_with(word)) {
      return false;
    }
    const std::size_t end = position + word.size();
    return end >= source.size() || !is_name_continue(source[end]);
  };
  if (keyword("true")) {
    advance(4);
    pattern = Value::from_bool(true, make_location(start, position));
    return true;
  }
  if (keyword("false")) {
    advance(5);
    pattern = Value::from_bool(false, make_location(start, position));
    return true;
  }
  if (keyword("nil")) {
    advance(3);
    pattern = Value::nil(make_location(start, position));
    return true;
  }
  const char c = peek();
  if (c == '"') {
    std::vector<Value> values;
    GCRoot values_root(vm.heap, &values);
    if (!parse_string_value(vm, values) || values.empty()) {
      return false;
    }
    pattern = values.front();
    return true;
  }
  if (c == '+' || c == '-' || is_digit(c)) {
    std::vector<Value> values;
    GCRoot values_root(vm.heap, &values);
    if (!parse_number(vm, values) || values.empty()) {
      return false;
    }
    pattern = values.front();
    warnings.insert(warnings.end(), values.begin() + 1, values.end());
    return true;
  }
  auto name = parse_name();
  if (!name) {
    return false;
  }
  const std::size_t name_end = position;
  if (!at_end() && peek() == '(') {
    advance(1);
    skip_ws();
    std::vector<Value> fields;
    GCRoot fields_root(vm.heap, &fields);
    auto parse_rest = [&]() -> bool {
      const std::size_t rest_start = position;
      advance(2);
      skip_ws();
      std::vector<Value> parts;
      GCRoot parts_root(vm.heap, &parts);
      if (!at_end() && peek() != ')') {
        auto rest_name = parse_name();
        if (!rest_name) {
          fail("match: expected a rest binding name");
          return false;
        }
        const SymbolId symbol = vm.intern(*rest_name);
        binders.push_back(symbol);
        parts.push_back(Value::from_symbol(symbol, make_location(rest_start, position)));
      }
      const Value any = make_ctor(vm, "any", parts, make_location(rest_start, position));
      fields.push_back(any);
      skip_ws();
      if (at_end() || peek() != ')') {
        fail("match: expected ')'");
        return false;
      }
      advance(1);
      return true;
    };
    if (remaining().starts_with("..")) {
      if (!parse_rest()) {
        return false;
      }
    } else if (!at_end() && peek() == ')') {
      advance(1);
    } else {
      while (true) {
        Value field = Value::nil();
        GCRoot field_root(vm.heap, field);
        if (!parse_bind_pattern(vm, field, binders, warnings)) {
          fail("match: expected a pattern");
          return false;
        }
        field_root.set(field);
        fields.push_back(field);
        skip_ws();
        if (at_end()) {
          fail("match: expected ')'");
          return false;
        }
        if (peek() == ',') {
          advance(1);
          skip_ws();
          if (remaining().starts_with("..")) {
            if (!parse_rest()) {
              return false;
            }
            break;
          }
          continue;
        }
        if (peek() == ')') {
          advance(1);
          break;
        }
        fail("match: expected ',' or ')'");
        return false;
      }
    }
    pattern = make_ctor(vm, *name, std::span<const Value>(fields.data(), fields.size()),
                        make_location(start, position));
    return true;
  }
  if (*name == "_") {
    pattern = make_ctor(vm, "any", {}, make_location(start, name_end));
    return true;
  }
  const SymbolId symbol = vm.intern(*name);
  binders.push_back(symbol);
  pattern = Value::from_symbol(symbol, make_location(start, name_end));
  return true;
}

bool Reader::parse_expression(VM& vm, std::vector<Value>& emissions, bool allow_trailing_body) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  if (at_end()) {
    return false;
  }
  std::vector<Value> parsed;
  GCRoot parsed_root(vm.heap, &parsed);
  if (!parse_expression_impl(vm, parsed, allow_trailing_body, 0, true) || parsed.empty()) {
    restore_state(saved);
    return false;
  }
  emissions.push_back(parsed.front());
  emissions.insert(emissions.end(), parsed.begin() + 1, parsed.end());
  return true;
}

bool Reader::parse_expression_impl(VM& vm, std::vector<Value>& parsed, bool allow_trailing_body,
                                   int min_precedence, bool stop_at_closing) {
  GCRoot parsed_root(vm.heap, &parsed);
  if (at_end()) {
    return false;
  }
  const std::size_t start = position;
  if (peek() == '!') {
    advance(1);
    skip_ws();
    std::vector<Value> operand;
    GCRoot operand_root(vm.heap, &operand);
    if (!parse_expression_impl(vm, operand, allow_trailing_body, 7, stop_at_closing) ||
        operand.empty()) {
      if (!failure) {
        fail("not: expected an expression");
      }
      return false;
    }
    const std::array<Value, 1> fields{operand.front()};
    parsed.push_back(make_ctor(vm, "not", fields, make_location(start, position)));
    parsed.insert(parsed.end(), operand.begin() + 1, operand.end());
  } else if (!parse_primary_expression(vm, parsed, allow_trailing_body) || parsed.empty()) {
    return false;
  }
  while (true) {
    if (stop_at_closing && wrap_closing && remaining().starts_with(*wrap_closing)) {
      break;
    }
    const State before_infix = save_state();
    bool postfix = false;
    skip_ws();
    if (!at_end() && peek() == '.' &&
        !(position + 1 < source.size() && source[position + 1] == '.')) {
      advance(1);
      skip_ws();
      auto member = parse_name();
      if (member) {
        const Value key = Value::from_symbol(vm.intern(*member));
        const std::array<Value, 2> fields{parsed.front(), key};
        parsed.front() = make_ctor(vm, "at", fields, make_location(start, position));
        postfix = true;
      } else {
        restore_state(before_infix);
      }
    } else if (!at_end() && peek() == '[') {
      advance(1);
      skip_ws();
      std::vector<Value> index;
      GCRoot index_root(vm.heap, &index);
      if (!parse_expression_impl(vm, index, true, 0, false) || index.empty()) {
        if (!failure) {
          fail("index: expected an expression");
        }
        return false;
      }
      skip_ws();
      if (at_end() || peek() != ']') {
        fail("index: expected ']'");
        return false;
      }
      advance(1);
      const std::array<Value, 2> fields{parsed.front(), index.front()};
      parsed.front() = make_ctor(vm, "at", fields, make_location(start, position));
      parsed.insert(parsed.end(), index.begin() + 1, index.end());
      postfix = true;
    } else {
      restore_state(before_infix);
    }
    if (postfix) {
      continue;
    }
    const State before_operator = save_state();
    if (stop_at_closing && wrap_closing) {
      const State check = save_state();
      skip_ws();
      if (remaining().starts_with(*wrap_closing)) {
        restore_state(check);
        break;
      }
      restore_state(check);
    }
    bool found = false;
    int left_binding = 0;
    std::string_view operation;
    if (!at_end() && (peek() == ' ' || peek() == '\t')) {
      skip_ws();
      auto match_word = [&](std::string_view word, int precedence, std::string_view constructor) {
        if (!remaining().starts_with(word)) {
          return false;
        }
        const std::size_t end = position + word.size();
        if (end >= source.size() || (source[end] != ' ' && source[end] != '\t')) {
          return false;
        }
        advance(word.size());
        skip_ws();
        left_binding = precedence;
        operation = constructor;
        return true;
      };
      if (match_word("or", 1, "or") || match_word("and", 2, "and")) {
        found = true;
      } else {
        restore_state(before_operator);
      }
    }
    if (!found) {
      const State symbol_start = save_state();
      skip_ws();
      auto match_symbol = [&](std::string_view token, int precedence,
                              std::string_view constructor) {
        if (!remaining().starts_with(token)) {
          return false;
        }
        advance(token.size());
        skip_ws();
        left_binding = precedence;
        operation = constructor;
        return true;
      };
      if (match_symbol("<=", 4, "less_eq") || match_symbol(">=", 4, "greater_eq") ||
          match_symbol("==", 3, "eq") || match_symbol("!=", 3, "neq") ||
          match_symbol("<", 4, "less") || match_symbol(">", 4, "greater") ||
          match_symbol("+", 5, "add") || match_symbol("-", 5, "sub") ||
          match_symbol("*", 6, "mult") || match_symbol("/", 6, "div")) {
        found = true;
      } else {
        restore_state(symbol_start);
      }
    }
    if (!found) {
      break;
    }
    if (left_binding < min_precedence) {
      restore_state(before_operator);
      break;
    }
    std::vector<Value> right;
    GCRoot right_root(vm.heap, &right);
    if (!parse_expression_impl(vm, right, allow_trailing_body, left_binding + 1, stop_at_closing) ||
        right.empty()) {
      if (!failure) {
        fail("operator: expected an expression");
      }
      return false;
    }
    const std::array<Value, 2> fields{parsed.front(), right.front()};
    parsed.front() = make_ctor(vm, operation, fields, make_location(start, position));
    parsed.insert(parsed.end(), right.begin() + 1, right.end());
  }
  return true;
}

bool Reader::parse_primary_expression(VM& vm, std::vector<Value>& parsed,
                                      bool allow_trailing_body) {
  GCRoot parsed_root(vm.heap, &parsed);
  if (at_end()) {
    return false;
  }
  const State saved = save_state();
  if (parse_match_expression(vm, parsed)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  const std::size_t start = position;
  const char c = peek();
  if (c == '{') {
    advance(1);
    skip_ws();
    std::vector<Value> statement;
    GCRoot statement_root(vm.heap, &statement);
    {
      DepthGuard depth_guard(body_depth);
      if (!parse_statement(vm, statement) || statement.empty()) {
        if (!failure) {
          fail("block: expected a statement");
        }
        restore_state(saved);
        return false;
      }
    }
    skip_ws();
    if (at_end() || peek() != '}') {
      fail("block: expected '}'");
      restore_state(saved);
      return false;
    }
    advance(1);
    statement.front().source = make_location(start, position);
    parsed.insert(parsed.end(), statement.begin(), statement.end());
    return true;
  }
  if (c == '(') {
    advance(1);
    skip_ws();
    std::vector<Value> inner;
    GCRoot inner_root(vm.heap, &inner);
    if (!parse_expression_impl(vm, inner, allow_trailing_body, 0, false) || inner.empty()) {
      if (!failure) {
        fail("group: expected an expression");
      }
      restore_state(saved);
      return false;
    }
    skip_ws();
    if (at_end() || peek() != ')') {
      fail("group: expected ')'");
      restore_state(saved);
      return false;
    }
    advance(1);
    Value grouped = inner.front();
    grouped.source = make_location(start, position);
    parsed.push_back(grouped);
    parsed.insert(parsed.end(), inner.begin() + 1, inner.end());
    return true;
  }
  if (c == '"') {
    if (!parse_string_value(vm, parsed)) {
      fail("string: invalid literal");
      restore_state(saved);
      return false;
    }
    return true;
  }
  if (c == '+' || c == '-' || is_digit(c)) {
    if (!parse_number(vm, parsed)) {
      fail("number: invalid literal");
      restore_state(saved);
      return false;
    }
    return true;
  }
  auto name = parse_name();
  if (!name) {
    restore_state(saved);
    return false;
  }
  const std::size_t name_end = position;
  std::vector<Value> args;
  std::vector<Value> warnings;
  GCRoot args_root(vm.heap, &args);
  GCRoot warnings_root(vm.heap, &warnings);
  bool has_parens = false;
  if (!at_end() && peek() == '(') {
    has_parens = true;
    advance(1);
    skip_ws();
    if (!at_end() && peek() == ')') {
      advance(1);
    } else {
      while (true) {
        std::vector<Value> argument;
        GCRoot argument_root(vm.heap, &argument);
        if (!parse_expression_impl(vm, argument, true, 0, false) || argument.empty()) {
          if (!failure) {
            fail("call: expected an argument");
          }
          restore_state(saved);
          return false;
        }
        args.push_back(std::move(argument.front()));
        warnings.insert(warnings.end(), argument.begin() + 1, argument.end());
        skip_ws();
        if (at_end()) {
          fail("call: expected ')'");
          restore_state(saved);
          return false;
        }
        if (peek() == ',') {
          advance(1);
          skip_ws();
          continue;
        }
        if (peek() == ')') {
          advance(1);
          break;
        }
        fail("call: expected ',' or ')'");
        restore_state(saved);
        return false;
      }
    }
  }
  const State before_body = save_state();
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  bool has_body = false;
  if (allow_trailing_body && !at_end() && peek() == '{') {
    has_body = true;
    std::vector<Value> statements;
    GCRoot statements_root(vm.heap, &statements);
    bool raw = false;
    if (!parse_body(vm, statements, false, raw)) {
      restore_state(saved);
      return false;
    }
    if (!statements.empty()) {
      args.push_back(make_ctor(vm, "block",
                               std::span<const Value>(statements.data(), statements.size()),
                               make_location(start, position)));
    }
  } else {
    restore_state(before_body);
  }
  if (!has_parens && !has_body) {
    parsed.push_back(Value::from_symbol(vm.intern(*name), make_location(start, name_end)));
    return true;
  }
  parsed.push_back(make_ctor(vm, *name, std::span<const Value>(args.data(), args.size()),
                             make_location(start, position)));
  parsed.insert(parsed.end(), warnings.begin(), warnings.end());
  return true;
}

bool Reader::parse_number(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  if (at_end()) {
    return false;
  }
  const std::size_t start = position;
  if (peek() == '+' || peek() == '-') {
    if (position + 1 >= source.size() || !is_digit(source[position + 1])) {
      restore_state(saved);
      return false;
    }
    advance(1);
  }
  if (at_end() || !is_digit(peek())) {
    restore_state(saved);
    return false;
  }
  while (!at_end() && is_digit(peek())) {
    advance(1);
  }
  bool is_float = false;
  if (!at_end() && peek() == '.' && position + 1 < source.size() &&
      is_digit(source[position + 1])) {
    is_float = true;
    advance(1);
    while (!at_end() && is_digit(peek())) {
      advance(1);
    }
  }
  const SourceLocation location = make_location(start, position);
  std::string_view text(source.data() + start, position - start);
  if (text.front() == '+') {
    text.remove_prefix(1);
  }
  if (is_float) {
    double value = 0.0;
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), value, std::chars_format::general);
    bool overflow = false;
    if (result.ec == std::errc::result_out_of_range) {
      const std::string temp(text);
      value = std::strtod(temp.c_str(), nullptr);
      overflow = !std::isfinite(value);
    }
    emissions.push_back(Value::from_float(value, location));
    if (overflow) {
      push_warning(vm, emissions, "float overflow", location);
    }
    return true;
  }
  std::int64_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  bool overflow = false;
  if (result.ec == std::errc::result_out_of_range) {
    const bool negative = !text.empty() && text.front() == '-';
    value = negative ? std::numeric_limits<std::int64_t>::min()
                     : std::numeric_limits<std::int64_t>::max();
    overflow = true;
  }
  emissions.push_back(Value::from_int(value, location));
  if (overflow) {
    push_warning(vm, emissions, "integer overflow", location);
  }
  return true;
}

bool Reader::parse_string_value(VM& vm, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  const State saved = save_state();
  if (at_end() || peek() != '"') {
    return false;
  }
  const std::size_t start = position;
  advance(1);
  std::string value;
  while (!at_end()) {
    const char c = peek();
    if (c == '"') {
      if (position + 1 < source.size() && source[position + 1] == '"') {
        value.push_back('"');
        advance(2);
        continue;
      }
      advance(1);
      emissions.push_back(
          Value::from_string(vm.heap.allocate_string(value), make_location(start, position)));
      return true;
    }
    if (c == '\\') {
      advance(1);
      if (at_end()) {
        restore_state(saved);
        return false;
      }
      const char escape = peek();
      if (escape == 'r') {
        value.push_back('\r');
        advance(1);
      } else if (escape == 'n') {
        value.push_back('\n');
        advance(1);
      } else if (escape == 't') {
        value.push_back('\t');
        advance(1);
      } else if (escape == '"') {
        value.push_back('"');
        advance(1);
      } else if (escape == '\\') {
        value.push_back('\\');
        advance(1);
      } else if (escape == 'u') {
        advance(1);
        if (!parse_unicode_escape(value)) {
          restore_state(saved);
          return false;
        }
      } else {
        restore_state(saved);
        return false;
      }
      continue;
    }
    value.push_back(c);
    advance(1);
  }
  restore_state(saved);
  return false;
}

bool Reader::parse_unicode_escape(std::string& out) {
  if (at_end() || peek() != '(') {
    return false;
  }
  advance(1);
  std::uint32_t codepoint = 0;
  std::size_t digit_count = 0;
  bool overflow = false;
  while (!at_end()) {
    const int digit = hex_value(peek());
    if (digit < 0) {
      break;
    }
    if (!overflow) {
      if (codepoint > (0x10FFFFu - static_cast<std::uint32_t>(digit)) / 16u) {
        overflow = true;
      } else {
        codepoint = codepoint * 16u + static_cast<std::uint32_t>(digit);
      }
    }
    ++digit_count;
    advance(1);
  }
  if (digit_count == 0 || at_end() || peek() != ')') {
    return false;
  }
  advance(1);
  if (overflow || codepoint > 0x10FFFFu || (codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {
    return false;
  }
  append_utf8(out, codepoint);
  return true;
}

std::optional<std::string> Reader::parse_name() {
  const State saved = save_state();
  if (at_end()) {
    return std::nullopt;
  }
  if (peek() == '`') {
    advance(1);
    std::string name;
    while (!at_end() && peek() != '`') {
      if (peek() == '\n' || peek() == '\r') {
        restore_state(saved);
        return std::nullopt;
      }
      name.push_back(peek());
      advance(1);
    }
    if (at_end()) {
      restore_state(saved);
      return std::nullopt;
    }
    advance(1);
    return name;
  }
  if (!is_name_start(peek())) {
    restore_state(saved);
    return std::nullopt;
  }
  std::string name;
  name.push_back(peek());
  advance(1);
  while (!at_end() && is_name_continue(peek())) {
    name.push_back(peek());
    advance(1);
  }
  return name;
}

Value Reader::make_ctor(VM& vm, std::string_view name, std::span<const Value> fields,
                        SourceLocation location) {
  const SymbolId symbol = vm.intern(name);
  return vm.make_object(symbol, fields, location);
}

SourceLocation Reader::make_location(std::size_t start, std::size_t end) const {
  SourceLocation location;
  location.source_id = 0;
  if (start > std::numeric_limits<std::uint32_t>::max()) {
    location.start = std::numeric_limits<std::uint32_t>::max();
  } else {
    location.start = static_cast<std::uint32_t>(start);
  }
  const std::size_t length = end > start ? end - start : 0;
  if (length > std::numeric_limits<std::uint16_t>::max()) {
    location.offset = std::numeric_limits<std::uint16_t>::max();
  } else {
    location.offset = static_cast<std::uint16_t>(length);
  }
  return location;
}

SourceLocation Reader::current_location() const {
  if (!active_escape_start) {
    return {};
  }
  return make_location(*active_escape_start, position);
}

void Reader::fail_handler() { handler_failed_flag = true; }

bool Reader::handler_failed() const { return handler_failed_flag; }

void Reader::push_warning(VM& vm, std::vector<Value>& emissions, std::string_view message,
                          SourceLocation location) {
  GCRoot emissions_root(vm.heap, &emissions);
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const std::array<Value, 1> fields{message_value};
  emissions.push_back(make_ctor(vm, "warn", fields, location));
}

void Reader::read_line_contents(VM& vm, std::vector<Value>& emissions,
                                std::vector<Value>& warnings) {
  GCRoot emissions_root(vm.heap, &emissions);
  GCRoot warnings_root(vm.heap, &warnings);
  std::string plain;
  std::optional<std::size_t> plain_start;
  while (!at_end() && !was_interrupted) {
    if (peek() == '\n' || peek() == '\r') {
      break;
    }
    if (peek() == '\\') {
      flush_plain(vm, plain, plain_start, emissions, position);
      handle_backslash(vm, emissions, warnings);
      continue;
    }
    if (try_wrap_escape(vm, plain, plain_start, emissions, warnings)) {
      continue;
    }
    if (try_reading_escape(vm, plain, plain_start, emissions, warnings)) {
      continue;
    }
    const std::size_t char_position = position;
    const char c = peek();
    advance(1);
    append_plain(plain, plain_start, c, char_position);
  }
  if (!was_interrupted) {
    flush_plain(vm, plain, plain_start, emissions, position);
  }
}

}
