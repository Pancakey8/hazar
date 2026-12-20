#include <hazar/reader.hpp>

#include <hazar/vm.hpp>

#include <array>
#include <charconv>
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

void write_escaped_string(std::string_view value, std::ostream& out) {
  out.put('"');
  for (const char raw : value) {
    const auto c = static_cast<unsigned char>(raw);
    switch (c) {
    case '\\':
      out << "\\\\";
      break;
    case '"':
      out << "\\\"";
      break;
    case '\n':
      out << "\\n";
      break;
    case '\r':
      out << "\\r";
      break;
    case '\t':
      out << "\\t";
      break;
    default:
      if (c < 0x20 || c == 0x7F) {
        char buffer[8];
        const auto result =
            std::to_chars(buffer, buffer + sizeof(buffer), static_cast<std::uint32_t>(c), 16);
        out << "\\u(";
        out.write(buffer, static_cast<std::streamsize>(result.ptr - buffer));
        out.put(')');
      } else {
        out.put(static_cast<char>(c));
      }
      break;
    }
  }
  out.put('"');
}

void write_float(double value, std::ostream& out) {
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  if (result.ec != std::errc()) {
    out << value;
    return;
  }
  const std::string_view text(buffer, static_cast<std::size_t>(result.ptr - buffer));
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  if (text.find_first_of(".eEnNiI") == std::string_view::npos) {
    out << ".0";
  }
}

void write_location(SourceLocation location, std::string_view source, std::ostream& out) {
  std::size_t start = location.start;
  if (start > source.size()) {
    start = source.size();
  }
  std::size_t length = location.offset;
  if (length > source.size() - start) {
    length = source.size() - start;
  }
  const std::uint64_t end = static_cast<std::uint64_t>(location.start) + location.offset;
  out << " \x1b[2m[" << location.source_id << ':' << location.start << ".." << end << ' ';
  write_escaped_string(std::string_view(source).substr(start, length), out);
  out << "]\x1b[0m";
}

void write_value(const Value& value, const std::unordered_map<std::uint32_t, std::string>& names,
                 std::ostream& out, bool show_locations, std::string_view source) {
  switch (value.type) {
  case ValueType::NIL:
    out << "\\nil";
    break;
  case ValueType::BOOL:
    out << (value.boolean ? "\\true" : "\\false");
    break;
  case ValueType::INT:
    out << value.integer;
    break;
  case ValueType::FLOAT:
    write_float(value.floating, out);
    break;
  case ValueType::STRING:
    if (value.string == nullptr) {
      out << "\"\"";
    } else {
      write_escaped_string(value.string->view(), out);
    }
    break;
  case ValueType::OBJECT:
    if (value.object == nullptr) {
      out << "\\<null>";
      break;
    }
    out.put('\\');
    if (const auto it = names.find(value.object->ctor_type); it != names.end()) {
      out << it->second;
    } else {
      out << "<unknown:" << value.object->ctor_type << '>';
    }
    out.put('(');
    {
      bool first = true;
      for (const Value& field : value.object->fields()) {
        if (!first) {
          out << ", ";
        }
        first = false;
        write_value(field, names, out, show_locations, source);
      }
    }
    out.put(')');
    break;
  }
  if (show_locations) {
    write_location(value.source, source, out);
  }
}

}

Reader::Reader(std::string input) : source(std::move(input)) {}

void Reader::read(VM& vm, std::vector<Value>& emissions) {
  was_interrupted = false;
  handler_failed_flag = false;
  active_escape_start.reset();
  read_document(vm, emissions);
}

const CtorTable& Reader::ctors() const { return ctor_table; }

bool Reader::interrupted() const { return was_interrupted; }

void Reader::pretty_print(const std::vector<Value>& values, std::ostream& out,
                          bool show_locations) const {
  std::unordered_map<std::uint32_t, std::string> names;
  for (const auto& [name, kind] : ctor_table) {
    names.emplace(kind, name);
  }
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      out.put('\n');
    }
    write_value(values[i], names, out, show_locations, source);
  }
  if (!values.empty()) {
    out.put('\n');
  }
}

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

