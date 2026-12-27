#include <hazar/hash_reader.hpp>

#include <hazar/read_context.hpp>
#include <hazar/vm.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace hazar {
namespace hash_reader {
namespace {

struct LineInfo {
  std::size_t start = 0;
  std::size_t content_end = 0;
  std::size_t end = 0;
};

LineInfo line_at(std::string_view source, std::size_t offset) {
  LineInfo line;
  line.start = offset;
  std::size_t cursor = offset;
  while (cursor < source.size() && source[cursor] != '\n' && source[cursor] != '\r') {
    ++cursor;
  }
  line.content_end = cursor;
  if (cursor < source.size()) {
    if (source[cursor] == '\r' && cursor + 1 < source.size() && source[cursor + 1] == '\n') {
      line.end = cursor + 2;
    } else {
      line.end = cursor + 1;
    }
  } else {
    line.end = cursor;
  }
  return line;
}

std::string_view leading_whitespace(std::string_view source, const LineInfo& line) {
  std::size_t cursor = line.start;
  while (cursor < line.content_end && (source[cursor] == ' ' || source[cursor] == '\t')) {
    ++cursor;
  }
  return source.substr(line.start, cursor - line.start);
}

bool extends_prefix(std::string_view base, std::string_view value) {
  if (value.size() <= base.size()) {
    return false;
  }
  return value.substr(0, base.size()) == base;
}

bool enter_hash_reader(ReadContext& context) {
  while (!context.at_end() && (context.peek() == ' ' || context.peek() == '\t')) {
    context.advance(1);
  }
  if (!context.consume_line_ending()) {
    context.fail_handler();
    return false;
  }
  return true;
}

Value make_error(VM& vm, std::string_view message, SourceLocation location) {
  const Value text = Value::from_string(vm.heap.allocate_string(message), location);
  const std::array<Value, 1> fields{text};
  const SymbolId symbol = vm.error_symbol.value_or(vm.intern("error"));
  return vm.make_object(symbol, fields, location);
}

enum class ListKind : std::uint8_t {
  ULIST,
  OLIST,
};

struct Marker {
  ListKind kind = ListKind::ULIST;
  bool plus = false;
  std::size_t marker_end = 0;
  std::size_t digit_start = 0;
  std::size_t digit_end = 0;
};

std::optional<Marker> list_marker(std::string_view source, std::size_t position,
                                  std::size_t content_end) {
  if (position >= content_end) {
    return std::nullopt;
  }
  const char first = source[position];
  if (first == '-') {
    Marker marker;
    marker.kind = ListKind::ULIST;
    marker.marker_end = position + 1;
    return marker;
  }
  if (first == '+') {
    Marker marker;
    marker.kind = ListKind::OLIST;
    marker.plus = true;
    marker.marker_end = position + 1;
    return marker;
  }
  if (first < '0' || first > '9') {
    return std::nullopt;
  }
  std::size_t cursor = position;
  while (cursor < content_end && source[cursor] >= '0' && source[cursor] <= '9') {
    ++cursor;
  }
  if (cursor >= content_end || source[cursor] != '.') {
    return std::nullopt;
  }
  Marker marker;
  marker.kind = ListKind::OLIST;
  marker.digit_start = position;
  marker.digit_end = cursor;
  marker.marker_end = cursor + 1;
  return marker;
}

enum class HashStatus : std::uint8_t {
  OK,
  FAIL,
  ERROR,
};

struct ListOutcome {
  HashStatus status = HashStatus::FAIL;
  Value value = Value::nil();
  SourceLocation error_location;
  std::string error_message;
  std::size_t last_content_end = 0;
};

ListOutcome list_error(ReadContext& context, const LineInfo& line, std::string message) {
  const std::size_t current = context.offset();
  if (line.end > current) {
    context.advance(line.end - current);
  }
  ListOutcome outcome;
  outcome.status = HashStatus::ERROR;
  outcome.error_location = context.location(line.start, line.content_end);
  outcome.error_message = std::move(message);
  outcome.value = Value::nil(outcome.error_location);
  outcome.last_content_end = line.content_end;
  return outcome;
}

ListOutcome parse_list(VM& vm, ReadContext& context, std::string_view source,
                       std::string_view prefix, std::optional<ListKind> required_kind,
                       std::vector<Value>& warnings) {
  ListOutcome failure;
  const std::size_t list_start = context.offset();
  const LineInfo first_line = line_at(source, list_start);
  if (leading_whitespace(source, first_line) != prefix) {
    return failure;
  }
  const auto first_marker =
      list_marker(source, first_line.start + prefix.size(), first_line.content_end);
  if (!first_marker) {
    return failure;
  }
  if (required_kind && first_marker->kind != *required_kind) {
    return failure;
  }
  const ListKind kind = first_marker->kind;
  std::vector<Value> fields;
  GCRoot fields_root(vm.heap, &fields);
  std::optional<std::int64_t> last_count;
  std::size_t last_content_end = first_line.content_end;
  while (!context.at_end()) {
    const LineInfo line = line_at(source, context.offset());
    if (leading_whitespace(source, line) != prefix) {
      break;
    }
    const auto marker = list_marker(source, line.start + prefix.size(), line.content_end);
    if (!marker || marker->kind != kind) {
      break;
    }
    std::optional<std::int64_t> count;
    if (kind == ListKind::OLIST) {
      if (marker->plus) {
        if (last_count && *last_count == std::numeric_limits<std::int64_t>::max()) {
          return list_error(context, line, "list item count out of range");
        }
        count = last_count ? *last_count + 1 : 1;
      } else {
        std::int64_t parsed = 0;
        const char* begin = source.data() + marker->digit_start;
        const char* end = source.data() + marker->digit_end;
        const auto result = std::from_chars(begin, end, parsed);
        if (result.ec != std::errc() || result.ptr != end) {
          return list_error(context, line, "list item count out of range");
        }
        count = parsed;
      }
      last_count = count;
    }
    if (context.offset() < marker->marker_end) {
      context.advance(marker->marker_end - context.offset());
    }
    while (!context.at_end() && context.offset() < line.content_end &&
           (context.peek() == ' ' || context.peek() == '\t')) {
      context.advance(1);
    }
    std::vector<Value> content;
    std::vector<Value> item_warnings;
    GCRoot content_root(vm.heap, &content);
    GCRoot item_warnings_root(vm.heap, &item_warnings);
    context.parse_inline_content(vm, content, item_warnings, {}, false);
    if (line.end > line.content_end) {
      context.consume_line_ending();
    }
    const SourceLocation item_location = context.location(line.start, line.content_end);
    const Value item = vm.make_object(
        vm.intern("text"), std::span<const Value>(content.data(), content.size()), item_location);
    if (kind == ListKind::OLIST) {
      fields.push_back(Value::from_int(*count, context.location(line.start, line.start)));
    }
    fields.push_back(item);
    for (const Value& warning : item_warnings) {
      warnings.push_back(warning);
    }
    last_content_end = line.content_end;
    if (!context.at_end()) {
      const LineInfo next = line_at(source, context.offset());
      const std::string_view next_prefix = leading_whitespace(source, next);
      if (extends_prefix(prefix, next_prefix)) {
        const auto nested_marker =
            list_marker(source, next.start + next_prefix.size(), next.content_end);
        if (nested_marker) {
          ListOutcome nested = parse_list(vm, context, source, next_prefix, std::nullopt, warnings);
          if (nested.status == HashStatus::ERROR) {
            return nested;
          }
          if (nested.status == HashStatus::OK) {
            fields.push_back(nested.value);
            last_content_end = nested.last_content_end;
          }
        }
      }
    }
  }
  ListOutcome outcome;
  outcome.status = HashStatus::OK;
  outcome.last_content_end = last_content_end;
  outcome.value = vm.make_object(vm.intern(kind == ListKind::ULIST ? "ulist" : "olist"), fields,
                                 context.location(list_start, last_content_end));
  return outcome;
}

struct SepCell {
  int adjustment = 0;
  std::size_t start = 0;
  std::size_t end = 0;
};

bool classify_separation_cell(std::string_view source, std::size_t start, std::size_t end,
                              int& adjustment) {
  std::size_t left = start;
  std::size_t right = end;
  while (left < right && (source[left] == ' ' || source[left] == '\t')) {
    ++left;
  }
  while (right > left && (source[right - 1] == ' ' || source[right - 1] == '\t')) {
    --right;
  }
  if (left == right) {
    return false;
  }
  bool leading_colon = false;
  bool trailing_colon = false;
  if (source[left] == ':') {
    leading_colon = true;
    ++left;
  }
  std::size_t hyphens = 0;
  while (left < right && source[left] == '-') {
    ++hyphens;
    ++left;
  }
  if (hyphens < 3) {
    return false;
  }
  if (left < right && source[left] == ':') {
    trailing_colon = true;
    ++left;
  }
  if (left != right) {
    return false;
  }
  adjustment = leading_colon && trailing_colon ? 1 : (trailing_colon ? 2 : 0);
  return true;
}

bool parse_separation_line(std::string_view source, const LineInfo& line, std::string_view base,
                           std::size_t columns, std::vector<SepCell>& cells) {
  cells.clear();
  if (leading_whitespace(source, line) != base) {
    return false;
  }
  std::size_t cursor = line.start + base.size();
  if (cursor >= line.content_end || source[cursor] != '|') {
    return false;
  }
  ++cursor;
  while (true) {
    if (cursor >= line.content_end) {
      return false;
    }
    std::size_t pipe = cursor;
    while (pipe < line.content_end && source[pipe] != '|') {
      ++pipe;
    }
    if (pipe >= line.content_end || source[pipe] != '|') {
      return false;
    }
    SepCell cell;
    cell.start = cursor;
    cell.end = pipe;
    if (!classify_separation_cell(source, cell.start, cell.end, cell.adjustment)) {
      return false;
    }
    cells.push_back(cell);
    cursor = pipe + 1;
    if (cursor == line.content_end) {
      break;
    }
  }
  return cells.size() == columns;
}

struct RowOutcome {
  bool ok = false;
  Value value = Value::nil();
  std::size_t columns = 0;
  std::size_t pipe_start = 0;
  std::vector<Value> warnings;
};

RowOutcome parse_row(VM& vm, ReadContext& context, std::string_view source, std::string_view base) {
  RowOutcome outcome;
  const LineInfo line = line_at(source, context.offset());
  if (line.start != context.offset()) {
    return outcome;
  }
  if (leading_whitespace(source, line) != base) {
    return outcome;
  }
  const std::size_t pipe_start = line.start + base.size();
  if (pipe_start >= line.content_end || source[pipe_start] != '|') {
    return outcome;
  }
  context.advance(pipe_start + 1 - context.offset());
  std::vector<Value> cells;
  std::vector<Value> warnings;
  GCRoot cells_root(vm.heap, &cells);
  GCRoot warnings_root(vm.heap, &warnings);
  while (true) {
    const std::size_t cell_start = context.offset();
    if (cell_start > line.content_end) {
      return outcome;
    }
    std::vector<Value> cell_values;
    std::vector<Value> cell_warnings;
    GCRoot cell_values_root(vm.heap, &cell_values);
    GCRoot cell_warnings_root(vm.heap, &cell_warnings);
    context.parse_inline_content(vm, cell_values, cell_warnings, "|", true);
    const std::size_t cell_end = context.offset();
    if (cell_end > line.content_end) {
      return outcome;
    }
    if (context.at_end() || context.peek() != '|') {
      return outcome;
    }
    const Value cell = vm.make_object(
        vm.intern("text"), std::span<const Value>(cell_values.data(), cell_values.size()),
        context.location(cell_start, cell_end));
    cells.push_back(cell);
    warnings.insert(warnings.end(), cell_warnings.begin(), cell_warnings.end());
    context.advance(1);
    const std::size_t after_pipe = context.offset();
    if (after_pipe > line.content_end) {
      return outcome;
    }
    if (after_pipe == line.content_end) {
      break;
    }
  }
  if (line.end > line.content_end) {
    if (!context.consume_line_ending() || context.offset() != line.end) {
      return outcome;
    }
  } else if (context.offset() != line.content_end) {
    return outcome;
  }
  Array* array = vm.heap.allocate_array(cells.size());
  std::span<Value> slots = array->slots();
  for (std::size_t i = 0; i < cells.size(); ++i) {
    slots[i] = cells[i];
  }
  array->length = cells.size();
  outcome.ok = true;
  outcome.value = Value::from_array(array, context.location(pipe_start, line.content_end));
  outcome.columns = cells.size();
  outcome.pipe_start = pipe_start;
  outcome.warnings = std::move(warnings);
  return outcome;
}

Function make_list_reader_impl() {
  Function function;
  function.lower = 0;
  function.upper = 0;
  function.implementation = [](VM& vm, std::span<Value>, std::vector<Value>& emissions,
                               SourceLocation) -> Result {
    ReadContext& context = *vm.read_context;
    if (!enter_hash_reader(context)) {
      return Result::normal();
    }
    const std::string_view source = context.source_text();
    const std::string_view base = context.indentation();
    std::vector<Value> warnings;
    GCRoot warnings_root(vm.heap, &warnings);
    ListOutcome outcome = parse_list(vm, context, source, base, std::nullopt, warnings);
    if (outcome.status == HashStatus::FAIL) {
      context.fail_handler();
      return Result::normal();
    }
    if (outcome.status == HashStatus::ERROR) {
      emissions.push_back(make_error(vm, outcome.error_message, outcome.error_location));
      return Result::normal();
    }
    outcome.value.source = context.current_location();
    emissions.push_back(outcome.value);
    for (const Value& warning : warnings) {
      emissions.push_back(warning);
    }
    return Result::normal();
  };
  return function;
}

Function make_table_reader_impl() {
  Function function;
  function.lower = 0;
  function.upper = 0;
  function.implementation = [](VM& vm, std::span<Value>, std::vector<Value>& emissions,
                               SourceLocation) -> Result {
    ReadContext& context = *vm.read_context;
    if (!enter_hash_reader(context)) {
      return Result::normal();
    }
    const std::string_view source = context.source_text();
    const std::string_view base = context.indentation();
    std::vector<Value> warnings;
    GCRoot warnings_root(vm.heap, &warnings);
    std::vector<Value> parsed_rows;
    GCRoot rows_root(vm.heap, &parsed_rows);
    ReadCheckpoint first_checkpoint = context.checkpoint();
    RowOutcome first = parse_row(vm, context, source, base);
    if (!first.ok) {
      context.restore_checkpoint(first_checkpoint);
      context.fail_handler();
      return Result::normal();
    }
    for (const Value& warning : first.warnings) {
      warnings.push_back(warning);
    }
    const std::size_t columns = first.columns;
    const std::size_t first_pipe_start = first.pipe_start;
    parsed_rows.push_back(first.value);
    context.commit_checkpoint(first_checkpoint);
    bool has_separation = false;
    Value adjustments = Value::nil();
    GCRoot adjustments_root(vm.heap, &adjustments);
    if (!context.at_end()) {
      const LineInfo next = line_at(source, context.offset());
      std::vector<SepCell> cells;
      if (parse_separation_line(source, next, base, columns, cells)) {
        const SourceLocation separation_location =
            context.location(next.start + base.size(), next.content_end);
        std::vector<Value> symbols;
        GCRoot symbols_root(vm.heap, &symbols);
        for (const SepCell& cell : cells) {
          const char* name = cell.adjustment == 1   ? "center"
                             : cell.adjustment == 2 ? "right"
                                                    : "left";
          symbols.push_back(Value::from_string(vm.heap.allocate_string(name),
                                               context.location(cell.start, cell.end)));
        }
        Array* array = vm.heap.allocate_array(symbols.size());
        std::span<Value> slots = array->slots();
        for (std::size_t i = 0; i < symbols.size(); ++i) {
          slots[i] = symbols[i];
        }
        array->length = symbols.size();
        adjustments = Value::from_array(array, separation_location);
        context.advance(next.end - context.offset());
        has_separation = true;
      }
    }
    while (!context.at_end()) {
      ReadCheckpoint checkpoint = context.checkpoint();
      RowOutcome row = parse_row(vm, context, source, base);
      if (!row.ok || row.columns != columns) {
        context.restore_checkpoint(checkpoint);
        break;
      }
      for (const Value& warning : row.warnings) {
        warnings.push_back(warning);
      }
      parsed_rows.push_back(row.value);
      context.commit_checkpoint(checkpoint);
    }
    const SourceLocation zero_location = context.location(first_pipe_start, first_pipe_start);
    std::vector<Value> fields;
    GCRoot fields_root(vm.heap, &fields);
    fields.push_back(Value::from_int(static_cast<std::int64_t>(columns), zero_location));
    if (has_separation) {
      fields.push_back(parsed_rows.front());
      fields.push_back(adjustments);
      for (std::size_t i = 1; i < parsed_rows.size(); ++i) {
        fields.push_back(parsed_rows[i]);
      }
    } else {
      fields.push_back(Value::nil(zero_location));
      fields.push_back(Value::nil(zero_location));
      for (const Value& row : parsed_rows) {
        fields.push_back(row);
      }
    }
    Value table = vm.make_object(vm.intern("table"), fields, context.current_location());
    emissions.push_back(table);
    for (const Value& warning : warnings) {
      emissions.push_back(warning);
    }
    return Result::normal();
  };
  return function;
}

}

Function make_list_reader() { return make_list_reader_impl(); }

Function make_table_reader() { return make_table_reader_impl(); }

}
}