void Reader::read_document(VM& vm, std::vector<Value>& emissions) {
  std::string plain;
  std::optional<std::size_t> plain_start;
  while (!at_end() && !was_interrupted) {
    if (beginning_of_line && marker_length().has_value()) {
      flush_plain(vm, plain, plain_start, emissions, position);
      read_statement_block(vm, emissions);
      continue;
    }
    if (peek() == '\\') {
      flush_plain(vm, plain, plain_start, emissions, position);
      handle_backslash(vm, plain, plain_start, emissions);
      continue;
    }
    if (try_wrap_escape(vm, plain, plain_start, emissions)) {
      continue;
    }
    if (try_reading_escape(vm, plain, plain_start, emissions)) {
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

void Reader::read_statement_block(VM& vm, std::vector<Value>& emissions) {
  const auto opening = marker_length();
  if (!opening) {
    return;
  }
  advance(*opening);
  while (!at_end() && !was_interrupted) {
    if (beginning_of_line) {
      if (const auto closing = marker_length()) {
        advance(*closing);
        return;
      }
    }
    if (is_ws(peek())) {
      advance(1);
      continue;
    }
    if (auto statement = parse_statement(vm)) {
      emissions.push_back(std::move(*statement));
    } else {
      skip_to_line_end();
    }
  }
}

bool Reader::read_wrap_content(VM& vm, std::vector<Value>& emissions, std::string_view closing) {
  std::string plain;
  std::optional<std::size_t> plain_start;
  const std::size_t content_start = position;
  while (!at_end() && !was_interrupted) {
    if (starts_with(closing)) {
      if (position == content_start) {
        return false;
      }
      flush_plain(vm, plain, plain_start, emissions, position);
      advance(closing.size());
      return true;
    }
    if (peek() == '\n' || peek() == '\r') {
      return false;
    }
    if (peek() == '\\') {
      flush_plain(vm, plain, plain_start, emissions, position);
      handle_backslash(vm, plain, plain_start, emissions);
      continue;
    }
    if (try_wrap_escape(vm, plain, plain_start, emissions)) {
      continue;
    }
    if (try_reading_escape(vm, plain, plain_start, emissions)) {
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
                             std::vector<Value>& emissions) {
  const auto match = vm.wrap_escapes.match_longest(remaining());
  if (!match) {
    return false;
  }
  const std::size_t match_start = position;
  const std::string closing(source.data() + position, match->length);
  advance(match->length);
  const State after_open = save_state();
  std::vector<Value> content;
  if (read_wrap_content(vm, content, closing)) {
    flush_plain(vm, plain, plain_start, emissions, match_start);
    const std::size_t previous_start = active_escape_start.value_or(0);
    const bool had_active = active_escape_start.has_value();
    active_escape_start = match_start;
    std::vector<Value> emitted;
    const bool interrupt = match->value.invoke(vm, std::span<Value>(content), emitted);
    if (had_active) {
      active_escape_start = previous_start;
    } else {
      active_escape_start.reset();
    }
    emissions.insert(emissions.end(), emitted.begin(), emitted.end());
    if (interrupt) {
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
                                std::vector<Value>& emissions) {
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
  std::vector<Value> emitted;
  const bool interrupt = match->value.handler.invoke(vm, std::span<Value>{}, emitted);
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
  emissions.insert(emissions.end(), emitted.begin(), emitted.end());
  if (interrupt) {
    was_interrupted = true;
  }
  return true;
}

void Reader::handle_backslash(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                              std::vector<Value>& emissions) {
  const std::size_t start = position;
  if (position + 1 < source.size() && source[position + 1] == '\\') {
    advance(2);
    const auto location = make_location(start, position);
    emissions.push_back(Value::from_string(vm.heap.allocate_string("\\"), location));
    return;
  }
  const State saved = save_state();
  advance(1);
  if (auto value = parse_expression(vm)) {
    value->source = make_location(start, position);
    emissions.push_back(std::move(*value));
    return;
  }
  restore_state(saved);
  advance(1);
  append_plain(plain, plain_start, '\\', start);
}

void Reader::flush_plain(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                         std::vector<Value>& emissions, std::size_t end) {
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

std::optional<Value> Reader::parse_statement(VM& vm) {
  const State saved = save_state();
  if (auto value = parse_let_statement(vm)) {
    return value;
  }
  restore_state(saved);
  return std::nullopt;
}

std::optional<Value> Reader::parse_let_statement(VM& vm) {
  const State saved = save_state();
  if (!remaining().starts_with("let") || position + 3 >= source.size() ||
      !is_ws(source[position + 3])) {
    return std::nullopt;
  }
  advance(3);
  skip_ws();
  const std::size_t name_start = position;
  auto name = parse_name();
  if (!name) {
    restore_state(saved);
    return std::nullopt;
  }
  const std::size_t name_end = position;
  skip_ws();
  if (at_end() || peek() != '=') {
    restore_state(saved);
    return std::nullopt;
  }
  advance(1);
  skip_ws();
  auto expression = parse_expression(vm);
  if (!expression) {
    restore_state(saved);
    return std::nullopt;
  }
  const SourceLocation location = make_location(saved.position, position);
  const Value name_value =
      Value::from_string(vm.heap.allocate_string(*name), make_location(name_start, name_end));
  const std::array<Value, 2> fields{name_value, *expression};
  return make_ctor(vm, "let", fields, location);
}

std::optional<Value> Reader::parse_expression(VM& vm) {
  const State saved = save_state();
  if (at_end()) {
    return std::nullopt;
  }
  const std::size_t start = position;
  const char c = peek();
  if (c == '{') {
    advance(1);
    skip_ws();
    auto statement = parse_statement(vm);
    if (!statement) {
      restore_state(saved);
      return std::nullopt;
    }
    skip_ws();
    if (at_end() || peek() != '}') {
      restore_state(saved);
      return std::nullopt;
    }
    advance(1);
    statement->source = make_location(start, position);
    return statement;
  }
  if (c == '"') {
    auto value = parse_string_value(vm);
    if (!value) {
      restore_state(saved);
    }
    return value;
  }
  if (c == '+' || c == '-' || is_digit(c)) {
    auto value = parse_number(vm);
    if (!value) {
      restore_state(saved);
    }
    return value;
  }
  auto name = parse_name();
  if (!name) {
    restore_state(saved);
    return std::nullopt;
  }
  const std::size_t name_end = position;
  if (!at_end() && peek() == '(') {
    advance(1);
    skip_ws();
    std::vector<Value> args;
    if (!at_end() && peek() == ')') {
      advance(1);
    } else {
      while (true) {
        auto argument = parse_expression(vm);
        if (!argument) {
          restore_state(saved);
          return std::nullopt;
        }
        args.push_back(std::move(*argument));
        skip_ws();
        if (at_end()) {
          restore_state(saved);
          return std::nullopt;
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
        restore_state(saved);
        return std::nullopt;
      }
    }
    return make_ctor(vm, *name, std::span<const Value>(args.data(), args.size()),
                     make_location(start, position));
  }
  const Value name_value =
      Value::from_string(vm.heap.allocate_string(*name), make_location(start, name_end));
  const std::array<Value, 1> fields{name_value};
  return make_ctor(vm, "var", fields, make_location(start, name_end));
}

std::optional<Value> Reader::parse_number(VM& vm) {
  (void)vm;
  const State saved = save_state();
  if (at_end()) {
    return std::nullopt;
  }
  const std::size_t start = position;
  if (peek() == '+' || peek() == '-') {
    if (position + 1 >= source.size() || !is_digit(source[position + 1])) {
      restore_state(saved);
      return std::nullopt;
    }
    advance(1);
  }
  if (at_end() || !is_digit(peek())) {
    restore_state(saved);
    return std::nullopt;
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
    if (result.ec == std::errc::result_out_of_range) {
      const std::string temp(text);
      value = std::strtod(temp.c_str(), nullptr);
    }
    return Value::from_float(value, location);
  }
  std::int64_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec == std::errc::result_out_of_range) {
    const bool negative = !text.empty() && text.front() == '-';
    value = negative ? std::numeric_limits<std::int64_t>::min()
                     : std::numeric_limits<std::int64_t>::max();
  }
  return Value::from_int(value, location);
}

std::optional<Value> Reader::parse_string_value(VM& vm) {
  const State saved = save_state();
  if (at_end() || peek() != '"') {
    return std::nullopt;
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
      return Value::from_string(vm.heap.allocate_string(value), make_location(start, position));
    }
    if (c == '\\') {
      advance(1);
      if (at_end()) {
        restore_state(saved);
        return std::nullopt;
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
          return std::nullopt;
        }
      } else {
        restore_state(saved);
        return std::nullopt;
      }
      continue;
    }
    value.push_back(c);
    advance(1);
  }
  restore_state(saved);
  return std::nullopt;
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

std::uint32_t Reader::intern_ctor(std::string_view name) {
  const std::string key(name);
  const auto it = ctor_table.find(key);
  if (it != ctor_table.end()) {
    return it->second;
  }
  const std::uint32_t kind = next_ctor_kind;
  ++next_ctor_kind;
  ctor_table.emplace(key, kind);
  return kind;
}

Value Reader::make_ctor(VM& vm, std::string_view name, std::span<const Value> fields,
                        SourceLocation location) {
  const std::uint32_t kind = intern_ctor(name);
  Object* object = vm.heap.allocate_object(kind, static_cast<std::uint32_t>(fields.size()));
  std::span<Value> slots = object->fields();
  for (std::size_t i = 0; i < fields.size(); ++i) {
    slots[i] = fields[i];
  }
  return Value::from_object(object, location);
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

void Reader::read_line_contents(VM& vm, std::vector<Value>& emissions) {
  std::string plain;
  std::optional<std::size_t> plain_start;
  while (!at_end() && !was_interrupted) {
    if (peek() == '\n' || peek() == '\r') {
      break;
    }
    if (peek() == '\\') {
      flush_plain(vm, plain, plain_start, emissions, position);
      handle_backslash(vm, plain, plain_start, emissions);
      continue;
    }
    if (try_wrap_escape(vm, plain, plain_start, emissions)) {
      continue;
    }
    if (try_reading_escape(vm, plain, plain_start, emissions)) {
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
