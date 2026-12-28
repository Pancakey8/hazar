#include <hazar/cst.hpp>

#include <hazar/function.hpp>
#include <hazar/read_context.hpp>
#include <hazar/utf8.hpp>
#include <hazar/vm.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hazar {
namespace cst {
namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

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

struct DraftNode {
  NodeKind kind = NodeKind::DOCUMENT;
  std::size_t start = 0;
  std::size_t end = 0;
  std::size_t operator_start = 0;
  std::size_t operator_end = 0;
  std::string name;
  std::string text;
  std::uint32_t flags = 0;
  std::vector<std::uint32_t> children;
};

struct ValueKey {
  std::uint8_t type = 0;
  std::uint64_t payload = 0;
  std::uint16_t source_id = 0;
  std::uint16_t offset = 0;
  std::uint32_t start = 0;

  bool operator==(const ValueKey& other) const = default;
};

struct ValueKeyHash {
  std::size_t operator()(const ValueKey& key) const {
    std::size_t result = static_cast<std::size_t>(key.type) * 0x9E3779B97F4A7C15ull;
    result ^= static_cast<std::size_t>(key.payload) + 0x9E3779B97F4A7C15ull + (result << 6u) +
              (result >> 2u);
    result ^= static_cast<std::size_t>(key.source_id) + 0x9E3779B97F4A7C15ull + (result << 6u) +
              (result >> 2u);
    result ^= static_cast<std::size_t>(key.offset) + 0x9E3779B97F4A7C15ull + (result << 6u) +
              (result >> 2u);
    result ^= static_cast<std::size_t>(key.start) + 0x9E3779B97F4A7C15ull + (result << 6u) +
              (result >> 2u);
    return result;
  }
};

using ValueMap = std::unordered_map<ValueKey, std::uint32_t, ValueKeyHash>;

ValueKey value_key(const Value& value) {
  ValueKey key;
  key.type = static_cast<std::uint8_t>(value.type);
  key.source_id = value.source.source_id;
  key.offset = value.source.offset;
  key.start = value.source.start;
  switch (value.type) {
  case ValueType::NIL:
    key.payload = 0;
    break;
  case ValueType::BOOL:
    key.payload = value.boolean ? 1 : 0;
    break;
  case ValueType::INT:
    key.payload = static_cast<std::uint64_t>(value.integer);
    break;
  case ValueType::FLOAT:
    key.payload = std::bit_cast<std::uint64_t>(value.floating);
    break;
  case ValueType::STRING:
    key.payload = reinterpret_cast<std::uintptr_t>(value.string);
    break;
  case ValueType::OBJECT:
    key.payload = reinterpret_cast<std::uintptr_t>(value.object);
    break;
  case ValueType::SYMBOL:
    key.payload = value.symbol;
    break;
  case ValueType::CLOSURE:
    key.payload = reinterpret_cast<std::uintptr_t>(value.closure);
    break;
  case ValueType::ARRAY:
    key.payload = reinterpret_cast<std::uintptr_t>(value.array);
    break;
  case ValueType::CHAR:
    key.payload = value.character;
    break;
  }
  return key;
}

struct CursorState {
  std::size_t position = 0;
  bool beginning_of_line = false;
};

struct Failure {
  std::string message;
  std::size_t position = 0;
  bool has_span = false;
  std::size_t span_start = 0;
  std::size_t span_end = 0;
};

struct StatementStart {
  std::size_t start = 0;
  std::size_t end = 0;
  std::vector<std::string> flags;
  std::vector<std::pair<std::size_t, std::size_t>> flag_spans;
};

class Parser;

class CstContext final : public ReadContext {
public:
  explicit CstContext(Parser& value) : parser(value) {}

  bool at_end() const override;
  char peek() const override;
  std::string_view remaining() const override;
  bool starts_with(std::string_view text) const override;
  bool at_beginning_of_line() const override;
  void advance(std::size_t count) override;
  void skip_ws() override;
  void read_line_contents(VM& vm, std::vector<Value>& emissions,
                          std::vector<Value>& warnings) override;
  void parse_inline_content(VM& vm, std::vector<Value>& emissions, std::vector<Value>& warnings,
                            std::string_view stops, bool trim_outer) override;
  bool consume_line_ending() override;
  std::size_t offset() const override;
  SourceLocation location(std::size_t start, std::size_t end) const override;
  std::string_view indentation() const override;
  ReadCheckpoint checkpoint() override;
  void restore_checkpoint(ReadCheckpoint checkpoint) override;
  void commit_checkpoint(ReadCheckpoint checkpoint) override;
  void fail_handler() override;
  SourceLocation current_location() const override;
  std::string_view source_text() const override;

private:
  Parser& parser;
};

class Parser {
public:
  explicit Parser(std::string input) : source(std::move(input)) {}

  Cst parse_document(VM& vm);
  std::string_view source_text() const { return source; }

  bool at_end() const { return position >= source.size(); }
  char peek() const { return position < source.size() ? source[position] : '\0'; }
  std::string_view remaining() const {
    return std::string_view(source).substr(std::min(position, source.size()));
  }
  bool starts_with(std::string_view text) const { return remaining().starts_with(text); }
  bool at_beginning_of_line() const { return beginning_of_line; }
  void advance(std::size_t count);
  void skip_ws();
  CursorState save_state() const { return CursorState{position, beginning_of_line}; }
  void restore_state(CursorState state) {
    position = state.position;
    beginning_of_line = state.beginning_of_line;
  }

  SourceLocation make_location(std::size_t start, std::size_t end) const;
  SourceLocation current_location() const;
  Span make_span(std::size_t start, std::size_t end) const;

  void fail(std::string message);
  void fail_at(std::string message, std::size_t start, std::size_t end);
  bool failed() const { return failure.has_value(); }
  void clear_failure() { failure.reset(); }

  std::uint32_t add_node(NodeKind kind, std::size_t start, std::size_t end,
                         std::string_view name = {}, std::string_view text = {},
                         std::uint32_t flags = 0, std::vector<std::uint32_t> children = {});
  void add_diagnostic(std::size_t start, std::size_t end, DiagnosticSeverity severity,
                      std::string_view message);
  void register_value(const Value& value, std::uint32_t node);
  std::optional<std::uint32_t> lookup_node(const Value& value) const;
  void push_map(ValueMap& map) { value_maps.push_back(&map); }
  void pop_map();
  std::pair<std::size_t, std::size_t> value_span(const Value& value, std::size_t bound_start,
                                                 std::size_t bound_end, std::size_t& cursor) const;

  void fail_handler() { handler_failed = true; }

  std::optional<std::size_t> marker_length() const;
  std::optional<StatementStart> statement_start();
  std::optional<std::string> parse_name();
  bool parse_unicode_escape(std::string& out);

  struct ParsedParameter {
    std::string name;
    std::size_t start = 0;
    std::size_t end = 0;
    bool optional = false;
    bool rest = false;
    bool unnamed = false;
  };

  struct ParsedParameters {
    bool present = false;
    bool has_rest = false;
    std::optional<SymbolId> rest_name;
    std::vector<SymbolId> required;
    std::vector<SymbolId> optional;
    std::vector<ParsedParameter> entries;
  };

  bool parse_parameter_list(VM& vm, char closing, std::string_view context, ParsedParameters& out);

  bool parse_statement(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);
  bool parse_comment(std::uint32_t& node);
  bool parse_let_statement(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);
  bool parse_fun_statement(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);
  bool parse_type_statement(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);
  bool parse_assignment_statement(VM& vm, std::uint32_t& node, Value* out,
                                  std::vector<Value>* warnings);
  bool parse_emit_statement(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);
  bool parse_throw_statement(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);
  bool parse_exit_statement(VM& vm, std::uint32_t& node, Value* out);
  bool parse_label_statement(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);

  bool parse_body(VM& vm, std::uint32_t& node, std::vector<Value>* statement_values,
                  bool allow_args, ParsedParameters* parameters);
  Value make_body_value(VM& vm, const std::vector<Value>& statements,
                        const ParsedParameters& parameters, SourceLocation location);
  bool parse_quote_expression(VM& vm, std::uint32_t& node, Value* out,
                              std::vector<Value>* warnings);
  bool parse_expression(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings,
                        bool allow_trailing_body = true);
  bool parse_expression_impl(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings,
                             bool allow_trailing_body, int min_precedence, bool stop_at_closing);
  bool parse_primary_expression(VM& vm, std::uint32_t& node, Value* out,
                                std::vector<Value>* warnings, bool allow_trailing_body);
  bool parse_match_expression(VM& vm, std::uint32_t& node, Value* out,
                              std::vector<Value>* warnings);
  bool parse_bind_pattern(VM& vm, std::uint32_t& node, Value* out, std::vector<SymbolId>* binders,
                          std::vector<Value>* warnings);
  bool parse_number(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings);
  bool parse_string_value(VM& vm, std::uint32_t& node, Value* out);
  bool parse_char_literal(std::uint32_t& node, Value* out);
  bool scan_quoted_literal(char quote, bool single, std::string& value, std::string& error);

  bool parse_statement_block(VM& vm, const StatementStart& start, std::uint32_t& node);
  void recover_statement(VM& vm, std::size_t start, std::size_t diagnostic_start,
                         std::size_t diagnostic_end, std::string_view fallback_message);

  bool parse_wrap_content(VM& vm, std::string_view closing, std::vector<std::uint32_t>& nodes,
                          std::vector<Value>& values, std::vector<Value>& warnings);
  bool parse_wrap_escape(VM& vm, bool capture_values, std::uint32_t& node,
                         std::vector<Value>* values, std::vector<Value>* warnings, bool& parsed);
  bool parse_reading_escape(VM& vm, bool capture_values, std::uint32_t& node,
                            std::vector<Value>* values, std::vector<Value>* warnings, bool& parsed);
  bool parse_backslash(VM& vm, bool capture_values, std::uint32_t& node, std::vector<Value>* values,
                       std::vector<Value>* warnings);
  bool parse_content(VM& vm, bool capture_values, std::vector<std::uint32_t>& nodes,
                     std::vector<Value>& values, std::vector<Value>& warnings, bool stop_at_newline,
                     std::string_view closing, std::string_view stops = {},
                     bool trim_outer = false);
  void parse_inline_content(VM& vm, std::vector<Value>& values, std::vector<Value>& warnings,
                            std::string_view stops, bool trim_outer);
  bool consume_line_ending();
  ReadCheckpoint checkpoint();
  void restore_checkpoint(ReadCheckpoint checkpoint);
  void commit_checkpoint(ReadCheckpoint checkpoint);
  void flush_plain(VM& vm, bool capture_values, std::vector<std::uint32_t>& nodes,
                   std::vector<Value>& values, std::string& plain,
                   std::optional<std::size_t>& plain_start, std::size_t end);
  void append_plain(std::string& plain, std::optional<std::size_t>& plain_start, char c,
                    std::size_t char_position);
  void handle_backslash_content(VM& vm, bool capture_values, std::vector<std::uint32_t>& nodes,
                                std::vector<Value>& values, std::vector<Value>& warnings);
  void read_line_contents(VM& vm, std::vector<Value>& values, std::vector<Value>& warnings);

  std::uint32_t convert_value(VM& vm, const Value& value, NodeKind escape_kind,
                              std::size_t escape_start, std::size_t escape_end,
                              std::uint32_t escape_flags, std::vector<Diagnostic>* diagnostics,
                              bool& has_error, std::size_t& cursor);
  std::uint32_t build_escape_node(VM& vm, NodeKind escape_kind, std::size_t start, std::size_t end,
                                  std::string_view marker, const std::vector<Value>& emitted,
                                  const Result& result, std::vector<ValueMap*> register_maps);
  std::uint32_t build_array_value_node(VM& vm, const Value& value, NodeKind escape_kind,
                                       std::size_t start, std::size_t end,
                                       std::vector<Diagnostic>* diagnostics, bool& has_error,
                                       std::size_t& cursor);
  std::uint32_t build_primitive_node(VM& vm, const Value& value, std::size_t start,
                                     std::size_t end);

  Cst flatten(std::uint32_t root) const;

  Value make_ctor_value(VM& vm, std::string_view name, std::span<const Value> fields,
                        SourceLocation location) const;
  Value make_warning_value(VM& vm, std::string_view message, SourceLocation location) const;
  Value make_error_value(VM& vm, std::string_view message, SourceLocation location) const;

  std::string source;
  std::size_t position = 0;
  bool beginning_of_line = true;
  std::vector<DraftNode> drafts = {DraftNode{}};
  std::vector<Diagnostic> diagnostics;
  std::optional<Failure> failure;
  std::optional<std::string> wrap_closing;
  std::optional<std::size_t> active_escape_start;
  std::size_t indentation_start = 0;
  std::size_t indentation_length = 0;
  std::size_t body_depth = 0;
  bool handler_failed = false;
  bool line_ws_only = false;
  std::vector<ValueMap*> value_maps;
  struct ValueMapUndo {
    ValueMap* map = nullptr;
    ValueKey key;
    bool existed = false;
    std::uint32_t previous = 0;
  };
  struct CheckpointState {
    CursorState cursor;
    std::optional<Failure> failure;
    std::optional<std::string> wrap_closing;
    std::size_t diagnostics_size = 0;
    std::size_t drafts_size = 0;
    std::size_t undo_size = 0;
    std::size_t value_maps_size = 0;
    std::optional<std::size_t> active_escape_start;
    std::size_t indentation_start = 0;
    std::size_t indentation_length = 0;
    bool handler_failed = false;
  };
  std::vector<ValueMapUndo> value_undo;
  std::vector<CheckpointState> checkpoints;
};

}
}
}

namespace hazar {
namespace cst {

std::string_view Cst::name_of(const Node& node) const {
  if (node.name_offset > strings.size() || node.name_length > strings.size() - node.name_offset) {
    return {};
  }
  return std::string_view(strings).substr(node.name_offset, node.name_length);
}

std::string_view Cst::text_of(const Node& node) const {
  if (node.text_offset > strings.size() || node.text_length > strings.size() - node.text_offset) {
    return {};
  }
  return std::string_view(strings).substr(node.text_offset, node.text_length);
}

std::string_view Cst::source_of(const Node& node) const {
  if (node.span.start > source.size()) {
    return {};
  }
  const std::size_t end = std::min<std::size_t>(node.span.end, source.size());
  if (end <= node.span.start) {
    return {};
  }
  return std::string_view(source).substr(node.span.start, end - node.span.start);
}

const char* node_kind_name(NodeKind kind) {
  switch (kind) {
  case NodeKind::DOCUMENT:
    return "DOCUMENT";
  case NodeKind::PLAIN_TEXT:
    return "PLAIN_TEXT";
  case NodeKind::COMMENT:
    return "COMMENT";
  case NodeKind::LITERAL_BACKSLASH:
    return "LITERAL_BACKSLASH";
  case NodeKind::STATEMENT_BLOCK:
    return "STATEMENT_BLOCK";
  case NodeKind::STATEMENT_MARKER:
    return "STATEMENT_MARKER";
  case NodeKind::STATEMENT_FLAG:
    return "STATEMENT_FLAG";
  case NodeKind::BLOCK:
    return "BLOCK";
  case NodeKind::ARG_BLOCK:
    return "ARG_BLOCK";
  case NodeKind::BLOCK_EXPRESSION:
    return "BLOCK_EXPRESSION";
  case NodeKind::ERROR:
    return "ERROR";
  case NodeKind::LET_STATEMENT:
    return "LET_STATEMENT";
  case NodeKind::LET_BINDING:
    return "LET_BINDING";
  case NodeKind::FUNCTION_DECLARATION:
    return "FUNCTION_DECLARATION";
  case NodeKind::MACRO_DECLARATION:
    return "MACRO_DECLARATION";
  case NodeKind::TYPE_DECLARATION:
    return "TYPE_DECLARATION";
  case NodeKind::ASSIGNMENT_STATEMENT:
    return "ASSIGNMENT_STATEMENT";
  case NodeKind::EMIT_STATEMENT:
    return "EMIT_STATEMENT";
  case NodeKind::THROW_STATEMENT:
    return "THROW_STATEMENT";
  case NodeKind::EXIT_STATEMENT:
    return "EXIT_STATEMENT";
  case NodeKind::LABEL_STATEMENT:
    return "LABEL_STATEMENT";
  case NodeKind::EXPRESSION_STATEMENT:
    return "EXPRESSION_STATEMENT";
  case NodeKind::PARAMETER_LIST:
    return "PARAMETER_LIST";
  case NodeKind::PARAMETER:
    return "PARAMETER";
  case NodeKind::TYPE_FIELD_LIST:
    return "TYPE_FIELD_LIST";
  case NodeKind::TYPE_FIELD:
    return "TYPE_FIELD";
  case NodeKind::EXPRESSION_ESCAPE:
    return "EXPRESSION_ESCAPE";
  case NodeKind::GROUPED_EXPRESSION:
    return "GROUPED_EXPRESSION";
  case NodeKind::QUOTE_EXPRESSION:
    return "QUOTE_EXPRESSION";
  case NodeKind::UNQUOTE_EXPRESSION:
    return "UNQUOTE_EXPRESSION";
  case NodeKind::SPLICE_EXPRESSION:
    return "SPLICE_EXPRESSION";
  case NodeKind::CALL_EXPRESSION:
    return "CALL_EXPRESSION";
  case NodeKind::VARIABLE_EXPRESSION:
    return "VARIABLE_EXPRESSION";
  case NodeKind::MEMBER_EXPRESSION:
    return "MEMBER_EXPRESSION";
  case NodeKind::INDEX_EXPRESSION:
    return "INDEX_EXPRESSION";
  case NodeKind::UNARY_EXPRESSION:
    return "UNARY_EXPRESSION";
  case NodeKind::OR_EXPRESSION:
    return "OR_EXPRESSION";
  case NodeKind::AND_EXPRESSION:
    return "AND_EXPRESSION";
  case NodeKind::EQUALITY_EXPRESSION:
    return "EQUALITY_EXPRESSION";
  case NodeKind::COMPARISON_EXPRESSION:
    return "COMPARISON_EXPRESSION";
  case NodeKind::ADDITIVE_EXPRESSION:
    return "ADDITIVE_EXPRESSION";
  case NodeKind::MULTIPLICATIVE_EXPRESSION:
    return "MULTIPLICATIVE_EXPRESSION";
  case NodeKind::PIPE_EXPRESSION:
    return "PIPE_EXPRESSION";
  case NodeKind::TRAILING_BODY:
    return "TRAILING_BODY";
  case NodeKind::MATCH_EXPRESSION:
    return "MATCH_EXPRESSION";
  case NodeKind::MATCH_BRANCH:
    return "MATCH_BRANCH";
  case NodeKind::BIND_PATTERN:
    return "BIND_PATTERN";
  case NodeKind::LITERAL_PATTERN:
    return "LITERAL_PATTERN";
  case NodeKind::CONSTRUCTOR_PATTERN:
    return "CONSTRUCTOR_PATTERN";
  case NodeKind::REST_PATTERN:
    return "REST_PATTERN";
  case NodeKind::INT_LITERAL:
    return "INT_LITERAL";
  case NodeKind::FLOAT_LITERAL:
    return "FLOAT_LITERAL";
  case NodeKind::STRING_LITERAL:
    return "STRING_LITERAL";
  case NodeKind::WRAPPING_ESCAPE:
    return "WRAPPING_ESCAPE";
  case NodeKind::INLINE_READER_ESCAPE:
    return "INLINE_READER_ESCAPE";
  case NodeKind::BLOCK_READER_ESCAPE:
    return "BLOCK_READER_ESCAPE";
  case NodeKind::NIL_VALUE:
    return "NIL_VALUE";
  case NodeKind::BOOL_VALUE:
    return "BOOL_VALUE";
  case NodeKind::INT_VALUE:
    return "INT_VALUE";
  case NodeKind::FLOAT_VALUE:
    return "FLOAT_VALUE";
  case NodeKind::STRING_VALUE:
    return "STRING_VALUE";
  case NodeKind::SYMBOL_VALUE:
    return "SYMBOL_VALUE";
  case NodeKind::ARRAY_VALUE:
    return "ARRAY_VALUE";
  case NodeKind::CLOSURE_VALUE:
    return "CLOSURE_VALUE";
  case NodeKind::CHAR_LITERAL:
    return "CHAR_LITERAL";
  case NodeKind::CHAR_VALUE:
    return "CHAR_VALUE";
  }
  return "UNKNOWN";
}

namespace {

bool CstContext::at_end() const { return parser.at_end(); }
char CstContext::peek() const { return parser.peek(); }
std::string_view CstContext::remaining() const { return parser.remaining(); }
bool CstContext::starts_with(std::string_view text) const { return parser.starts_with(text); }
bool CstContext::at_beginning_of_line() const { return parser.at_beginning_of_line(); }
void CstContext::advance(std::size_t count) { parser.advance(count); }
void CstContext::skip_ws() { parser.skip_ws(); }

void CstContext::read_line_contents(VM& vm, std::vector<Value>& emissions,
                                    std::vector<Value>& warnings) {
  parser.read_line_contents(vm, emissions, warnings);
}

void CstContext::parse_inline_content(VM& vm, std::vector<Value>& emissions,
                                      std::vector<Value>& warnings, std::string_view stops,
                                      bool trim_outer) {
  parser.parse_inline_content(vm, emissions, warnings, stops, trim_outer);
}

bool CstContext::consume_line_ending() { return parser.consume_line_ending(); }
std::size_t CstContext::offset() const { return parser.position; }
SourceLocation CstContext::location(std::size_t start, std::size_t end) const {
  return parser.make_location(start, end);
}
std::string_view CstContext::indentation() const {
  if (parser.indentation_start > parser.source.size()) {
    return {};
  }
  const std::size_t available = parser.source.size() - parser.indentation_start;
  return std::string_view(parser.source)
      .substr(parser.indentation_start, std::min(parser.indentation_length, available));
}
ReadCheckpoint CstContext::checkpoint() { return parser.checkpoint(); }
void CstContext::restore_checkpoint(ReadCheckpoint checkpoint) {
  parser.restore_checkpoint(checkpoint);
}
void CstContext::commit_checkpoint(ReadCheckpoint checkpoint) {
  parser.commit_checkpoint(checkpoint);
}
void CstContext::fail_handler() { parser.fail_handler(); }
SourceLocation CstContext::current_location() const { return parser.current_location(); }
std::string_view CstContext::source_text() const { return parser.source_text(); }

void Parser::advance(std::size_t count) {
  const std::size_t end = count > source.size() - position ? source.size() : position + count;
  for (std::size_t i = position; i < end; ++i) {
    beginning_of_line = source[i] == '\n' || source[i] == '\r';
  }
  position = end;
}

bool Parser::consume_line_ending() {
  if (starts_with("\r\n")) {
    advance(2);
    return true;
  }
  if (!at_end() && (peek() == '\n' || peek() == '\r')) {
    advance(1);
    return true;
  }
  return false;
}

ReadCheckpoint Parser::checkpoint() {
  CheckpointState state;
  state.cursor = save_state();
  state.failure = failure;
  state.wrap_closing = wrap_closing;
  state.diagnostics_size = diagnostics.size();
  state.drafts_size = drafts.size();
  state.undo_size = value_undo.size();
  state.value_maps_size = value_maps.size();
  state.active_escape_start = active_escape_start;
  state.indentation_start = indentation_start;
  state.indentation_length = indentation_length;
  state.handler_failed = handler_failed;
  checkpoints.push_back(std::move(state));
  return ReadCheckpoint{checkpoints.size() - 1};
}

void Parser::restore_checkpoint(ReadCheckpoint checkpoint) {
  if (checkpoint.id >= checkpoints.size()) {
    return;
  }
  const CheckpointState state = checkpoints[checkpoint.id];
  while (value_undo.size() > state.undo_size) {
    const ValueMapUndo& undo = value_undo.back();
    if (undo.existed) {
      (*undo.map)[undo.key] = undo.previous;
    } else {
      undo.map->erase(undo.key);
    }
    value_undo.pop_back();
  }
  restore_state(state.cursor);
  failure = state.failure;
  wrap_closing = state.wrap_closing;
  if (diagnostics.size() > state.diagnostics_size) {
    diagnostics.resize(state.diagnostics_size);
  }
  if (drafts.size() > state.drafts_size) {
    drafts.resize(state.drafts_size);
  }
  while (value_maps.size() > state.value_maps_size) {
    pop_map();
  }
  active_escape_start = state.active_escape_start;
  indentation_start = state.indentation_start;
  indentation_length = state.indentation_length;
  handler_failed = state.handler_failed;
  checkpoints.resize(checkpoint.id);
}

void Parser::commit_checkpoint(ReadCheckpoint checkpoint) {
  if (checkpoint.id >= checkpoints.size()) {
    return;
  }
  if (checkpoint.id + 1 == checkpoints.size()) {
    checkpoints.pop_back();
  } else {
    checkpoints.resize(checkpoint.id);
  }
  if (checkpoints.empty()) {
    value_undo.clear();
  }
}

void Parser::pop_map() {
  if (value_maps.empty()) {
    return;
  }
  ValueMap* map = value_maps.back();
  value_maps.pop_back();
  value_undo.erase(std::remove_if(value_undo.begin(), value_undo.end(),
                                  [map](const ValueMapUndo& undo) { return undo.map == map; }),
                   value_undo.end());
}

std::pair<std::size_t, std::size_t> Parser::value_span(const Value& value, std::size_t bound_start,
                                                       std::size_t bound_end,
                                                       std::size_t& cursor) const {
  const std::size_t raw_start = value.source.start;
  const std::size_t raw_end = raw_start + value.source.offset;
  if (value.source.source_id == 0 && raw_start >= bound_start && raw_end <= bound_end &&
      raw_start >= cursor && raw_end >= raw_start) {
    cursor = std::max(cursor, raw_end);
    return {raw_start, raw_end};
  }
  const std::size_t position = std::min(std::max(cursor, bound_start), bound_end);
  return {position, position};
}

void Parser::skip_ws() {
  while (!at_end()) {
    const char c = peek();
    if (c == ' ' || c == '\t') {
      advance(1);
      continue;
    }
    if (!line_ws_only && (c == '\n' || c == '\r')) {
      advance(1);
      continue;
    }
    break;
  }
}

SourceLocation Parser::make_location(std::size_t start, std::size_t end) const {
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

SourceLocation Parser::current_location() const {
  if (!active_escape_start) {
    return {};
  }
  return make_location(*active_escape_start, position);
}

Span Parser::make_span(std::size_t start, std::size_t end) const {
  Span span;
  span.start = start > std::numeric_limits<std::uint32_t>::max()
                   ? std::numeric_limits<std::uint32_t>::max()
                   : static_cast<std::uint32_t>(start);
  span.end = end > std::numeric_limits<std::uint32_t>::max()
                 ? std::numeric_limits<std::uint32_t>::max()
                 : static_cast<std::uint32_t>(std::max(start, end));
  return span;
}

void Parser::fail(std::string message) {
  if (!failure) {
    failure = Failure{std::move(message), position};
    return;
  }
  if (position > failure->position) {
    failure->message = std::move(message);
    failure->position = position;
    failure->has_span = false;
  }
}

void Parser::fail_at(std::string message, std::size_t start, std::size_t end) {
  if (!failure) {
    Failure next;
    next.message = std::move(message);
    next.position = position;
    next.has_span = true;
    next.span_start = start;
    next.span_end = end;
    failure = std::move(next);
    return;
  }
  if (position >= failure->position) {
    failure->message = std::move(message);
    failure->position = position;
    failure->has_span = true;
    failure->span_start = start;
    failure->span_end = end;
  }
}

std::uint32_t Parser::add_node(NodeKind kind, std::size_t start, std::size_t end,
                               std::string_view name, std::string_view text, std::uint32_t flags,
                               std::vector<std::uint32_t> children) {
  DraftNode draft;
  draft.kind = kind;
  draft.start = start;
  draft.end = std::max(start, end);
  draft.name = std::string(name);
  draft.text = std::string(text);
  draft.flags = flags;
  draft.children = std::move(children);
  drafts.push_back(std::move(draft));
  return static_cast<std::uint32_t>(drafts.size() - 1);
}

void Parser::add_diagnostic(std::size_t start, std::size_t end, DiagnosticSeverity severity,
                            std::string_view message) {
  Diagnostic diagnostic;
  diagnostic.span = make_span(start, end);
  diagnostic.severity = severity;
  diagnostic.message = std::string(message);
  diagnostics.push_back(std::move(diagnostic));
}

void Parser::register_value(const Value& value, std::uint32_t node) {
  if (value_maps.empty()) {
    return;
  }
  const ValueKey key = value_key(value);
  for (ValueMap* map : value_maps) {
    if (!checkpoints.empty()) {
      const auto found = map->find(key);
      if (found != map->end()) {
        value_undo.push_back(ValueMapUndo{map, key, true, found->second});
      } else {
        value_undo.push_back(ValueMapUndo{map, key, false, 0});
      }
    }
    (*map)[key] = node;
  }
}

std::optional<std::uint32_t> Parser::lookup_node(const Value& value) const {
  const ValueKey key = value_key(value);
  for (auto it = value_maps.rbegin(); it != value_maps.rend(); ++it) {
    const auto found = (*it)->find(key);
    if (found != (*it)->end()) {
      return found->second;
    }
  }
  return std::nullopt;
}

std::optional<std::string> Parser::parse_name() {
  const CursorState saved = save_state();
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
  const bool start = peek() == '_' || utf8::is_name_start_at(source, position);
  if (!start) {
    restore_state(saved);
    return std::nullopt;
  }
  std::string name;
  while (!at_end()) {
    if (!utf8::is_name_continue_at(source, position)) {
      break;
    }
    const utf8::Decoded decoded = utf8::decode(source, position);
    name.append(source, position, decoded.length);
    advance(decoded.length);
  }
  return name;
}

bool Parser::parse_unicode_escape(std::string& out) {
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
  if (overflow || codepoint > 0x10FFFFu || (codepoint >= 0xD800u && codepoint <= 0xDFFFu) ||
      !utf8::is_scalar(codepoint)) {
    return false;
  }
  return utf8::encode(codepoint, out);
}

std::optional<std::size_t> Parser::marker_length() const {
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

std::optional<StatementStart> Parser::statement_start() {
  if (!beginning_of_line) {
    return std::nullopt;
  }
  const CursorState saved = save_state();
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  if (at_end() || peek() != ':' || position + 1 >= source.size() || source[position + 1] != ':') {
    restore_state(saved);
    return std::nullopt;
  }
  StatementStart start;
  start.start = saved.position;
  advance(2);
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  while (!at_end() && peek() != '\n' && peek() != '\r') {
    const std::size_t flag_start = position;
    auto name = parse_name();
    if (!name) {
      restore_state(saved);
      return std::nullopt;
    }
    const std::size_t flag_end = position;
    start.flags.push_back(std::move(*name));
    start.flag_spans.emplace_back(flag_start, flag_end);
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
  start.end = position;
  restore_state(saved);
  return start;
}

Value Parser::make_ctor_value(VM& vm, std::string_view name, std::span<const Value> fields,
                              SourceLocation location) const {
  return vm.make_object(vm.intern(name), fields, location);
}

Value Parser::make_warning_value(VM& vm, std::string_view message, SourceLocation location) const {
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const std::array<Value, 1> fields{message_value};
  return make_ctor_value(vm, "warn", fields, location);
}

Value Parser::make_error_value(VM& vm, std::string_view message, SourceLocation location) const {
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const std::array<Value, 1> fields{message_value};
  return make_ctor_value(vm, "error", fields, location);
}

}
}
}

namespace hazar {
namespace cst {
namespace {

Cst Parser::flatten(std::uint32_t root) const {
  Cst result;
  result.source = source;
  result.diagnostics = diagnostics;
  std::function<NodeId(std::uint32_t)> copy = [&](std::uint32_t id) -> NodeId {
    const DraftNode& draft = drafts.at(id);
    std::vector<NodeId> child_ids;
    child_ids.reserve(draft.children.size());
    for (const std::uint32_t child : draft.children) {
      child_ids.push_back(copy(child));
    }
    Node node;
    node.kind = draft.kind;
    node.span = make_span(draft.start, draft.end);
    node.first_child = static_cast<std::uint32_t>(result.children.size());
    node.child_count = static_cast<std::uint32_t>(child_ids.size());
    result.children.insert(result.children.end(), child_ids.begin(), child_ids.end());
    if (!draft.name.empty()) {
      node.name_offset = static_cast<std::uint32_t>(result.strings.size());
      node.name_length = static_cast<std::uint32_t>(draft.name.size());
      result.strings.append(draft.name);
    }
    if (!draft.text.empty()) {
      node.text_offset = static_cast<std::uint32_t>(result.strings.size());
      node.text_length = static_cast<std::uint32_t>(draft.text.size());
      result.strings.append(draft.text);
    }
    node.flags = draft.flags;
    result.nodes.push_back(node);
    return static_cast<NodeId>(result.nodes.size() - 1);
  };
  result.root = copy(root);
  return result;
}

void Parser::append_plain(std::string& plain, std::optional<std::size_t>& plain_start, char c,
                          std::size_t char_position) {
  if (!plain_start) {
    plain_start = char_position;
  }
  plain.push_back(c);
}

void Parser::flush_plain(VM& vm, bool capture_values, std::vector<std::uint32_t>& nodes,
                         std::vector<Value>& values, std::string& plain,
                         std::optional<std::size_t>& plain_start, std::size_t end) {
  if (plain.empty()) {
    return;
  }
  const std::size_t start = plain_start.value_or(end);
  const std::uint32_t node = add_node(NodeKind::PLAIN_TEXT, start, end, {}, plain);
  nodes.push_back(node);
  if (capture_values) {
    const SourceLocation location = make_location(start, end);
    Value value = Value::from_string(vm.heap.allocate_string(plain), location);
    register_value(value, node);
    values.push_back(std::move(value));
  }
  plain.clear();
  plain_start.reset();
}

bool Parser::parse_content(VM& vm, bool capture_values, std::vector<std::uint32_t>& nodes,
                           std::vector<Value>& values, std::vector<Value>& warnings,
                           bool stop_at_newline, std::string_view closing, std::string_view stops,
                           bool trim_outer) {
  GCRoot values_root(vm.heap, &values);
  GCRoot warnings_root(vm.heap, &warnings);
  struct LineWsGuard {
    bool& flag;
    bool previous;
    LineWsGuard(bool& flag, bool enable) : flag(flag), previous(flag) {
      if (enable) {
        flag = true;
      }
    }
    ~LineWsGuard() { flag = previous; }
  };
  LineWsGuard line_ws_guard(line_ws_only, stop_at_newline);
  if (trim_outer) {
    while (!at_end() && (peek() == ' ' || peek() == '\t')) {
      advance(1);
    }
  }
  const std::size_t content_start = position;
  std::string plain;
  std::optional<std::size_t> plain_start;
  while (!at_end()) {
    if (!closing.empty() && starts_with(closing)) {
      if (position == content_start) {
        return false;
      }
      if (trim_outer) {
        while (!plain.empty() && (plain.back() == ' ' || plain.back() == '\t')) {
          plain.pop_back();
        }
        if (plain.empty()) {
          plain_start.reset();
        }
      }
      flush_plain(vm, capture_values, nodes, values, plain, plain_start, position);
      advance(closing.size());
      return true;
    }
    if (!stops.empty() && stops.find(peek()) != std::string_view::npos) {
      break;
    }
    if (stop_at_newline && (peek() == '\n' || peek() == '\r')) {
      break;
    }
    if (peek() == '\\') {
      flush_plain(vm, capture_values, nodes, values, plain, plain_start, position);
      handle_backslash_content(vm, capture_values, nodes, values, warnings);
      continue;
    }
    const std::size_t marker_start = position;
    std::uint32_t node = 0;
    bool parsed = false;
    {
      std::vector<Value> escape_values;
      std::vector<Value> escape_warnings;
      GCRoot escape_values_root(vm.heap, &escape_values);
      GCRoot escape_warnings_root(vm.heap, &escape_warnings);
      if (parse_wrap_escape(vm, capture_values, node, capture_values ? &escape_values : nullptr,
                            capture_values ? &escape_warnings : nullptr, parsed)) {
        if (parsed) {
          flush_plain(vm, capture_values, nodes, values, plain, plain_start, marker_start);
          nodes.push_back(node);
          if (capture_values) {
            values.insert(values.end(), escape_values.begin(), escape_values.end());
            warnings.insert(warnings.end(), escape_warnings.begin(), escape_warnings.end());
          }
        } else {
          const std::size_t end = std::min(position, source.size());
          for (std::size_t i = marker_start; i < end; ++i) {
            append_plain(plain, plain_start, source[i], i);
          }
        }
        continue;
      }
    }
    {
      std::vector<Value> escape_values;
      std::vector<Value> escape_warnings;
      GCRoot escape_values_root(vm.heap, &escape_values);
      GCRoot escape_warnings_root(vm.heap, &escape_warnings);
      if (parse_reading_escape(vm, capture_values, node, capture_values ? &escape_values : nullptr,
                               capture_values ? &escape_warnings : nullptr, parsed)) {
        if (parsed) {
          flush_plain(vm, capture_values, nodes, values, plain, plain_start, marker_start);
          nodes.push_back(node);
          if (capture_values) {
            values.insert(values.end(), escape_values.begin(), escape_values.end());
            warnings.insert(warnings.end(), escape_warnings.begin(), escape_warnings.end());
          }
        } else {
          const std::size_t end = std::min(position, source.size());
          for (std::size_t i = marker_start; i < end; ++i) {
            append_plain(plain, plain_start, source[i], i);
          }
        }
        continue;
      }
    }
    const std::size_t char_position = position;
    const char c = peek();
    advance(1);
    append_plain(plain, plain_start, c, char_position);
  }
  if (trim_outer) {
    while (!plain.empty() && (plain.back() == ' ' || plain.back() == '\t')) {
      plain.pop_back();
    }
    if (plain.empty()) {
      plain_start.reset();
    }
  }
  flush_plain(vm, capture_values, nodes, values, plain, plain_start, position);
  return closing.empty();
}

void Parser::handle_backslash_content(VM& vm, bool capture_values,
                                      std::vector<std::uint32_t>& nodes, std::vector<Value>& values,
                                      std::vector<Value>& warnings) {
  GCRoot values_root(vm.heap, &values);
  GCRoot warnings_root(vm.heap, &warnings);
  std::uint32_t node = 0;
  parse_backslash(vm, capture_values, node, &values, &warnings);
  nodes.push_back(node);
}

void Parser::recover_statement(VM& vm, std::size_t start, std::size_t diagnostic_start,
                               std::size_t diagnostic_end, std::string_view message) {
  (void)vm;
  while (!at_end()) {
    if (beginning_of_line && marker_length()) {
      break;
    }
    if (peek() == '\n') {
      advance(1);
      break;
    }
    if (peek() == '\r') {
      advance(1);
      if (!at_end() && peek() == '\n') {
        advance(1);
      }
      break;
    }
    advance(1);
  }
  if (position == start && !at_end()) {
    advance(1);
  }
  const std::size_t end = position;
  add_node(NodeKind::ERROR, start, end, {}, message, flags::DIAGNOSTIC);
  add_diagnostic(diagnostic_start, diagnostic_end, DiagnosticSeverity::ERROR, message);
}

bool Parser::parse_statement_block(VM& vm, const StatementStart& start, std::uint32_t& node) {
  const std::size_t block_start = position;
  bool quiet = false;
  std::vector<std::uint32_t> flag_nodes;
  for (std::size_t i = 0; i < start.flags.size(); ++i) {
    const std::string& flag = start.flags[i];
    const auto [flag_start, flag_end] = start.flag_spans[i];
    std::uint32_t flag_flags = 0;
    if (flag == "quiet") {
      quiet = true;
    } else {
      const std::string message = "Unused flag: " + flag;
      add_diagnostic(start.start, start.end, DiagnosticSeverity::WARNING, message);
      flag_flags |= flags::DIAGNOSTIC;
    }
    flag_nodes.push_back(
        add_node(NodeKind::STATEMENT_FLAG, flag_start, flag_end, flag,
                 std::string_view(source).substr(flag_start, flag_end - flag_start), flag_flags));
  }
  const std::uint32_t opening =
      add_node(NodeKind::STATEMENT_MARKER, start.start, start.end, {},
               std::string_view(source).substr(start.start, start.end - start.start), 0,
               std::move(flag_nodes));
  advance(start.end - position);
  std::vector<std::uint32_t> children{opening};
  bool closed = false;
  while (!at_end()) {
    if (beginning_of_line) {
      if (const auto closing = marker_length()) {
        const std::size_t closing_start = position;
        std::uint32_t marker =
            add_node(NodeKind::STATEMENT_MARKER, closing_start, closing_start + *closing, {},
                     std::string_view(source).substr(closing_start, *closing));
        advance(*closing);
        children.push_back(marker);
        closed = true;
        break;
      }
    }
    if (is_ws(peek())) {
      advance(1);
      continue;
    }
    const std::size_t statement_start_pos = position;
    std::uint32_t statement = 0;
    if (parse_statement(vm, statement, nullptr, nullptr)) {
      children.push_back(statement);
      continue;
    }
    const std::string message = failure ? failure->message : std::string("invalid statement");
    const std::size_t failure_position = failure ? failure->position : statement_start_pos;
    const bool has_failure_span = failure && failure->has_span;
    const std::size_t failure_span_start = has_failure_span ? failure->span_start : 0;
    const std::size_t failure_span_end = has_failure_span ? failure->span_end : 0;
    clear_failure();
    if (failure_position > position) {
      const std::size_t target = std::min(failure_position, source.size());
      advance(target - position);
    }
    const std::size_t error_start = statement_start_pos;
    const std::size_t diagnostic_start = has_failure_span ? failure_span_start : error_start;
    const std::size_t diagnostic_end = has_failure_span ? failure_span_end : position;
    recover_statement(vm, error_start, diagnostic_start, diagnostic_end, message);
    children.push_back(static_cast<std::uint32_t>(drafts.size() - 1));
  }
  if (!closed) {
    add_diagnostic(start.start, position, DiagnosticSeverity::ERROR,
                   "unterminated statement block");
  }
  node = add_node(NodeKind::STATEMENT_BLOCK, block_start, position, {}, {},
                  quiet ? flags::QUIET : 0, std::move(children));
  return true;
}

Cst Parser::parse_document(VM& vm) {
  CstContext context(*this);
  ReadContextScope context_scope(vm, context);
  std::vector<std::uint32_t> root_children;
  std::vector<Value> unused_values;
  std::string plain;
  std::optional<std::size_t> plain_start;
  bool pending_structural = false;
  std::size_t pending_source = 0;
  auto resolve_soft = [&]() {
    if (pending_structural) {
      append_plain(plain, plain_start, ' ', pending_source);
      pending_structural = false;
    }
  };
  auto resolve_structural = [&]() {
    if (pending_structural) {
      append_plain(plain, plain_start, '\n', pending_source);
      pending_structural = false;
    }
  };
  auto next_line_starts_block = [&](std::size_t next) {
    std::size_t cursor = next;
    while (cursor < source.size() && (source[cursor] == ' ' || source[cursor] == '\t')) {
      ++cursor;
    }
    if (cursor + 1 < source.size() && source[cursor] == ':' && source[cursor + 1] == ':') {
      return true;
    }
    if (cursor >= source.size()) {
      return false;
    }
    const auto match = vm.read_escapes.match_longest(std::string_view(source).substr(cursor));
    return match && !match->value.allow_inline;
  };
  while (!at_end()) {
    if (beginning_of_line) {
      if (auto start = statement_start()) {
        resolve_structural();
        flush_plain(vm, false, root_children, unused_values, plain, plain_start, position);
        std::uint32_t block = 0;
        parse_statement_block(vm, *start, block);
        root_children.push_back(block);
        continue;
      }
    }
    if (starts_with("@{") || starts_with("~{")) {
      const ReadCheckpoint attempt = checkpoint();
      const std::size_t quote_start = position;
      std::uint32_t node = 0;
      if (parse_quote_expression(vm, node, nullptr, nullptr)) {
        commit_checkpoint(attempt);
        resolve_soft();
        flush_plain(vm, false, root_children, unused_values, plain, plain_start, quote_start);
        root_children.push_back(node);
        continue;
      }
      restore_checkpoint(attempt);
    }
    if (peek() == '\\') {
      resolve_soft();
      flush_plain(vm, false, root_children, unused_values, plain, plain_start, position);
      std::uint32_t node = 0;
      parse_backslash(vm, false, node, nullptr, nullptr);
      root_children.push_back(node);
      continue;
    }
    const std::size_t marker_start = position;
    std::uint32_t node = 0;
    bool parsed = false;
    if (parse_wrap_escape(vm, false, node, nullptr, nullptr, parsed)) {
      if (parsed) {
        resolve_soft();
        flush_plain(vm, false, root_children, unused_values, plain, plain_start, marker_start);
        root_children.push_back(node);
      } else {
        resolve_soft();
        const std::size_t end = std::min(position, source.size());
        for (std::size_t i = marker_start; i < end; ++i) {
          append_plain(plain, plain_start, source[i], i);
        }
      }
      continue;
    }
    if (parse_reading_escape(vm, false, node, nullptr, nullptr, parsed)) {
      if (parsed) {
        resolve_structural();
        flush_plain(vm, false, root_children, unused_values, plain, plain_start, marker_start);
        root_children.push_back(node);
      } else {
        resolve_soft();
        const std::size_t end = std::min(position, source.size());
        for (std::size_t i = marker_start; i < end; ++i) {
          append_plain(plain, plain_start, source[i], i);
        }
      }
      continue;
    }
    resolve_soft();
    if (peek() == '\n' || peek() == '\r') {
      const std::size_t newline_start = position;
      std::size_t newline_length = 1;
      if (peek() == '\r' && position + 1 < source.size() && source[position + 1] == '\n') {
        newline_length = 2;
      }
      const std::size_t after = position + newline_length;
      const bool at_end_after = after >= source.size();
      const bool structural = !at_end_after && next_line_starts_block(after);
      advance(newline_length);
      if (at_end_after) {
        continue;
      }
      const bool next_is_empty_line =
          after < source.size() && (source[after] == '\n' || source[after] == '\r');
      const bool current_line_empty = newline_start == 0 || source[newline_start - 1] == '\n' ||
                                      source[newline_start - 1] == '\r';
      if (structural) {
        pending_structural = true;
        pending_source = newline_start;
      } else if (next_is_empty_line || current_line_empty) {
        append_plain(plain, plain_start, '\n', newline_start);
      } else {
        append_plain(plain, plain_start, ' ', newline_start);
      }
      continue;
    }
    const std::size_t char_position = position;
    const char c = peek();
    advance(1);
    append_plain(plain, plain_start, c, char_position);
  }
  resolve_structural();
  flush_plain(vm, false, root_children, unused_values, plain, plain_start, position);
  const std::uint32_t root =
      add_node(NodeKind::DOCUMENT, 0, source.size(), {}, {}, 0, std::move(root_children));
  return flatten(root);
}

void Parser::read_line_contents(VM& vm, std::vector<Value>& values, std::vector<Value>& warnings) {
  std::vector<std::uint32_t> nodes;
  parse_content(vm, true, nodes, values, warnings, true, {});
}

void Parser::parse_inline_content(VM& vm, std::vector<Value>& values, std::vector<Value>& warnings,
                                  std::string_view stops, bool trim_outer) {
  std::vector<std::uint32_t> nodes;
  parse_content(vm, true, nodes, values, warnings, true, {}, stops, trim_outer);
}

}
}
}

namespace hazar {
namespace cst {
namespace {

const char* diagnostic_kind_name(VM& vm, SymbolId symbol) {
  if (vm.error_symbol && symbol == *vm.error_symbol) {
    return "error";
  }
  if (vm.warn_symbol && symbol == *vm.warn_symbol) {
    return "warn";
  }
  return nullptr;
}

DiagnosticSeverity diagnostic_severity(VM& vm, SymbolId symbol) {
  if (vm.error_symbol && symbol == *vm.error_symbol) {
    return DiagnosticSeverity::ERROR;
  }
  return DiagnosticSeverity::WARNING;
}

std::string value_diagnostic_message(VM& vm, const Value& value, std::string_view fallback) {
  if (value.is_object() && value.object != nullptr) {
    const std::span<const Value> fields = value.object->fields();
    if (!fields.empty() && fields.front().is_string() && fields.front().string != nullptr) {
      return std::string(fields.front().string->view());
    }
    const std::string_view name = vm.symbol_name(value.object->ctor_symbol);
    if (!name.empty()) {
      return std::string(name);
    }
  }
  return std::string(fallback);
}

std::string format_float(double value) {
  std::array<char, 64> buffer{};
  const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                    std::chars_format::general);
  if (result.ec == std::errc()) {
    return std::string(buffer.data(), result.ptr);
  }
  return std::to_string(value);
}

std::uint32_t Parser::build_primitive_node(VM& vm, const Value& value, std::size_t start,
                                           std::size_t end) {
  NodeKind kind = NodeKind::NIL_VALUE;
  std::string name;
  std::string text;
  switch (value.type) {
  case ValueType::NIL:
    kind = NodeKind::NIL_VALUE;
    text = "nil";
    break;
  case ValueType::BOOL:
    kind = NodeKind::BOOL_VALUE;
    text = value.boolean ? "true" : "false";
    break;
  case ValueType::INT:
    kind = NodeKind::INT_VALUE;
    text = std::to_string(value.integer);
    break;
  case ValueType::FLOAT:
    kind = NodeKind::FLOAT_VALUE;
    text = format_float(value.floating);
    break;
  case ValueType::STRING:
    kind = NodeKind::STRING_VALUE;
    text = value.string != nullptr ? std::string(value.string->view()) : std::string();
    break;
  case ValueType::SYMBOL:
    kind = NodeKind::SYMBOL_VALUE;
    name = std::string(vm.symbol_name(value.symbol));
    text = name;
    break;
  case ValueType::CLOSURE:
    kind = NodeKind::CLOSURE_VALUE;
    text = "<closure>";
    break;
  case ValueType::OBJECT:
    kind = NodeKind::NIL_VALUE;
    text = "nil";
    break;
  case ValueType::ARRAY:
    kind = NodeKind::ARRAY_VALUE;
    text = "array";
    break;
  case ValueType::CHAR:
    kind = NodeKind::CHAR_VALUE;
    text = utf8::is_scalar(value.character) ? utf8::encode(value.character) : std::string();
    break;
  }
  return add_node(kind, start, end, name, text);
}

std::uint32_t Parser::build_array_value_node(VM& vm, const Value& value, NodeKind escape_kind,
                                             std::size_t start, std::size_t end,
                                             std::vector<Diagnostic>* diagnostics, bool& has_error,
                                             std::size_t& cursor) {
  const auto [node_start, node_end] = value_span(value, start, end, cursor);
  std::size_t child_cursor = node_start;
  std::vector<std::uint32_t> children;
  if (value.is_array() && value.array != nullptr) {
    for (const Value& element : value.array->elements()) {
      std::uint32_t child = 0;
      if (const auto mapped = lookup_node(element)) {
        child = *mapped;
        const DraftNode& draft = drafts.at(child);
        if ((draft.flags & flags::DIAGNOSTIC) != 0) {
          if (draft.kind == NodeKind::ERROR) {
            has_error = true;
          }
        }
        if (draft.end >= child_cursor) {
          child_cursor = draft.end;
        }
      } else {
        child = convert_value(vm, element, escape_kind, node_start, node_end, 0, diagnostics,
                              has_error, child_cursor);
      }
      children.push_back(child);
    }
  }
  return add_node(NodeKind::ARRAY_VALUE, node_start, node_end, {}, "array", 0, std::move(children));
}

std::uint32_t Parser::convert_value(VM& vm, const Value& value, NodeKind escape_kind,
                                    std::size_t escape_start, std::size_t escape_end,
                                    std::uint32_t escape_flags,
                                    std::vector<Diagnostic>* diagnostics, bool& has_error,
                                    std::size_t& cursor) {
  (void)diagnostics;
  if (value.is_object() && value.object != nullptr) {
    const auto [node_start, node_end] = value_span(value, escape_start, escape_end, cursor);
    const SymbolId ctor = value.object->ctor_symbol;
    const std::string_view ctor_name = vm.symbol_name(ctor);
    std::uint32_t node_flags = escape_flags;
    std::string text(ctor_name);
    const char* diag_kind = diagnostic_kind_name(vm, ctor);
    if (diag_kind != nullptr) {
      const DiagnosticSeverity severity = diagnostic_severity(vm, ctor);
      if (severity == DiagnosticSeverity::ERROR) {
        has_error = true;
      }
      const std::string message = value_diagnostic_message(vm, value, diag_kind);
      text = message;
      node_flags |= flags::DIAGNOSTIC;
      bool duplicate = false;
      if (const auto mapped = lookup_node(value)) {
        const DraftNode& draft = drafts.at(*mapped);
        if ((draft.flags & flags::DIAGNOSTIC) != 0) {
          duplicate = true;
        }
      }
      if (!duplicate) {
        add_diagnostic(node_start, node_end, severity, message);
      }
    }
    std::vector<std::uint32_t> children;
    const std::span<const Value> fields = value.object->fields();
    children.reserve(fields.size());
    std::size_t child_cursor = node_start;
    for (const Value& field : fields) {
      if (const auto mapped = lookup_node(field)) {
        children.push_back(*mapped);
        const DraftNode& draft = drafts.at(*mapped);
        if (draft.end >= child_cursor) {
          child_cursor = draft.end;
        }
      } else {
        children.push_back(convert_value(vm, field, escape_kind, node_start, node_end, 0,
                                         diagnostics, has_error, child_cursor));
      }
    }
    return add_node(escape_kind, node_start, node_end, ctor_name, text, node_flags,
                    std::move(children));
  }
  if (value.is_array()) {
    return build_array_value_node(vm, value, escape_kind, escape_start, escape_end, diagnostics,
                                  has_error, cursor);
  }
  const auto [node_start, node_end] = value_span(value, escape_start, escape_end, cursor);
  return build_primitive_node(vm, value, node_start, node_end);
}

std::uint32_t Parser::build_escape_node(VM& vm, NodeKind escape_kind, std::size_t start,
                                        std::size_t end, std::string_view marker,
                                        const std::vector<Value>& emitted, const Result& result,
                                        std::vector<ValueMap*> register_maps) {
  (void)register_maps;
  bool has_error = false;
  bool has_diagnostic = false;
  std::vector<std::uint32_t> children;
  std::string name;
  std::string text(marker);
  std::uint32_t node_flags = 0;
  const bool single_object =
      emitted.size() == 1 && emitted.front().is_object() && emitted.front().object != nullptr;
  if (single_object) {
    const Value& value = emitted.front();
    const SymbolId ctor = value.object->ctor_symbol;
    name = std::string(vm.symbol_name(ctor));
    const char* diag_kind = diagnostic_kind_name(vm, ctor);
    if (diag_kind != nullptr) {
      has_diagnostic = true;
      node_flags |= flags::DIAGNOSTIC;
      const DiagnosticSeverity severity = diagnostic_severity(vm, ctor);
      if (severity == DiagnosticSeverity::ERROR) {
        has_error = true;
      }
      const std::string message = value_diagnostic_message(vm, value, diag_kind);
      text = marker.empty() ? message : std::string(marker);
      bool duplicate = false;
      if (const auto mapped = lookup_node(value)) {
        const DraftNode& draft = drafts.at(*mapped);
        if ((draft.flags & flags::DIAGNOSTIC) != 0) {
          duplicate = true;
        }
      }
      if (!duplicate) {
        add_diagnostic(start, end, severity, message);
      }
    }
    const std::span<const Value> fields = value.object->fields();
    children.reserve(fields.size());
    std::size_t cursor = start;
    for (const Value& field : fields) {
      if (const auto mapped = lookup_node(field)) {
        children.push_back(*mapped);
        const DraftNode& draft = drafts.at(*mapped);
        if (draft.end >= cursor) {
          cursor = draft.end;
        }
      } else {
        children.push_back(
            convert_value(vm, field, escape_kind, start, end, 0, nullptr, has_error, cursor));
      }
    }
  } else {
    std::size_t cursor = start;
    for (const Value& value : emitted) {
      const bool diagnostic = is_diagnostic(vm, value);
      if (diagnostic) {
        has_diagnostic = true;
        if (value.object != nullptr && vm.error_symbol &&
            value.object->ctor_symbol == *vm.error_symbol) {
          has_error = true;
        }
      }
      std::uint32_t mapped_node = 0;
      bool reused = false;
      if (diagnostic) {
        if (const auto mapped = lookup_node(value)) {
          mapped_node = *mapped;
          const DraftNode& draft = drafts.at(mapped_node);
          if ((draft.flags & flags::DIAGNOSTIC) != 0) {
            reused = true;
            if (draft.kind == NodeKind::ERROR) {
              has_error = true;
            }
          }
        }
      }
      if (reused) {
        children.push_back(mapped_node);
        const DraftNode& draft = drafts.at(mapped_node);
        if (draft.end >= cursor) {
          cursor = draft.end;
        }
      } else {
        children.push_back(
            convert_value(vm, value, escape_kind, start, end, 0, nullptr, has_error, cursor));
      }
    }
  }
  if (!result.is_normal() && !has_error) {
    const std::string message =
        result.is_exit() ? "reader handler exited" : "reader handler interrupted";
    add_diagnostic(start, end, DiagnosticSeverity::ERROR, message);
    children.push_back(add_node(NodeKind::ERROR, start, start, {}, message, flags::DIAGNOSTIC));
    has_error = true;
    has_diagnostic = true;
  }
  if (has_diagnostic) {
    node_flags |= flags::DIAGNOSTIC;
  }
  const std::uint32_t node =
      add_node(escape_kind, start, end, name, text, node_flags, std::move(children));
  if (!emitted.empty()) {
    if (emitted.size() == 1) {
      register_value(emitted.front(), node);
    } else {
      const DraftNode& built = drafts.at(node);
      for (std::size_t i = 0; i < emitted.size() && i < built.children.size(); ++i) {
        register_value(emitted[i], built.children[i]);
      }
    }
  }
  return node;
}

bool Parser::parse_wrap_content(VM& vm, std::string_view closing, std::vector<std::uint32_t>& nodes,
                                std::vector<Value>& values, std::vector<Value>& warnings) {
  GCRoot values_root(vm.heap, &values);
  GCRoot warnings_root(vm.heap, &warnings);
  return parse_content(vm, true, nodes, values, warnings, true, closing);
}

bool Parser::parse_wrap_escape(VM& vm, bool capture_values, std::uint32_t& node,
                               std::vector<Value>* values, std::vector<Value>* warnings,
                               bool& parsed) {
  const auto match = vm.wrap_escapes.match_longest(remaining());
  if (!match) {
    return false;
  }
  const std::size_t match_start = position;
  const std::string closing(source.data() + position, match->length);
  const std::size_t diagnostics_snapshot = diagnostics.size();
  const std::optional<Failure> failure_snapshot = failure;
  const auto previous_closing = wrap_closing;
  const auto previous_active = active_escape_start;
  const bool previous_handler_failed = handler_failed;
  advance(match->length);
  const CursorState after_open = save_state();
  wrap_closing = closing;
  ValueMap content_map;
  push_map(content_map);
  std::vector<std::uint32_t> content_nodes;
  std::vector<Value> content_values;
  std::vector<Value> content_warnings;
  GCRoot content_values_root(vm.heap, &content_values);
  GCRoot content_warnings_root(vm.heap, &content_warnings);
  const bool wrapped =
      parse_wrap_content(vm, closing, content_nodes, content_values, content_warnings);
  wrap_closing = previous_closing;
  if (!wrapped) {
    pop_map();
    restore_state(after_open);
    active_escape_start = previous_active;
    handler_failed = previous_handler_failed;
    diagnostics.resize(diagnostics_snapshot);
    failure = failure_snapshot;
    parsed = false;
    return true;
  }
  active_escape_start = match_start;
  handler_failed = false;
  const SourceLocation call_site = current_location();
  std::vector<Value> emitted;
  GCRoot emitted_root(vm.heap, &emitted);
  const Result result = match->value.invoke(
      vm, std::span<Value>(content_values.data(), content_values.size()), emitted, call_site);
  const bool handler_fail = handler_failed;
  handler_failed = previous_handler_failed;
  active_escape_start = previous_active;
  if (handler_fail) {
    pop_map();
    restore_state(after_open);
    diagnostics.resize(diagnostics_snapshot);
    failure = failure_snapshot;
    parsed = false;
    return true;
  }
  node = build_escape_node(vm, NodeKind::WRAPPING_ESCAPE, match_start, position, closing, emitted,
                           result, {});
  if (capture_values && values != nullptr) {
    GCRoot values_root(vm.heap, values);
    std::size_t split = emitted.size();
    while (split > 0 && is_diagnostic(vm, emitted[split - 1])) {
      --split;
    }
    values->insert(values->end(), emitted.begin(),
                   emitted.begin() + static_cast<std::ptrdiff_t>(split));
    if (warnings != nullptr) {
      GCRoot warnings_root(vm.heap, warnings);
      warnings->insert(warnings->end(), emitted.begin() + static_cast<std::ptrdiff_t>(split),
                       emitted.end());
      warnings->insert(warnings->end(), content_warnings.begin(), content_warnings.end());
    }
  }
  pop_map();
  parsed = true;
  return true;
}

bool Parser::parse_reading_escape(VM& vm, bool capture_values, std::uint32_t& node,
                                  std::vector<Value>* values, std::vector<Value>* warnings,
                                  bool& parsed) {
  std::size_t sequence_pos = position;
  bool indented = false;
  if (beginning_of_line) {
    const auto direct = vm.read_escapes.match_longest(remaining());
    if (!direct) {
      std::size_t cursor = position;
      while (cursor < source.size() && (source[cursor] == ' ' || source[cursor] == '\t')) {
        ++cursor;
      }
      if (cursor > position) {
        const auto shifted = vm.read_escapes.match_longest(std::string_view(source).substr(cursor));
        if (shifted && !shifted->value.allow_inline) {
          sequence_pos = cursor;
          indented = true;
        }
      }
    }
  }
  const auto match = vm.read_escapes.match_longest(std::string_view(source).substr(sequence_pos));
  if (!match) {
    return false;
  }
  if (!match->value.allow_inline && !beginning_of_line) {
    return false;
  }
  const std::size_t indentation_origin = position;
  if (sequence_pos != position) {
    advance(sequence_pos - position);
  }
  const std::size_t match_start = position;
  const std::string sequence(source.data() + position, match->length);
  const auto previous_active = active_escape_start;
  const std::size_t previous_indentation_start = indentation_start;
  const std::size_t previous_indentation_length = indentation_length;
  const bool previous_handler_failed = handler_failed;
  indentation_start = indentation_origin;
  indentation_length = indented ? sequence_pos - indentation_origin : 0;
  advance(match->length);
  const CursorState after_match = save_state();
  ValueMap content_map;
  push_map(content_map);
  active_escape_start = match_start;
  handler_failed = false;
  const ReadCheckpoint activation = checkpoint();
  const SourceLocation call_site = current_location();
  std::vector<Value> emitted;
  GCRoot emitted_root(vm.heap, &emitted);
  const Result result = match->value.handler.invoke(vm, std::span<Value>{}, emitted, call_site);
  const bool handler_fail = handler_failed;
  if (handler_fail) {
    restore_checkpoint(activation);
    pop_map();
    restore_state(after_match);
    active_escape_start = previous_active;
    indentation_start = previous_indentation_start;
    indentation_length = previous_indentation_length;
    handler_failed = previous_handler_failed;
    parsed = false;
    return true;
  }
  const NodeKind kind =
      match->value.allow_inline ? NodeKind::INLINE_READER_ESCAPE : NodeKind::BLOCK_READER_ESCAPE;
  node = build_escape_node(vm, kind, match_start, position, sequence, emitted, result, {});
  if (capture_values && values != nullptr) {
    GCRoot values_root(vm.heap, values);
    std::size_t split = emitted.size();
    while (split > 0 && is_diagnostic(vm, emitted[split - 1])) {
      --split;
    }
    values->insert(values->end(), emitted.begin(),
                   emitted.begin() + static_cast<std::ptrdiff_t>(split));
    if (warnings != nullptr) {
      GCRoot warnings_root(vm.heap, warnings);
      warnings->insert(warnings->end(), emitted.begin() + static_cast<std::ptrdiff_t>(split),
                       emitted.end());
    }
  }
  pop_map();
  commit_checkpoint(activation);
  active_escape_start = previous_active;
  indentation_start = previous_indentation_start;
  indentation_length = previous_indentation_length;
  handler_failed = previous_handler_failed;
  parsed = true;
  return true;
}

bool Parser::parse_backslash(VM& vm, bool capture_values, std::uint32_t& node,
                             std::vector<Value>* values, std::vector<Value>* warnings) {
  const std::size_t start = position;
  const CursorState saved = save_state();
  if (position + 1 < source.size() && source[position + 1] == '\\') {
    advance(2);
    node = add_node(NodeKind::LITERAL_BACKSLASH, start, position, {}, "\\");
    if (capture_values && values != nullptr) {
      const SourceLocation location = make_location(start, position);
      Value value = Value::from_string(vm.heap.allocate_string("\\"), location);
      register_value(value, node);
      values->push_back(std::move(value));
    }
    return true;
  }
  const std::size_t diagnostics_snapshot = diagnostics.size();
  advance(1);
  Value expression = Value::nil();
  GCRoot expression_root(vm.heap, &expression);
  std::vector<Value> expression_warnings;
  GCRoot expression_warnings_root(vm.heap, &expression_warnings);
  std::uint32_t child = 0;
  const bool parsed = parse_expression(vm, child, capture_values ? &expression : nullptr,
                                       capture_values ? &expression_warnings : nullptr);
  if (parsed) {
    node = add_node(NodeKind::EXPRESSION_ESCAPE, start, position, {}, "\\", 0, {child});
    if (capture_values && values != nullptr) {
      expression.source = make_location(start, position);
      register_value(expression, node);
      values->push_back(expression);
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), expression_warnings.begin(), expression_warnings.end());
      }
    }
    return true;
  }
  const std::string message = failure ? failure->message : std::string("invalid expression");
  const std::size_t failure_position = failure ? failure->position : start + 1;
  const bool has_failure_span = failure && failure->has_span;
  const std::size_t failure_span_start = has_failure_span ? failure->span_start : 0;
  const std::size_t failure_span_end = has_failure_span ? failure->span_end : 0;
  clear_failure();
  diagnostics.resize(diagnostics_snapshot);
  restore_state(saved);
  const std::size_t target = std::min(std::max(failure_position, start + 1), source.size());
  if (target > position) {
    advance(target - position);
  } else if (!at_end()) {
    advance(1);
  }
  add_diagnostic(has_failure_span ? failure_span_start : start,
                 has_failure_span ? failure_span_end : position, DiagnosticSeverity::ERROR,
                 message);
  node = add_node(NodeKind::ERROR, start, position, {}, message, flags::DIAGNOSTIC);
  if (capture_values && values != nullptr) {
    const SourceLocation location = make_location(start, position);
    Value error = make_error_value(vm, message, location);
    register_value(error, node);
    values->push_back(std::move(error));
  }
  return true;
}

}
}
}

namespace hazar {
namespace cst {
namespace {

bool Parser::parse_number(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings) {
  const CursorState saved = save_state();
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
  const std::string raw(source.data() + start, position - start);
  std::string_view text(raw);
  if (!text.empty() && text.front() == '+') {
    text.remove_prefix(1);
  }
  bool overflow = false;
  Value value = Value::nil(location);
  if (is_float) {
    double parsed = 0.0;
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), parsed, std::chars_format::general);
    if (result.ec == std::errc::result_out_of_range) {
      const std::string temp(text);
      parsed = std::strtod(temp.c_str(), nullptr);
      overflow = !std::isfinite(parsed);
    }
    value = Value::from_float(parsed, location);
    node = add_node(NodeKind::FLOAT_LITERAL, start, position, {}, raw);
    if (overflow) {
      add_diagnostic(start, position, DiagnosticSeverity::WARNING, "float overflow");
      if (warnings != nullptr) {
        warnings->push_back(make_warning_value(vm, "float overflow", location));
      }
    }
  } else {
    std::int64_t parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec == std::errc::result_out_of_range) {
      const bool negative = !text.empty() && text.front() == '-';
      parsed = negative ? std::numeric_limits<std::int64_t>::min()
                        : std::numeric_limits<std::int64_t>::max();
      overflow = true;
    }
    value = Value::from_int(parsed, location);
    node = add_node(NodeKind::INT_LITERAL, start, position, {}, raw);
    if (overflow) {
      add_diagnostic(start, position, DiagnosticSeverity::WARNING, "integer overflow");
      if (warnings != nullptr) {
        warnings->push_back(make_warning_value(vm, "integer overflow", location));
      }
    }
  }
  if (out != nullptr) {
    *out = value;
    register_value(*out, node);
  }
  return true;
}

bool Parser::scan_quoted_literal(char quote, bool single, std::string& value, std::string& error) {
  if (at_end() || peek() != quote) {
    return false;
  }
  advance(1);
  while (!at_end()) {
    const char c = peek();
    if (c == quote) {
      if (position + 1 < source.size() && source[position + 1] == quote) {
        value.push_back(quote);
        advance(2);
        continue;
      }
      advance(1);
      if (single) {
        if (value.empty()) {
          error = "character literal must contain exactly one character";
          return false;
        }
        const utf8::Decoded decoded = utf8::decode(value, 0);
        if (!decoded.valid) {
          error = "character literal is not valid UTF-8";
          return false;
        }
        if (decoded.length != value.size()) {
          error = "character literal must contain exactly one character";
          return false;
        }
      }
      return true;
    }
    if (single && (c == '\n' || c == '\r')) {
      error = "character literal cannot contain a newline";
      return false;
    }
    if (c == '\\') {
      advance(1);
      if (at_end()) {
        error = single ? "unterminated character literal" : "unterminated string literal";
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
      } else if (escape == quote) {
        value.push_back(quote);
        advance(1);
      } else if (escape == '\\') {
        value.push_back('\\');
        advance(1);
      } else if (escape == 'u') {
        advance(1);
        if (!parse_unicode_escape(value)) {
          error = single ? "invalid unicode escape in character literal"
                         : "invalid unicode escape in string literal";
          return false;
        }
      } else {
        error = single ? "invalid character escape" : "invalid string escape";
        return false;
      }
      continue;
    }
    value.push_back(c);
    advance(1);
  }
  error = single ? "unterminated character literal" : "unterminated string literal";
  return false;
}

bool Parser::parse_string_value(VM& vm, std::uint32_t& node, Value* out) {
  const CursorState saved = save_state();
  if (at_end() || peek() != '"') {
    return false;
  }
  const std::size_t start = position;
  std::string value;
  std::string error;
  if (!scan_quoted_literal('"', false, value, error)) {
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(start, position);
  node = add_node(NodeKind::STRING_LITERAL, start, position, {}, value);
  if (out != nullptr) {
    *out = Value::from_string(vm.heap.allocate_string(value), location);
    register_value(*out, node);
  }
  return true;
}

bool Parser::parse_char_literal(std::uint32_t& node, Value* out) {
  const CursorState saved = save_state();
  if (at_end() || peek() != '\'') {
    return false;
  }
  const std::size_t start = position;
  std::string value;
  std::string error;
  if (!scan_quoted_literal('\'', true, value, error)) {
    fail(error);
    restore_state(saved);
    return false;
  }
  const utf8::Decoded decoded = utf8::decode(value, 0);
  const SourceLocation location = make_location(start, position);
  node = add_node(NodeKind::CHAR_LITERAL, start, position, {}, value);
  if (out != nullptr) {
    *out = Value::from_char(decoded.codepoint, location);
    register_value(*out, node);
  }
  return true;
}

bool Parser::parse_bind_pattern(VM& vm, std::uint32_t& node, Value* out,
                                std::vector<SymbolId>* binders, std::vector<Value>* warnings) {
  if (at_end()) {
    return false;
  }
  const std::size_t start = position;
  auto keyword = [&](std::string_view word) {
    if (!remaining().starts_with(word)) {
      return false;
    }
    const std::size_t end = position + word.size();
    return end >= source.size() || !utf8::is_name_continue_at(source, end);
  };
  if (keyword("true")) {
    advance(4);
    node = add_node(NodeKind::LITERAL_PATTERN, start, position, {}, "true");
    if (out != nullptr) {
      *out = Value::from_bool(true, make_location(start, position));
      register_value(*out, node);
    }
    return true;
  }
  if (keyword("false")) {
    advance(5);
    node = add_node(NodeKind::LITERAL_PATTERN, start, position, {}, "false");
    if (out != nullptr) {
      *out = Value::from_bool(false, make_location(start, position));
      register_value(*out, node);
    }
    return true;
  }
  if (keyword("nil")) {
    advance(3);
    node = add_node(NodeKind::LITERAL_PATTERN, start, position, {}, "nil");
    if (out != nullptr) {
      *out = Value::nil(make_location(start, position));
      register_value(*out, node);
    }
    return true;
  }
  const char c = peek();
  if (c == '"') {
    std::uint32_t literal = 0;
    Value value = Value::nil();
    GCRoot value_root(vm.heap, &value);
    if (!parse_string_value(vm, literal, out != nullptr ? &value : nullptr)) {
      return false;
    }
    node = add_node(NodeKind::LITERAL_PATTERN, start, position, {},
                    std::string_view(source).substr(start, position - start), 0, {literal});
    if (out != nullptr) {
      *out = value;
      register_value(*out, node);
    }
    return true;
  }
  if (c == '\'') {
    std::uint32_t literal = 0;
    Value value = Value::nil();
    GCRoot value_root(vm.heap, &value);
    if (!parse_char_literal(literal, out != nullptr ? &value : nullptr)) {
      return false;
    }
    node = add_node(NodeKind::LITERAL_PATTERN, start, position, {},
                    std::string_view(source).substr(start, position - start), 0, {literal});
    if (out != nullptr) {
      *out = value;
      register_value(*out, node);
    }
    return true;
  }
  if (c == '+' || c == '-' || is_digit(c)) {
    std::uint32_t literal = 0;
    Value value = Value::nil();
    GCRoot value_root(vm.heap, &value);
    if (!parse_number(vm, literal, out != nullptr ? &value : nullptr, warnings)) {
      return false;
    }
    node = add_node(NodeKind::LITERAL_PATTERN, start, position, {},
                    std::string_view(source).substr(start, position - start), 0, {literal});
    if (out != nullptr) {
      *out = value;
      register_value(*out, node);
    }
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
    std::vector<std::uint32_t> fields;
    std::vector<Value> field_values;
    GCRoot field_values_root(vm.heap, &field_values);
    if (!at_end() && peek() == ')') {
      advance(1);
    } else if (remaining().starts_with("..")) {
      const std::size_t rest_start = position;
      advance(2);
      skip_ws();
      std::string rest_name;
      bool has_rest_name = false;
      if (!at_end() && peek() != ')') {
        auto parsed_rest = parse_name();
        if (!parsed_rest) {
          fail("match: expected a rest binding name");
          return false;
        }
        rest_name = std::move(*parsed_rest);
        has_rest_name = true;
        if (binders != nullptr) {
          binders->push_back(vm.intern(rest_name));
        }
      }
      const std::size_t rest_end = position;
      const SourceLocation rest_location = make_location(rest_start, rest_end);
      std::uint32_t rest_node = 0;
      if (has_rest_name) {
        rest_node = add_node(NodeKind::REST_PATTERN, rest_start, rest_end, rest_name,
                             std::string_view(source).substr(rest_start, rest_end - rest_start),
                             flags::REST);
      } else {
        rest_node = add_node(NodeKind::REST_PATTERN, rest_start, rest_end, {},
                             std::string_view(source).substr(rest_start, rest_end - rest_start),
                             flags::REST | flags::UNNAMED);
      }
      if (out != nullptr) {
        if (has_rest_name) {
          const std::array<Value, 1> parts{Value::from_symbol(vm.intern(rest_name), rest_location)};
          field_values.push_back(make_ctor_value(vm, "any", parts, rest_location));
        } else {
          field_values.push_back(make_ctor_value(vm, "any", {}, rest_location));
        }
        register_value(field_values.back(), rest_node);
      }
      fields.push_back(rest_node);
      skip_ws();
      if (at_end() || peek() != ')') {
        fail("match: expected ')'");
        return false;
      }
      advance(1);
    } else {
      while (true) {
        std::uint32_t field_node = 0;
        Value field_value = Value::nil();
        GCRoot field_value_root(vm.heap, &field_value);
        if (!parse_bind_pattern(vm, field_node, out != nullptr ? &field_value : nullptr, binders,
                                warnings)) {
          if (!failure) {
            fail("match: expected a pattern");
          }
          return false;
        }
        fields.push_back(field_node);
        if (out != nullptr) {
          field_values.push_back(field_value);
        }
        skip_ws();
        if (at_end()) {
          fail("match: expected ')'");
          return false;
        }
        if (peek() == ',') {
          advance(1);
          skip_ws();
          if (remaining().starts_with("..")) {
            const std::size_t rest_start = position;
            advance(2);
            skip_ws();
            std::string rest_name;
            bool has_rest_name = false;
            if (!at_end() && peek() != ')') {
              auto parsed_rest = parse_name();
              if (!parsed_rest) {
                fail("match: expected a rest binding name");
                return false;
              }
              rest_name = std::move(*parsed_rest);
              has_rest_name = true;
              if (binders != nullptr) {
                binders->push_back(vm.intern(rest_name));
              }
            }
            const std::size_t rest_end = position;
            const SourceLocation rest_location = make_location(rest_start, rest_end);
            std::uint32_t rest_node = 0;
            if (has_rest_name) {
              rest_node = add_node(
                  NodeKind::REST_PATTERN, rest_start, rest_end, rest_name,
                  std::string_view(source).substr(rest_start, rest_end - rest_start), flags::REST);
            } else {
              rest_node =
                  add_node(NodeKind::REST_PATTERN, rest_start, rest_end, {},
                           std::string_view(source).substr(rest_start, rest_end - rest_start),
                           flags::REST | flags::UNNAMED);
            }
            if (out != nullptr) {
              if (has_rest_name) {
                const std::array<Value, 1> parts{
                    Value::from_symbol(vm.intern(rest_name), rest_location)};
                field_values.push_back(make_ctor_value(vm, "any", parts, rest_location));
              } else {
                field_values.push_back(make_ctor_value(vm, "any", {}, rest_location));
              }
              register_value(field_values.back(), rest_node);
            }
            fields.push_back(rest_node);
            skip_ws();
            if (at_end() || peek() != ')') {
              fail("match: expected ')'");
              return false;
            }
            advance(1);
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
    const SourceLocation location = make_location(start, position);
    node = add_node(NodeKind::CONSTRUCTOR_PATTERN, start, position, *name,
                    std::string_view(source).substr(start, name_end - start), 0, std::move(fields));
    if (out != nullptr) {
      *out = make_ctor_value(vm, *name, field_values, location);
      register_value(*out, node);
    }
    return true;
  }
  if (*name == "_") {
    node = add_node(NodeKind::BIND_PATTERN, start, name_end, "_",
                    std::string_view(source).substr(start, name_end - start), flags::UNNAMED);
    if (out != nullptr) {
      *out = make_ctor_value(vm, "any", {}, make_location(start, name_end));
      register_value(*out, node);
    }
    return true;
  }
  const SymbolId symbol = vm.intern(*name);
  if (binders != nullptr) {
    binders->push_back(symbol);
  }
  node = add_node(NodeKind::BIND_PATTERN, start, name_end, *name,
                  std::string_view(source).substr(start, name_end - start));
  if (out != nullptr) {
    *out = Value::from_symbol(symbol, make_location(start, name_end));
    register_value(*out, node);
  }
  return true;
}

bool Parser::parse_match_expression(VM& vm, std::uint32_t& node, Value* out,
                                    std::vector<Value>* warnings) {
  const CursorState saved = save_state();
  if (!remaining().starts_with("match")) {
    return false;
  }
  if (position + 5 >= source.size() || !is_ws(source[position + 5])) {
    return false;
  }
  advance(5);
  skip_ws();
  Value subject_value = Value::nil();
  GCRoot subject_root(vm.heap, &subject_value);
  std::vector<Value> subject_warnings;
  GCRoot subject_warnings_root(vm.heap, &subject_warnings);
  std::uint32_t subject_node = 0;
  if (!parse_expression(vm, subject_node, out != nullptr ? &subject_value : nullptr,
                        out != nullptr ? &subject_warnings : nullptr, false)) {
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
  std::vector<std::uint32_t> branch_nodes;
  std::vector<Value> branch_values;
  GCRoot branch_values_root(vm.heap, &branch_values);
  std::vector<Value> pattern_warnings;
  GCRoot pattern_warnings_root(vm.heap, &pattern_warnings);
  while (!at_end() && peek() != '}') {
    const std::size_t branch_start = position;
    std::uint32_t pattern_node = 0;
    Value pattern_value = Value::nil();
    GCRoot pattern_value_root(vm.heap, &pattern_value);
    std::vector<SymbolId> binders;
    if (!parse_bind_pattern(vm, pattern_node, out != nullptr ? &pattern_value : nullptr, &binders,
                            out != nullptr ? &pattern_warnings : nullptr)) {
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
    skip_ws();
    if (!remaining().starts_with("->")) {
      fail("match: expected '->'");
      restore_state(saved);
      return false;
    }
    advance(2);
    skip_ws();
    std::uint32_t body_node = 0;
    std::vector<Value> statement_values;
    GCRoot statement_values_root(vm.heap, &statement_values);
    ParsedParameters body_parameters;
    if (!parse_body(vm, body_node, out != nullptr ? &statement_values : nullptr, true,
                    &body_parameters)) {
      restore_state(saved);
      return false;
    }
    const SourceLocation body_location = make_location(block_start, position);
    if (out != nullptr) {
      Value body_value = make_body_value(vm, statement_values, body_parameters, body_location);
      GCRoot body_value_root(vm.heap, &body_value);
      register_value(body_value, body_node);
      branch_values.push_back(pattern_value);
      branch_values.push_back(body_value);
    }
    branch_nodes.push_back(add_node(NodeKind::MATCH_BRANCH, branch_start, position, {}, {}, 0,
                                    {pattern_node, body_node}));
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
  std::vector<std::uint32_t> children;
  children.push_back(subject_node);
  children.insert(children.end(), branch_nodes.begin(), branch_nodes.end());
  node = add_node(NodeKind::MATCH_EXPRESSION, saved.position, position, {}, "match", 0,
                  std::move(children));
  if (out != nullptr) {
    std::vector<Value> fields;
    fields.reserve(1 + branch_values.size());
    fields.push_back(subject_value);
    fields.insert(fields.end(), branch_values.begin(), branch_values.end());
    *out = make_ctor_value(vm, "match", fields, make_location(saved.position, position));
    register_value(*out, node);
    if (warnings != nullptr) {
      warnings->insert(warnings->end(), subject_warnings.begin(), subject_warnings.end());
      warnings->insert(warnings->end(), pattern_warnings.begin(), pattern_warnings.end());
    }
  }
  return true;
}

}
}
}

namespace hazar {
namespace cst {
namespace {

bool Parser::parse_expression(VM& vm, std::uint32_t& node, Value* out, std::vector<Value>* warnings,
                              bool allow_trailing_body) {
  const CursorState saved = save_state();
  const std::size_t diagnostics_snapshot = diagnostics.size();
  const std::size_t warnings_snapshot = warnings != nullptr ? warnings->size() : 0;
  std::uint32_t built = 0;
  if (!parse_expression_impl(vm, built, out, warnings, allow_trailing_body, 0, true)) {
    restore_state(saved);
    diagnostics.resize(diagnostics_snapshot);
    if (warnings != nullptr) {
      warnings->resize(warnings_snapshot);
    }
    return false;
  }
  node = built;
  return true;
}

bool Parser::parse_expression_impl(VM& vm, std::uint32_t& node, Value* out,
                                   std::vector<Value>* warnings, bool allow_trailing_body,
                                   int min_precedence, bool stop_at_closing) {
  if (at_end()) {
    return false;
  }
  const std::size_t start = position;
  std::uint32_t current_node = 0;
  Value current_value = Value::nil();
  GCRoot current_value_root(vm.heap, &current_value);
  if (peek() == '!') {
    advance(1);
    skip_ws();
    std::uint32_t operand_node = 0;
    Value operand_value = Value::nil();
    GCRoot operand_value_root(vm.heap, &operand_value);
    std::vector<Value> operand_warnings;
    GCRoot operand_warnings_root(vm.heap, &operand_warnings);
    if (!parse_expression_impl(vm, operand_node, out != nullptr ? &operand_value : nullptr,
                               out != nullptr ? &operand_warnings : nullptr, allow_trailing_body, 7,
                               stop_at_closing) ||
        operand_node == 0) {
      if (!failure) {
        fail("not: expected an expression");
      }
      return false;
    }
    const SourceLocation location = make_location(start, position);
    current_node =
        add_node(NodeKind::UNARY_EXPRESSION, start, position, "!", "!", 0, {operand_node});
    if (out != nullptr) {
      const std::array<Value, 1> fields{operand_value};
      current_value = make_ctor_value(vm, "not", fields, location);
      *out = current_value;
      register_value(current_value, current_node);
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), operand_warnings.begin(), operand_warnings.end());
      }
    }
  } else {
    if (!parse_primary_expression(vm, current_node, out != nullptr ? &current_value : nullptr,
                                  out != nullptr ? warnings : nullptr, allow_trailing_body) ||
        current_node == 0) {
      return false;
    }
  }
  while (true) {
    if (stop_at_closing && wrap_closing && remaining().starts_with(*wrap_closing)) {
      break;
    }
    const CursorState before_infix = save_state();
    bool postfix = false;
    skip_ws();
    if (!at_end() && peek() == '.' &&
        !(position + 1 < source.size() && source[position + 1] == '.')) {
      advance(1);
      skip_ws();
      const std::size_t member_start = position;
      auto member = parse_name();
      if (member) {
        const std::size_t member_end = position;
        const SourceLocation location = make_location(start, position);
        current_node =
            add_node(NodeKind::MEMBER_EXPRESSION, start, position, *member,
                     std::string_view(source).substr(member_start, member_end - member_start), 0,
                     {current_node});
        if (out != nullptr) {
          const std::array<Value, 2> fields{current_value, Value::from_symbol(vm.intern(*member))};
          current_value = make_ctor_value(vm, "at", fields, location);
          *out = current_value;
          register_value(current_value, current_node);
        }
        postfix = true;
      } else {
        restore_state(before_infix);
      }
    } else if (!at_end() && peek() == '[') {
      advance(1);
      skip_ws();
      std::uint32_t index_node = 0;
      Value index_value = Value::nil();
      GCRoot index_value_root(vm.heap, &index_value);
      std::vector<Value> index_warnings;
      GCRoot index_warnings_root(vm.heap, &index_warnings);
      if (!parse_expression_impl(vm, index_node, out != nullptr ? &index_value : nullptr,
                                 out != nullptr ? &index_warnings : nullptr, true, 0, false) ||
          index_node == 0) {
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
      const SourceLocation location = make_location(start, position);
      current_node = add_node(NodeKind::INDEX_EXPRESSION, start, position, {}, "[]", 0,
                              {current_node, index_node});
      if (out != nullptr) {
        const std::array<Value, 2> fields{current_value, index_value};
        current_value = make_ctor_value(vm, "at", fields, location);
        *out = current_value;
        register_value(current_value, current_node);
        if (warnings != nullptr) {
          warnings->insert(warnings->end(), index_warnings.begin(), index_warnings.end());
        }
      }
      postfix = true;
    } else {
      restore_state(before_infix);
    }
    if (postfix) {
      continue;
    }
    const CursorState before_operator = save_state();
    if (stop_at_closing && wrap_closing) {
      const CursorState check = save_state();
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
    std::string ctor_name;
    NodeKind binary_kind = NodeKind::ADDITIVE_EXPRESSION;
    std::size_t operator_start = 0;
    std::size_t operator_end = 0;
    if (!at_end() && (peek() == ' ' || peek() == '\t')) {
      skip_ws();
      auto match_word = [&](std::string_view word, int precedence, std::string_view ctor,
                            NodeKind kind) {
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
        operation = word;
        ctor_name = std::string(ctor);
        binary_kind = kind;
        return true;
      };
      if (match_word("or", 1, "or", NodeKind::OR_EXPRESSION)) {
        found = true;
      } else if (match_word("and", 2, "and", NodeKind::AND_EXPRESSION)) {
        found = true;
      } else {
        restore_state(before_operator);
      }
    }
    if (!found) {
      const CursorState symbol_start = save_state();
      skip_ws();
      auto match_symbol = [&](std::string_view token, int precedence, std::string_view ctor,
                              NodeKind kind) {
        if (!remaining().starts_with(token)) {
          return false;
        }
        operator_start = position;
        advance(token.size());
        operator_end = position;
        skip_ws();
        left_binding = precedence;
        operation = token;
        ctor_name = std::string(ctor);
        binary_kind = kind;
        return true;
      };
      if (match_symbol("<=", 4, "less_eq", NodeKind::COMPARISON_EXPRESSION) ||
          match_symbol(">=", 4, "greater_eq", NodeKind::COMPARISON_EXPRESSION) ||
          match_symbol("==", 3, "eq", NodeKind::EQUALITY_EXPRESSION) ||
          match_symbol("!=", 3, "neq", NodeKind::EQUALITY_EXPRESSION) ||
          match_symbol("|>", 0, "thread", NodeKind::PIPE_EXPRESSION) ||
          match_symbol("<|", 0, "rthread", NodeKind::PIPE_EXPRESSION) ||
          match_symbol("<", 4, "less", NodeKind::COMPARISON_EXPRESSION) ||
          match_symbol(">", 4, "greater", NodeKind::COMPARISON_EXPRESSION) ||
          match_symbol("+", 5, "add", NodeKind::ADDITIVE_EXPRESSION) ||
          match_symbol("-", 5, "sub", NodeKind::ADDITIVE_EXPRESSION) ||
          match_symbol("*", 6, "mult", NodeKind::MULTIPLICATIVE_EXPRESSION) ||
          match_symbol("/", 6, "div", NodeKind::MULTIPLICATIVE_EXPRESSION) ||
          match_symbol("%", 6, "mod", NodeKind::MULTIPLICATIVE_EXPRESSION)) {
        found = true;
      } else {
        restore_state(symbol_start);
      }
    }
    if (!found) {
      restore_state(before_operator);
      break;
    }
    if (left_binding < min_precedence) {
      restore_state(before_operator);
      break;
    }
    std::uint32_t right_node = 0;
    Value right_value = Value::nil();
    GCRoot right_value_root(vm.heap, &right_value);
    std::vector<Value> right_warnings;
    GCRoot right_warnings_root(vm.heap, &right_warnings);
    const int right_precedence = operation == "<|" ? left_binding : left_binding + 1;
    if (!parse_expression_impl(vm, right_node, out != nullptr ? &right_value : nullptr,
                               out != nullptr ? &right_warnings : nullptr, allow_trailing_body,
                               right_precedence, stop_at_closing) ||
        right_node == 0) {
      if (!failure) {
        fail("operator: expected an expression");
      }
      return false;
    }
    if (binary_kind == NodeKind::PIPE_EXPRESSION) {
      auto pipe_operator = [&](std::uint32_t id) -> std::string_view {
        if (id == 0 || id >= drafts.size() || drafts[id].kind != NodeKind::PIPE_EXPRESSION) {
          return {};
        }
        return drafts[id].text;
      };
      const std::string_view left_operator = pipe_operator(current_node);
      if (!left_operator.empty() && left_operator != operation) {
        fail_at("cannot mix |> and <| without parentheses", operator_start, operator_end);
        return false;
      }
      const std::string_view right_operator = pipe_operator(right_node);
      if (!right_operator.empty() && right_operator != operation) {
        fail_at("cannot mix |> and <| without parentheses", drafts[right_node].operator_start,
                drafts[right_node].operator_end);
        return false;
      }
    }
    const SourceLocation location = make_location(start, position);
    const std::uint32_t pipe_node =
        add_node(binary_kind, start, position, operation, operation, 0, {current_node, right_node});
    if (binary_kind == NodeKind::PIPE_EXPRESSION) {
      drafts[pipe_node].operator_start = operator_start;
      drafts[pipe_node].operator_end = operator_end;
    }
    current_node = pipe_node;
    if (out != nullptr) {
      const std::array<Value, 2> fields{current_value, right_value};
      current_value = make_ctor_value(vm, ctor_name, fields, location);
      *out = current_value;
      register_value(current_value, current_node);
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), right_warnings.begin(), right_warnings.end());
      }
    }
  }
  node = current_node;
  if (out != nullptr) {
    *out = current_value;
  }
  return true;
}

bool Parser::parse_quote_expression(VM& vm, std::uint32_t& node, Value* out,
                                    std::vector<Value>* warnings) {
  if (at_end() || (peek() != '@' && peek() != '~')) {
    return false;
  }
  const std::size_t start = position;
  const bool is_quote = peek() == '@';
  const std::string_view kind = is_quote ? "quote" : "unquote";
  advance(1);
  if (!at_end() && peek() == '{') {
    advance(1);
    std::vector<std::uint32_t> child_nodes;
    std::vector<Value> statement_values;
    GCRoot statement_values_root(vm.heap, &statement_values);
    std::vector<Value> collected_warnings;
    GCRoot collected_warnings_root(vm.heap, &collected_warnings);
    while (true) {
      skip_ws();
      if (at_end()) {
        fail(std::string(kind) + ": expected '}'");
        return false;
      }
      if (peek() == '}') {
        advance(1);
        break;
      }
      const std::size_t statement_start_pos = position;
      std::uint32_t statement_node = 0;
      Value statement_value = Value::nil();
      GCRoot statement_value_root(vm.heap, &statement_value);
      std::vector<Value> statement_warnings;
      GCRoot statement_warnings_root(vm.heap, &statement_warnings);
      if (parse_statement(vm, statement_node, out != nullptr ? &statement_value : nullptr,
                          out != nullptr ? &statement_warnings : nullptr)) {
        child_nodes.push_back(statement_node);
        if (out != nullptr && drafts.at(statement_node).kind != NodeKind::COMMENT) {
          statement_values.push_back(statement_value);
          collected_warnings.insert(collected_warnings.end(), statement_warnings.begin(),
                                    statement_warnings.end());
        }
        continue;
      }
      const std::string message = failure ? failure->message : std::string("invalid statement");
      const std::size_t failure_position = failure ? failure->position : statement_start_pos;
      const bool has_failure_span = failure && failure->has_span;
      const std::size_t failure_span_start = has_failure_span ? failure->span_start : 0;
      const std::size_t failure_span_end = has_failure_span ? failure->span_end : 0;
      clear_failure();
      std::size_t target =
          std::min(std::max(failure_position, statement_start_pos + 1), source.size());
      if (target > position) {
        advance(target - position);
      }
      while (!at_end() && peek() != '\n' && peek() != '\r' && peek() != '}' &&
             !(beginning_of_line && marker_length())) {
        advance(1);
      }
      add_diagnostic(has_failure_span ? failure_span_start : statement_start_pos,
                     has_failure_span ? failure_span_end : position, DiagnosticSeverity::ERROR,
                     message);
      const std::uint32_t error_node =
          add_node(NodeKind::ERROR, statement_start_pos, position, {}, message, flags::DIAGNOSTIC);
      child_nodes.push_back(error_node);
      if (out != nullptr) {
        Value error_value =
            make_error_value(vm, message, make_location(statement_start_pos, position));
        register_value(error_value, error_node);
        statement_values.push_back(error_value);
      }
    }
    node = add_node(is_quote ? NodeKind::QUOTE_EXPRESSION : NodeKind::UNQUOTE_EXPRESSION, start,
                    position, {}, is_quote ? "@" : "~", 0, std::move(child_nodes));
    if (out != nullptr) {
      const SourceLocation location = make_location(start, position);
      Value argument = Value::nil(location);
      if (statement_values.size() == 1) {
        argument = statement_values.front();
      } else {
        argument = make_ctor_value(vm, "do", statement_values, location);
      }
      GCRoot argument_root(vm.heap, &argument);
      const std::array<Value, 1> fields{argument};
      *out = make_ctor_value(vm, kind, fields, location);
      register_value(*out, node);
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), collected_warnings.begin(), collected_warnings.end());
      }
    }
    return true;
  }
  std::uint32_t child_node = 0;
  Value child_value = Value::nil();
  GCRoot child_value_root(vm.heap, &child_value);
  std::vector<Value> child_warnings;
  GCRoot child_warnings_root(vm.heap, &child_warnings);
  if (!parse_primary_expression(vm, child_node, out != nullptr ? &child_value : nullptr,
                                out != nullptr ? &child_warnings : nullptr, false)) {
    if (!failure) {
      fail(std::string(kind) + ": expected a primary expression");
    }
    return false;
  }
  node = add_node(is_quote ? NodeKind::QUOTE_EXPRESSION : NodeKind::UNQUOTE_EXPRESSION, start,
                  position, {}, is_quote ? "@" : "~", 0, {child_node});
  if (out != nullptr) {
    const std::array<Value, 1> fields{child_value};
    *out = make_ctor_value(vm, kind, fields, make_location(start, position));
    register_value(*out, node);
    if (warnings != nullptr) {
      warnings->insert(warnings->end(), child_warnings.begin(), child_warnings.end());
    }
  }
  return true;
}

bool Parser::parse_primary_expression(VM& vm, std::uint32_t& node, Value* out,
                                      std::vector<Value>* warnings, bool allow_trailing_body) {
  if (at_end()) {
    return false;
  }
  const CursorState saved = save_state();
  std::uint32_t match_node = 0;
  Value match_value = Value::nil();
  GCRoot match_value_root(vm.heap, &match_value);
  std::vector<Value> match_warnings;
  GCRoot match_warnings_root(vm.heap, &match_warnings);
  if (parse_match_expression(vm, match_node, out != nullptr ? &match_value : nullptr,
                             out != nullptr ? &match_warnings : nullptr)) {
    node = match_node;
    if (out != nullptr) {
      *out = match_value;
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), match_warnings.begin(), match_warnings.end());
      }
    }
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  const std::size_t start = position;
  const char c = peek();
  if (c == '|') {
    std::uint32_t body_node = 0;
    std::vector<Value> statement_values;
    GCRoot statement_values_root(vm.heap, &statement_values);
    ParsedParameters body_parameters;
    {
      DepthGuard depth_guard(body_depth);
      if (!parse_body(vm, body_node, out != nullptr ? &statement_values : nullptr, true,
                      &body_parameters)) {
        restore_state(saved);
        return false;
      }
    }
    if (!body_parameters.present) {
      fail("block: expected arguments");
      restore_state(saved);
      return false;
    }
    node = body_node;
    if (out != nullptr) {
      *out = make_body_value(vm, statement_values, body_parameters, make_location(start, position));
      register_value(*out, node);
    }
    return true;
  }
  if (c == '@' || c == '~') {
    if (parse_quote_expression(vm, node, out, warnings)) {
      return true;
    }
    restore_state(saved);
    return false;
  }
  if (c == '{') {
    advance(1);
    skip_ws();
    std::uint32_t statement_node = 0;
    Value statement_value = Value::nil();
    GCRoot statement_value_root(vm.heap, &statement_value);
    std::vector<Value> statement_warnings;
    GCRoot statement_warnings_root(vm.heap, &statement_warnings);
    {
      DepthGuard depth_guard(body_depth);
      if (!parse_statement(vm, statement_node, out != nullptr ? &statement_value : nullptr,
                           out != nullptr ? &statement_warnings : nullptr) ||
          statement_node == 0) {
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
    node = add_node(NodeKind::BLOCK_EXPRESSION, start, position, {}, "{}", 0, {statement_node});
    if (out != nullptr) {
      statement_value.source = make_location(start, position);
      *out = statement_value;
      register_value(*out, node);
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), statement_warnings.begin(), statement_warnings.end());
      }
    }
    return true;
  }
  if (c == '(') {
    advance(1);
    skip_ws();
    std::uint32_t inner_node = 0;
    Value inner_value = Value::nil();
    GCRoot inner_value_root(vm.heap, &inner_value);
    std::vector<Value> inner_warnings;
    GCRoot inner_warnings_root(vm.heap, &inner_warnings);
    if (!parse_expression_impl(vm, inner_node, out != nullptr ? &inner_value : nullptr,
                               out != nullptr ? &inner_warnings : nullptr, allow_trailing_body, 0,
                               false) ||
        inner_node == 0) {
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
    node = add_node(NodeKind::GROUPED_EXPRESSION, start, position, {}, "()", 0, {inner_node});
    if (out != nullptr) {
      inner_value.source = make_location(start, position);
      *out = inner_value;
      register_value(*out, node);
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), inner_warnings.begin(), inner_warnings.end());
      }
    }
    return true;
  }
  if (c == '"') {
    if (!parse_string_value(vm, node, out)) {
      fail("string: invalid literal");
      restore_state(saved);
      return false;
    }
    return true;
  }
  if (c == '\'') {
    if (!parse_char_literal(node, out)) {
      if (!failure) {
        fail("char: invalid literal");
      }
      restore_state(saved);
      return false;
    }
    return true;
  }
  if (c == '+' || c == '-' || is_digit(c)) {
    if (!parse_number(vm, node, out, warnings)) {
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
  std::vector<std::uint32_t> arg_nodes;
  std::vector<Value> arg_values;
  GCRoot arg_values_root(vm.heap, &arg_values);
  std::vector<Value> arg_warnings;
  GCRoot arg_warnings_root(vm.heap, &arg_warnings);
  bool has_parens = false;
  if (!at_end() && peek() == '(') {
    has_parens = true;
    advance(1);
    skip_ws();
    if (!at_end() && peek() == ')') {
      advance(1);
    } else {
      while (true) {
        const std::size_t argument_start = position;
        const bool spliced = remaining().starts_with("..");
        if (spliced) {
          advance(2);
          skip_ws();
        }
        std::uint32_t argument_node = 0;
        Value argument_value = Value::nil();
        GCRoot argument_value_root(vm.heap, &argument_value);
        std::vector<Value> argument_warnings;
        GCRoot argument_warnings_root(vm.heap, &argument_warnings);
        if (!parse_expression_impl(vm, argument_node, out != nullptr ? &argument_value : nullptr,
                                   out != nullptr ? &argument_warnings : nullptr, true, 0, false) ||
            argument_node == 0) {
          if (!failure) {
            fail(spliced ? "call: expected an expression after '..'"
                         : "call: expected an argument");
          }
          restore_state(saved);
          return false;
        }
        if (spliced) {
          const SourceLocation splice_location = make_location(argument_start, position);
          argument_node = add_node(NodeKind::SPLICE_EXPRESSION, argument_start, position, {}, "..",
                                   0, {argument_node});
          if (out != nullptr) {
            const std::array<Value, 1> fields{argument_value};
            argument_value = make_ctor_value(vm, "splice", fields, splice_location);
          }
        }
        arg_nodes.push_back(argument_node);
        if (out != nullptr) {
          arg_values.push_back(argument_value);
          arg_warnings.insert(arg_warnings.end(), argument_warnings.begin(),
                              argument_warnings.end());
        }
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
  const CursorState before_body = save_state();
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  bool has_body = false;
  std::uint32_t trailing_node = 0;
  if (allow_trailing_body && !at_end() &&
      (peek() == '{' || (peek() == '|' && !remaining().starts_with("|>")))) {
    has_body = true;
    std::uint32_t body_node = 0;
    std::vector<Value> statement_values;
    GCRoot statement_values_root(vm.heap, &statement_values);
    ParsedParameters body_parameters;
    if (!parse_body(vm, body_node, out != nullptr ? &statement_values : nullptr, true,
                    &body_parameters)) {
      restore_state(saved);
      return false;
    }
    trailing_node =
        add_node(NodeKind::TRAILING_BODY, drafts[body_node].start, drafts[body_node].end, {}, "{}",
                 body_parameters.present ? flags::ARGUMENT : 0u, drafts[body_node].children);
    if (out != nullptr && (!statement_values.empty() || body_parameters.present)) {
      Value block_value =
          make_body_value(vm, statement_values, body_parameters, make_location(start, position));
      GCRoot block_value_root(vm.heap, &block_value);
      register_value(block_value, trailing_node);
      arg_values.push_back(block_value);
    }
  } else {
    restore_state(before_body);
  }
  if (!has_parens && !has_body) {
    node = add_node(NodeKind::VARIABLE_EXPRESSION, start, name_end, *name,
                    std::string_view(source).substr(start, name_end - start));
    if (out != nullptr) {
      *out = Value::from_symbol(vm.intern(*name), make_location(start, name_end));
      register_value(*out, node);
    }
    return true;
  }
  if (trailing_node != 0) {
    arg_nodes.push_back(trailing_node);
  }
  node =
      add_node(NodeKind::CALL_EXPRESSION, start, position, *name,
               std::string_view(source).substr(start, name_end - start), 0, std::move(arg_nodes));
  if (out != nullptr) {
    *out = make_ctor_value(vm, *name, arg_values, make_location(start, position));
    register_value(*out, node);
    if (warnings != nullptr) {
      warnings->insert(warnings->end(), arg_warnings.begin(), arg_warnings.end());
    }
  }
  return true;
}

}
}
}

namespace hazar {
namespace cst {
namespace {

bool Parser::parse_comment(std::uint32_t& node) {
  if (at_end() || peek() != '#') {
    return false;
  }
  const std::size_t start = position;
  std::size_t content_end = start + 1;
  while (content_end < source.size() && source[content_end] != '\n' &&
         source[content_end] != '\r') {
    ++content_end;
  }
  const std::string_view text(source.data() + start + 1, content_end - start - 1);
  while (!at_end() && peek() != '\n') {
    advance(1);
  }
  if (!at_end() && peek() == '\n') {
    advance(1);
  }
  node = add_node(NodeKind::COMMENT, start, position, {}, text);
  return true;
}

bool Parser::parse_let_statement(VM& vm, std::uint32_t& node, Value* out,
                                 std::vector<Value>* warnings) {
  const CursorState saved = save_state();
  if (!remaining().starts_with("let") || position + 3 >= source.size() ||
      !is_ws(source[position + 3])) {
    return false;
  }
  advance(3);
  skip_ws();
  struct LetName {
    std::string name;
    std::size_t start = 0;
    std::size_t end = 0;
  };
  std::vector<LetName> names;
  while (true) {
    const std::size_t name_start = position;
    auto name = parse_name();
    if (!name) {
      fail("let: expected a name");
      restore_state(saved);
      return false;
    }
    const std::size_t name_end = position;
    for (const LetName& existing : names) {
      if (existing.name == *name) {
        fail("let: duplicate binding name");
        restore_state(saved);
        return false;
      }
    }
    names.push_back(LetName{std::move(*name), name_start, name_end});
    skip_ws();
    if (!at_end() && peek() == ',') {
      advance(1);
      skip_ws();
      continue;
    }
    break;
  }
  if (at_end() || peek() != '=') {
    fail("let: expected '='");
    restore_state(saved);
    return false;
  }
  advance(1);
  skip_ws();
  std::uint32_t expression_node = 0;
  Value expression_value = Value::nil();
  GCRoot expression_value_root(vm.heap, &expression_value);
  std::vector<Value> expression_warnings;
  GCRoot expression_warnings_root(vm.heap, &expression_warnings);
  if (!parse_expression(vm, expression_node, out != nullptr ? &expression_value : nullptr,
                        out != nullptr ? &expression_warnings : nullptr) ||
      expression_node == 0) {
    if (!failure) {
      fail("let: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  if (names.size() == 1) {
    const LetName& name = names.front();
    const SourceLocation name_location = make_location(name.start, name.end);
    node = add_node(NodeKind::LET_STATEMENT, saved.position, position, name.name,
                    std::string_view(source).substr(name.start, name.end - name.start), 0,
                    {expression_node});
    if (out != nullptr) {
      const Value name_value = Value::from_symbol(vm.intern(name.name), name_location);
      const std::array<Value, 2> fields{name_value, expression_value};
      *out = make_ctor_value(vm, "let", fields, location);
      register_value(*out, node);
      if (warnings != nullptr) {
        warnings->insert(warnings->end(), expression_warnings.begin(), expression_warnings.end());
      }
    }
    return true;
  }
  std::vector<std::uint32_t> binding_nodes;
  for (const LetName& name : names) {
    binding_nodes.push_back(
        add_node(NodeKind::LET_BINDING, name.start, name.end, name.name,
                 std::string_view(source).substr(name.start, name.end - name.start)));
  }
  binding_nodes.push_back(expression_node);
  node = add_node(NodeKind::LET_STATEMENT, saved.position, position, {}, {}, 0,
                  std::move(binding_nodes));
  if (out != nullptr) {
    std::vector<Value> fields;
    GCRoot fields_root(vm.heap, &fields);
    fields.reserve(names.size() + 1);
    for (const LetName& name : names) {
      fields.push_back(
          Value::from_symbol(vm.intern(name.name), make_location(name.start, name.end)));
    }
    fields.push_back(expression_value);
    *out = make_ctor_value(vm, "let", fields, location);
    register_value(*out, node);
    if (warnings != nullptr) {
      warnings->insert(warnings->end(), expression_warnings.begin(), expression_warnings.end());
    }
  }
  return true;
}

bool Parser::parse_parameter_list(VM& vm, char closing, std::string_view context,
                                  ParsedParameters& out) {
  out = ParsedParameters{};
  const std::string end_error =
      std::string(context) + ": expected '" + std::string(1, closing) + "'";
  const std::string separator_error =
      std::string(context) + ": expected ',' or '" + std::string(1, closing) + "'";
  if (!at_end() && peek() == closing) {
    advance(1);
    return true;
  }
  bool in_optional = false;
  while (true) {
    if (remaining().starts_with("..")) {
      const std::size_t rest_start = position;
      advance(2);
      out.has_rest = true;
      skip_ws();
      std::string parsed_rest_name;
      bool has_name = false;
      if (!at_end() && peek() != closing) {
        auto parsed_rest = parse_name();
        if (!parsed_rest) {
          fail(std::string(context) + ": expected a rest argument name");
          return false;
        }
        parsed_rest_name = std::move(*parsed_rest);
        has_name = true;
        out.rest_name = vm.intern(parsed_rest_name);
      }
      const std::size_t rest_end = position;
      skip_ws();
      if (at_end() || peek() != closing) {
        fail(end_error);
        return false;
      }
      out.entries.push_back(
          ParsedParameter{parsed_rest_name, rest_start, rest_end, false, true, !has_name});
      advance(1);
      break;
    }
    const std::size_t parameter_start = position;
    auto parameter = parse_name();
    if (!parameter) {
      fail(std::string(context) + ": expected an argument name");
      return false;
    }
    bool is_optional = false;
    if (!at_end() && peek() == '?') {
      advance(1);
      is_optional = true;
      in_optional = true;
    }
    if (in_optional && !is_optional) {
      fail(std::string(context) + ": required argument after optional argument");
      return false;
    }
    const std::size_t parameter_end = position;
    const SymbolId symbol = vm.intern(*parameter);
    (is_optional ? out.optional : out.required).push_back(symbol);
    out.entries.push_back(
        ParsedParameter{*parameter, parameter_start, parameter_end, is_optional, false, false});
    skip_ws();
    if (at_end()) {
      fail(end_error);
      return false;
    }
    if (peek() == ',') {
      advance(1);
      skip_ws();
      continue;
    }
    if (peek() == closing) {
      advance(1);
      break;
    }
    fail(separator_error);
    return false;
  }
  std::vector<SymbolId> parameters = out.required;
  parameters.insert(parameters.end(), out.optional.begin(), out.optional.end());
  if (out.rest_name) {
    parameters.push_back(*out.rest_name);
  }
  for (std::size_t i = 0; i < parameters.size(); ++i) {
    for (std::size_t j = i + 1; j < parameters.size(); ++j) {
      if (parameters[i] == parameters[j]) {
        fail(std::string(context) + ": duplicate argument name");
        return false;
      }
    }
  }
  return true;
}

Value Parser::make_body_value(VM& vm, const std::vector<Value>& statements,
                              const ParsedParameters& parameters, SourceLocation location) {
  Value block = make_ctor_value(vm, "block", statements, location);
  if (!parameters.present) {
    return block;
  }
  GCRoot block_root(vm.heap, &block);
  std::vector<Value> required_values;
  for (const SymbolId symbol : parameters.required) {
    required_values.push_back(Value::from_symbol(symbol));
  }
  Value required_array = make_ctor_value(vm, "array", required_values, location);
  GCRoot required_array_root(vm.heap, &required_array);
  std::vector<Value> optional_values;
  for (const SymbolId symbol : parameters.optional) {
    optional_values.push_back(Value::from_symbol(symbol));
  }
  Value optional_array = make_ctor_value(vm, "array", optional_values, location);
  GCRoot optional_array_root(vm.heap, &optional_array);
  Value rest_value = Value::nil(location);
  if (!parameters.has_rest) {
    rest_value = Value::nil(location);
  } else if (parameters.rest_name) {
    rest_value = Value::from_symbol(*parameters.rest_name, location);
  } else {
    rest_value = Value::from_bool(true, location);
  }
  std::array<Value, 4> fields{required_array, optional_array, rest_value, block};
  return make_ctor_value(vm, "argblock", fields, location);
}

bool Parser::parse_fun_statement(VM& vm, std::uint32_t& node, Value* out,
                                 std::vector<Value>* warnings) {
  (void)warnings;
  const CursorState saved = save_state();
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
  const std::size_t list_start = position;
  advance(1);
  skip_ws();
  ParsedParameters parameters;
  if (!parse_parameter_list(vm, ')', "fun", parameters)) {
    restore_state(saved);
    return false;
  }
  const std::size_t list_end = position;
  while (!at_end() && (peek() == ' ' || peek() == '\t')) {
    advance(1);
  }
  if (at_end() || peek() != '{') {
    fail("fun: expected a body");
    restore_state(saved);
    return false;
  }
  std::uint32_t body_node = 0;
  std::vector<Value> statement_values;
  GCRoot statement_values_root(vm.heap, &statement_values);
  ParsedParameters body_parameters;
  if (!parse_body(vm, body_node, out != nullptr ? &statement_values : nullptr, false,
                  &body_parameters)) {
    restore_state(saved);
    return false;
  }
  std::vector<std::uint32_t> parameter_children;
  for (const ParsedParameter& parameter : parameters.entries) {
    const std::uint32_t parameter_flags = (parameter.rest ? flags::REST : 0u) |
                                          (parameter.optional ? flags::OPTIONAL : 0u) |
                                          (parameter.unnamed ? flags::UNNAMED : 0u);
    parameter_children.push_back(
        add_node(NodeKind::PARAMETER, parameter.start, parameter.end, parameter.name,
                 std::string_view(source).substr(parameter.start, parameter.end - parameter.start),
                 parameter_flags));
  }
  const std::uint32_t list_node = add_node(NodeKind::PARAMETER_LIST, list_start, list_end, {}, "()",
                                           0, std::move(parameter_children));
  const SourceLocation location = make_location(saved.position, position);
  const SourceLocation name_location = make_location(name_start, name_end);
  node = add_node(is_macro ? NodeKind::MACRO_DECLARATION : NodeKind::FUNCTION_DECLARATION,
                  saved.position, position, *name,
                  std::string_view(source).substr(name_start, name_end - name_start), 0,
                  {list_node, body_node});
  if (out != nullptr) {
    std::vector<Value> required_values;
    for (const SymbolId symbol : parameters.required) {
      required_values.push_back(Value::from_symbol(symbol));
    }
    Value required_array = make_ctor_value(vm, "array", required_values, location);
    GCRoot required_array_root(vm.heap, &required_array);
    std::vector<Value> optional_values;
    for (const SymbolId symbol : parameters.optional) {
      optional_values.push_back(Value::from_symbol(symbol));
    }
    Value optional_array = make_ctor_value(vm, "array", optional_values, location);
    GCRoot optional_array_root(vm.heap, &optional_array);
    Value rest_value = Value::nil(location);
    if (!parameters.has_rest) {
      rest_value = Value::nil(location);
    } else if (parameters.rest_name) {
      rest_value = Value::from_symbol(*parameters.rest_name, location);
    } else {
      rest_value = Value::from_bool(true, location);
    }
    Value block_value = make_ctor_value(vm, "block", statement_values, location);
    GCRoot block_value_root(vm.heap, &block_value);
    register_value(block_value, body_node);
    std::vector<Value> fields;
    fields.push_back(Value::from_symbol(vm.intern(*name), name_location));
    fields.push_back(required_array);
    fields.push_back(optional_array);
    fields.push_back(rest_value);
    fields.push_back(block_value);
    *out = make_ctor_value(vm, is_macro ? "defmacro" : "defun", fields, location);
    register_value(*out, node);
  }
  return true;
}

bool Parser::parse_type_statement(VM& vm, std::uint32_t& node, Value* out,
                                  std::vector<Value>* warnings) {
  (void)warnings;
  const CursorState saved = save_state();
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
  const std::size_t list_start = position;
  advance(1);
  skip_ws();
  struct TypeFieldInfo {
    std::string name;
    std::optional<std::string> hint;
    bool optional = false;
    bool rest = false;
    bool unnamed = false;
    std::size_t node = 0;
  };
  std::vector<TypeFieldInfo> required;
  std::vector<TypeFieldInfo> optional;
  std::string rest_name;
  bool has_rest_name = false;
  bool has_rest = false;
  if (!at_end() && peek() == ')') {
    advance(1);
  } else {
    bool in_optional = false;
    while (true) {
      if (remaining().starts_with("..")) {
        const std::size_t rest_start = position;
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
          rest_name = std::move(*parsed_rest);
          has_rest_name = true;
        }
        const std::size_t rest_end = position;
        const std::uint32_t rest_node =
            add_node(NodeKind::TYPE_FIELD, rest_start, rest_end, rest_name,
                     std::string_view(source).substr(rest_start, rest_end - rest_start),
                     flags::REST | (has_rest_name ? 0u : flags::UNNAMED));
        required.push_back(
            TypeFieldInfo{rest_name, std::nullopt, false, true, !has_rest_name, rest_node});
        skip_ws();
        if (at_end() || peek() != ')') {
          fail("type: expected ')'");
          restore_state(saved);
          return false;
        }
        advance(1);
        break;
      }
      const std::size_t field_start = position;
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
      std::optional<std::string> hint;
      std::string_view hint_text;
      if (!at_end() && peek() == ':') {
        advance(1);
        skip_ws();
        const std::size_t hint_start = position;
        auto hint_name = parse_name();
        if (!hint_name) {
          fail("type: expected a type hint");
          restore_state(saved);
          return false;
        }
        hint_text = std::string_view(source).substr(hint_start, position - hint_start);
        hint = std::move(*hint_name);
      }
      const std::size_t field_end = position;
      std::uint32_t field_flags = is_optional ? flags::OPTIONAL : 0u;
      const std::uint32_t field_node = add_node(NodeKind::TYPE_FIELD, field_start, field_end,
                                                *field_name, hint_text, field_flags);
      TypeFieldInfo info{*field_name, hint, is_optional, false, false, field_node};
      (is_optional ? optional : required).push_back(std::move(info));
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
  const std::size_t list_end = position;
  std::vector<std::string> field_names;
  for (const TypeFieldInfo& field : required) {
    if (!field.rest && !field.unnamed) {
      field_names.push_back(field.name);
    }
  }
  for (const TypeFieldInfo& field : optional) {
    field_names.push_back(field.name);
  }
  if (has_rest_name) {
    field_names.push_back(rest_name);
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
  std::vector<std::uint32_t> field_children;
  field_children.reserve(required.size() + optional.size());
  bool rest_node_taken = false;
  for (const TypeFieldInfo& field : required) {
    if (field.rest && !rest_node_taken) {
      rest_node_taken = true;
    }
    field_children.push_back(field.node);
  }
  for (const TypeFieldInfo& field : optional) {
    field_children.push_back(field.node);
  }
  std::vector<TypeFieldInfo> ordered_required;
  for (const TypeFieldInfo& field : required) {
    if (!field.rest) {
      ordered_required.push_back(field);
    }
  }
  const std::uint32_t list_node = add_node(NodeKind::TYPE_FIELD_LIST, list_start, list_end, {},
                                           "()", 0, std::move(field_children));
  const SourceLocation location = make_location(saved.position, position);
  const SourceLocation name_location = make_location(name_start, name_end);
  node =
      add_node(NodeKind::TYPE_DECLARATION, saved.position, position, *name,
               std::string_view(source).substr(name_start, name_end - name_start), 0, {list_node});
  if (out != nullptr) {
    auto make_descriptor_array = [&](const std::vector<TypeFieldInfo>& entries) {
      std::vector<Value> descriptors;
      GCRoot descriptors_root(vm.heap, &descriptors);
      for (const TypeFieldInfo& field : entries) {
        const Value name_value = Value::from_symbol(vm.intern(field.name));
        const Value hint_value =
            field.hint ? Value::from_symbol(vm.intern(*field.hint)) : Value::nil();
        const std::array<Value, 2> parts{name_value, hint_value};
        descriptors.push_back(make_ctor_value(vm, "array", parts, location));
      }
      return make_ctor_value(vm, "array", descriptors, location);
    };
    Value required_array = make_descriptor_array(ordered_required);
    GCRoot required_array_root(vm.heap, &required_array);
    Value optional_array = make_descriptor_array(optional);
    GCRoot optional_array_root(vm.heap, &optional_array);
    Value rest_value = Value::nil(location);
    if (!has_rest) {
      rest_value = Value::nil(location);
    } else if (has_rest_name) {
      rest_value = Value::from_symbol(vm.intern(rest_name), location);
    } else {
      rest_value = Value::from_bool(true, location);
    }
    std::vector<Value> fields;
    fields.push_back(Value::from_symbol(vm.intern(*name), name_location));
    fields.push_back(required_array);
    fields.push_back(optional_array);
    fields.push_back(rest_value);
    *out = make_ctor_value(vm, "type", fields, location);
    register_value(*out, node);
  }
  return true;
}

bool Parser::parse_assignment_statement(VM& vm, std::uint32_t& node, Value* out,
                                        std::vector<Value>* warnings) {
  const CursorState saved = save_state();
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
  std::uint32_t expression_node = 0;
  Value expression_value = Value::nil();
  GCRoot expression_value_root(vm.heap, &expression_value);
  std::vector<Value> expression_warnings;
  GCRoot expression_warnings_root(vm.heap, &expression_warnings);
  if (!parse_expression(vm, expression_node, out != nullptr ? &expression_value : nullptr,
                        out != nullptr ? &expression_warnings : nullptr) ||
      expression_node == 0) {
    if (!failure) {
      fail("assignment: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const SourceLocation name_location = make_location(name_start, name_end);
  node = add_node(NodeKind::ASSIGNMENT_STATEMENT, saved.position, position, *name,
                  std::string_view(source).substr(name_start, name_end - name_start), 0,
                  {expression_node});
  if (out != nullptr) {
    const Value name_value = Value::from_symbol(vm.intern(*name), name_location);
    const std::array<Value, 2> fields{name_value, expression_value};
    *out = make_ctor_value(vm, "set", fields, location);
    register_value(*out, node);
    if (warnings != nullptr) {
      warnings->insert(warnings->end(), expression_warnings.begin(), expression_warnings.end());
    }
  }
  return true;
}

bool Parser::parse_emit_statement(VM& vm, std::uint32_t& node, Value* out,
                                  std::vector<Value>* warnings) {
  if (!remaining().starts_with("emit")) {
    return false;
  }
  const CursorState saved = save_state();
  if (position + 4 >= source.size() || !is_ws(source[position + 4])) {
    return false;
  }
  advance(4);
  skip_ws();
  std::uint32_t expression_node = 0;
  Value expression_value = Value::nil();
  GCRoot expression_value_root(vm.heap, &expression_value);
  std::vector<Value> expression_warnings;
  GCRoot expression_warnings_root(vm.heap, &expression_warnings);
  if (!parse_expression(vm, expression_node, out != nullptr ? &expression_value : nullptr,
                        out != nullptr ? &expression_warnings : nullptr) ||
      expression_node == 0) {
    if (!failure) {
      fail("emit: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  node = add_node(NodeKind::EMIT_STATEMENT, saved.position, position, {}, "emit", 0,
                  {expression_node});
  if (out != nullptr) {
    const std::array<Value, 1> fields{expression_value};
    *out = make_ctor_value(vm, "emit", fields, location);
    register_value(*out, node);
    if (warnings != nullptr) {
      warnings->insert(warnings->end(), expression_warnings.begin(), expression_warnings.end());
    }
  }
  return true;
}

bool Parser::parse_throw_statement(VM& vm, std::uint32_t& node, Value* out,
                                   std::vector<Value>* warnings) {
  if (!remaining().starts_with("throw")) {
    return false;
  }
  const CursorState saved = save_state();
  if (position + 5 >= source.size() || !is_ws(source[position + 5])) {
    return false;
  }
  advance(5);
  skip_ws();
  std::uint32_t expression_node = 0;
  Value expression_value = Value::nil();
  GCRoot expression_value_root(vm.heap, &expression_value);
  std::vector<Value> expression_warnings;
  GCRoot expression_warnings_root(vm.heap, &expression_warnings);
  if (!parse_expression(vm, expression_node, out != nullptr ? &expression_value : nullptr,
                        out != nullptr ? &expression_warnings : nullptr) ||
      expression_node == 0) {
    if (!failure) {
      fail("throw: expected an expression");
    }
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  node = add_node(NodeKind::THROW_STATEMENT, saved.position, position, {}, "throw", 0,
                  {expression_node});
  if (out != nullptr) {
    const std::array<Value, 1> fields{expression_value};
    *out = make_ctor_value(vm, "throw", fields, location);
    register_value(*out, node);
    if (warnings != nullptr) {
      warnings->insert(warnings->end(), expression_warnings.begin(), expression_warnings.end());
    }
  }
  return true;
}

bool Parser::parse_exit_statement(VM& vm, std::uint32_t& node, Value* out) {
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
  const CursorState saved = save_state();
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
    node = add_node(NodeKind::EXIT_STATEMENT, saved.position, position, {}, "exit");
    if (out != nullptr) {
      *out = make_ctor_value(vm, "exit", {}, location);
      register_value(*out, node);
    }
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
  const std::size_t name_start = position;
  auto name = parse_name();
  if (!name) {
    fail("exit: expected a name");
    restore_state(saved);
    return false;
  }
  const std::size_t name_end = position;
  const SourceLocation location = make_location(saved.position, position);
  const Value name_value = Value::from_symbol(vm.intern(*name), location);
  node = add_node(NodeKind::EXIT_STATEMENT, saved.position, position, *name,
                  std::string_view(source).substr(name_start, name_end - name_start),
                  dynamic ? flags::DYNAMIC : 0u);
  if (out != nullptr) {
    if (dynamic) {
      const std::array<Value, 2> fields{name_value, Value::from_bool(true)};
      *out = make_ctor_value(vm, "exit", fields, location);
    } else {
      const std::array<Value, 1> fields{name_value};
      *out = make_ctor_value(vm, "exit", fields, location);
    }
    register_value(*out, node);
  }
  return true;
}

bool Parser::parse_label_statement(VM& vm, std::uint32_t& node, Value* out,
                                   std::vector<Value>* warnings) {
  (void)warnings;
  const CursorState saved = save_state();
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
  std::uint32_t body_node = 0;
  std::vector<Value> statement_values;
  GCRoot statement_values_root(vm.heap, &statement_values);
  ParsedParameters body_parameters;
  if (!parse_body(vm, body_node, out != nullptr ? &statement_values : nullptr, true,
                  &body_parameters)) {
    restore_state(saved);
    return false;
  }
  const SourceLocation location = make_location(saved.position, position);
  const SourceLocation body_location = make_location(body_start, position);
  const SourceLocation name_location = make_location(name_start, name_end);
  node =
      add_node(NodeKind::LABEL_STATEMENT, saved.position, position, *name,
               std::string_view(source).substr(name_start, name_end - name_start), 0, {body_node});
  if (out != nullptr) {
    Value body_value = make_body_value(vm, statement_values, body_parameters, body_location);
    GCRoot body_value_root(vm.heap, &body_value);
    register_value(body_value, body_node);
    const Value name_value = Value::from_symbol(vm.intern(*name), name_location);
    const std::array<Value, 2> fields{name_value, body_value};
    *out = make_ctor_value(vm, "label", fields, location);
    register_value(*out, node);
  }
  return true;
}

bool Parser::parse_body(VM& vm, std::uint32_t& node, std::vector<Value>* statement_values,
                        bool allow_args, ParsedParameters* parameters) {
  GCRoot statement_values_root(vm.heap, statement_values);
  DepthGuard depth_guard(body_depth);
  if (parameters != nullptr) {
    *parameters = ParsedParameters{};
  }
  if (at_end()) {
    fail("expected a body");
    return false;
  }
  const std::size_t start = position;
  ParsedParameters local_parameters;
  ParsedParameters& parsed = parameters != nullptr ? *parameters : local_parameters;
  std::uint32_t parameter_list_node = 0;
  if (allow_args && !at_end() && peek() == '|') {
    const std::size_t list_start = position;
    advance(1);
    skip_ws();
    if (!parse_parameter_list(vm, '|', "block", parsed)) {
      return false;
    }
    parsed.present = true;
    std::vector<std::uint32_t> parameter_children;
    for (const ParsedParameter& parameter : parsed.entries) {
      const std::uint32_t parameter_flags = (parameter.rest ? flags::REST : 0u) |
                                            (parameter.optional ? flags::OPTIONAL : 0u) |
                                            (parameter.unnamed ? flags::UNNAMED : 0u);
      parameter_children.push_back(add_node(
          NodeKind::PARAMETER, parameter.start, parameter.end, parameter.name,
          std::string_view(source).substr(parameter.start, parameter.end - parameter.start),
          parameter_flags));
    }
    parameter_list_node = add_node(NodeKind::PARAMETER_LIST, list_start, position, {}, "||", 0,
                                   std::move(parameter_children));
    skip_ws();
  }
  if (at_end() || peek() != '{') {
    fail("expected a body");
    return false;
  }
  advance(1);
  std::vector<std::uint32_t> children;
  if (parameter_list_node != 0) {
    children.push_back(parameter_list_node);
  }
  while (true) {
    skip_ws();
    if (at_end()) {
      fail("unterminated body");
      return false;
    }
    if (peek() == '}') {
      advance(1);
      node = add_node(parsed.present ? NodeKind::ARG_BLOCK : NodeKind::BLOCK, start, position, {},
                      "{}", 0, std::move(children));
      return true;
    }
    const std::size_t statement_start_pos = position;
    std::uint32_t statement_node = 0;
    Value statement_value = Value::nil();
    GCRoot statement_value_root(vm.heap, &statement_value);
    std::vector<Value> statement_warnings;
    GCRoot statement_warnings_root(vm.heap, &statement_warnings);
    if (parse_statement(vm, statement_node,
                        statement_values != nullptr ? &statement_value : nullptr,
                        statement_values != nullptr ? &statement_warnings : nullptr)) {
      children.push_back(statement_node);
      if (statement_values != nullptr && drafts.at(statement_node).kind != NodeKind::COMMENT) {
        statement_values->push_back(statement_value);
        statement_values->insert(statement_values->end(), statement_warnings.begin(),
                                 statement_warnings.end());
      }
      continue;
    }
    const std::string message = failure ? failure->message : std::string("invalid statement");
    const std::size_t failure_position = failure ? failure->position : statement_start_pos;
    const bool has_failure_span = failure && failure->has_span;
    const std::size_t failure_span_start = has_failure_span ? failure->span_start : 0;
    const std::size_t failure_span_end = has_failure_span ? failure->span_end : 0;
    clear_failure();
    std::size_t target =
        std::min(std::max(failure_position, statement_start_pos + 1), source.size());
    if (target > position) {
      advance(target - position);
    }
    while (!at_end() && peek() != '\n' && peek() != '\r' && peek() != '}' &&
           !(beginning_of_line && marker_length())) {
      advance(1);
    }
    const std::size_t error_start = statement_start_pos;
    add_diagnostic(has_failure_span ? failure_span_start : error_start,
                   has_failure_span ? failure_span_end : position, DiagnosticSeverity::ERROR,
                   message);
    const std::uint32_t error_node =
        add_node(NodeKind::ERROR, error_start, position, {}, message, flags::DIAGNOSTIC);
    children.push_back(error_node);
    if (statement_values != nullptr) {
      Value error_value = make_error_value(vm, message, make_location(error_start, position));
      register_value(error_value, error_node);
      statement_values->push_back(std::move(error_value));
    }
  }
}

bool Parser::parse_statement(VM& vm, std::uint32_t& node, Value* out,
                             std::vector<Value>* warnings) {
  const CursorState saved = save_state();
  if (parse_assignment_statement(vm, node, out, warnings)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_let_statement(vm, node, out, warnings)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_fun_statement(vm, node, out, warnings)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_type_statement(vm, node, out, warnings)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_emit_statement(vm, node, out, warnings)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_throw_statement(vm, node, out, warnings)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_exit_statement(vm, node, out)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_label_statement(vm, node, out, warnings)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  if (parse_comment(node)) {
    return true;
  }
  if (failure) {
    restore_state(saved);
    return false;
  }
  restore_state(saved);
  std::uint32_t expression_node = 0;
  if (parse_expression(vm, expression_node, out, warnings) && expression_node != 0) {
    node = add_node(NodeKind::EXPRESSION_STATEMENT, saved.position, position, {}, {}, 0,
                    {expression_node});
    if (out != nullptr) {
      register_value(*out, node);
    }
    return true;
  }
  restore_state(saved);
  return false;
}

}
}
}

namespace hazar {
namespace cst {
namespace {

SourceLocation make_location(const Node& node) {
  const std::uint32_t start = node.span.start;
  const std::uint32_t end = node.span.end >= start ? node.span.end : start;
  SourceLocation location;
  location.source_id = 0;
  location.start = start > static_cast<std::uint32_t>(std::numeric_limits<std::uint32_t>::max())
                       ? std::numeric_limits<std::uint32_t>::max()
                       : start;
  const std::uint32_t offset = end - start;
  location.offset = offset > static_cast<std::uint32_t>(std::numeric_limits<std::uint16_t>::max())
                        ? std::numeric_limits<std::uint16_t>::max()
                        : static_cast<std::uint16_t>(offset);
  return location;
}

std::string node_message(const Cst& cst, const Node& node) {
  const std::string_view text = cst.text_of(node);
  if (!text.empty()) {
    return std::string(text);
  }
  const std::string_view name = cst.name_of(node);
  if (!name.empty()) {
    return std::string(name);
  }
  return "error";
}

struct Lowerer {
  const Cst& cst;
  VM& vm;

  const Node& node(NodeId id) const { return cst.nodes[id]; }

  std::span<const NodeId> children(const Node& n) const {
    if (n.child_count == 0) {
      return {};
    }
    return std::span<const NodeId>(cst.children.data() + n.first_child, n.child_count);
  }

  std::span<const NodeId> children(NodeId id) const { return children(node(id)); }

  Value make_ctor(std::string_view name, std::span<const Value> fields, SourceLocation location) {
    return vm.make_object(vm.intern(name), fields, location);
  }

  Value make_error(const std::string& message, SourceLocation location) {
    Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
    std::array<Value, 1> fields{message_value};
    return make_ctor("error", fields, location);
  }

  Value make_warn(const std::string& message, SourceLocation location) {
    Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
    std::array<Value, 1> fields{message_value};
    return make_ctor("warn", fields, location);
  }

  Value make_char_value(std::string_view text, SourceLocation location) {
    const utf8::Decoded decoded = utf8::decode(text, 0);
    if (!decoded.valid || decoded.length != text.size() || !utf8::is_scalar(decoded.codepoint)) {
      return Value::nil(location);
    }
    return Value::from_char(decoded.codepoint, location);
  }

  bool is_statement_node(const Node& n) const {
    switch (n.kind) {
    case NodeKind::LET_STATEMENT:
    case NodeKind::FUNCTION_DECLARATION:
    case NodeKind::MACRO_DECLARATION:
    case NodeKind::TYPE_DECLARATION:
    case NodeKind::ASSIGNMENT_STATEMENT:
    case NodeKind::EMIT_STATEMENT:
    case NodeKind::THROW_STATEMENT:
    case NodeKind::EXIT_STATEMENT:
    case NodeKind::LABEL_STATEMENT:
    case NodeKind::EXPRESSION_STATEMENT:
      return true;
    default:
      return false;
    }
  }

  void lower_document(std::vector<Value>& emissions) {
    if (cst.root == no_node || cst.root >= cst.nodes.size()) {
      return;
    }
    lower_content_children(children(cst.root), emissions);
  }

  void lower_content_children(std::span<const NodeId> ids, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    for (NodeId id : ids) {
      lower_content_node(id, emissions);
    }
  }

  void lower_content_node(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    switch (n.kind) {
    case NodeKind::PLAIN_TEXT: {
      emissions.push_back(
          Value::from_string(vm.heap.allocate_string(cst.text_of(n)), make_location(n)));
      return;
    }
    case NodeKind::LITERAL_BACKSLASH: {
      emissions.push_back(Value::from_string(vm.heap.allocate_string("\\"), make_location(n)));
      return;
    }
    case NodeKind::COMMENT:
      return;
    case NodeKind::STATEMENT_BLOCK:
      lower_statement_block(id, emissions);
      return;
    case NodeKind::EXPRESSION_ESCAPE: {
      std::vector<Value> values;
      GCRoot values_root(vm.heap, &values);
      lower_expression_escape(id, values);
      emissions.insert(emissions.end(), values.begin(), values.end());
      return;
    }
    case NodeKind::ERROR:
      emissions.push_back(make_error(node_message(cst, n), make_location(n)));
      return;
    case NodeKind::WRAPPING_ESCAPE:
    case NodeKind::INLINE_READER_ESCAPE:
    case NodeKind::BLOCK_READER_ESCAPE:
      lower_escape_node(id, emissions);
      return;
    default:
      if (is_statement_node(n)) {
        std::vector<Value> statement_values;
        GCRoot statement_values_root(vm.heap, &statement_values);
        lower_statement(id, statement_values);
        emissions.insert(emissions.end(), statement_values.begin(), statement_values.end());
        return;
      }
      lower_value_node(id, emissions);
      return;
    }
  }

  void lower_statement_block(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    std::vector<Value> contents;
    GCRoot contents_root(vm.heap, &contents);
    const bool quiet = (n.flags & flags::QUIET) != 0;

    for (NodeId child : children(n)) {
      const Node& c = node(child);
      if (c.kind == NodeKind::STATEMENT_MARKER) {
        for (NodeId flag_id : children(c)) {
          const Node& flag = node(flag_id);
          if (flag.kind != NodeKind::STATEMENT_FLAG) {
            continue;
          }
          if ((flag.flags & flags::DIAGNOSTIC) != 0) {
            std::string message = "Unused flag: ";
            message.append(cst.name_of(flag));
            contents.push_back(make_warn(message, make_location(n)));
          }
        }
        continue;
      }
      if (c.kind == NodeKind::ERROR) {
        std::string message = node_message(cst, c);
        emissions.push_back(make_error(message, make_location(c)));
        return;
      }
      if (!is_statement_node(c)) {
        continue;
      }
      std::vector<Value> statement_values;
      GCRoot statement_values_root(vm.heap, &statement_values);
      lower_statement(child, statement_values);
      std::vector<Value> values;
      std::vector<Value> diagnostics;
      GCRoot values_root(vm.heap, &values);
      GCRoot diagnostics_root(vm.heap, &diagnostics);
      split_statement_emissions(statement_values, values, diagnostics);
      contents.insert(contents.end(), diagnostics.begin(), diagnostics.end());
      contents.insert(contents.end(), values.begin(), values.end());
    }

    if (contents.empty()) {
      return;
    }
    Value block =
        make_ctor("do", std::span<const Value>(contents.data(), contents.size()), make_location(n));
    if (quiet) {
      std::array<Value, 1> wrapped{block};
      block = make_ctor("quiet", wrapped, make_location(n));
    }
    emissions.push_back(block);
  }

  void split_statement_emissions(const std::vector<Value>& emissions, std::vector<Value>& values,
                                 std::vector<Value>& diagnostics) {
    std::size_t split = emissions.size();
    while (split > 0) {
      const Value& value = emissions[split - 1];
      if (!value.is_object() || value.object == nullptr) {
        break;
      }
      const SymbolId ctor = value.object->ctor_symbol;
      const bool is_diag = (vm.error_symbol && ctor == *vm.error_symbol) ||
                           (vm.warn_symbol && ctor == *vm.warn_symbol);
      if (!is_diag) {
        break;
      }
      --split;
    }
    values.assign(emissions.begin(), emissions.begin() + static_cast<std::ptrdiff_t>(split));
    diagnostics.assign(emissions.begin() + static_cast<std::ptrdiff_t>(split), emissions.end());
  }

  void lower_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    switch (n.kind) {
    case NodeKind::LET_STATEMENT:
      lower_let_statement(id, emissions);
      return;
    case NodeKind::ASSIGNMENT_STATEMENT:
      lower_assignment_statement(id, emissions);
      return;
    case NodeKind::EMIT_STATEMENT:
      lower_emit_statement(id, emissions);
      return;
    case NodeKind::THROW_STATEMENT:
      lower_throw_statement(id, emissions);
      return;
    case NodeKind::EXIT_STATEMENT:
      lower_exit_statement(id, emissions);
      return;
    case NodeKind::LABEL_STATEMENT:
      lower_label_statement(id, emissions);
      return;
    case NodeKind::FUNCTION_DECLARATION:
    case NodeKind::MACRO_DECLARATION:
      lower_fun_statement(id, emissions);
      return;
    case NodeKind::TYPE_DECLARATION:
      lower_type_statement(id, emissions);
      return;
    case NodeKind::EXPRESSION_STATEMENT: {
      for (NodeId child : children(n)) {
        lower_expression(child, emissions);
      }
      return;
    }
    case NodeKind::ERROR:
      emissions.push_back(make_error(node_message(cst, n), make_location(n)));
      return;
    default:
      return;
    }
  }

  void lower_let_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    if (kids.empty())
      return;
    std::vector<Value> fields;
    GCRoot fields_root(vm.heap, &fields);
    NodeId expr_id = kids.back();
    if (!kids.empty() && node(kids.front()).kind == NodeKind::LET_BINDING) {
      for (NodeId child : kids) {
        const Node& binding = node(child);
        if (binding.kind != NodeKind::LET_BINDING)
          continue;
        fields.push_back(
            Value::from_symbol(vm.intern(cst.name_of(binding)), make_location(binding)));
      }
    } else {
      fields.push_back(Value::from_symbol(vm.intern(cst.name_of(n)), make_location(n)));
      expr_id = kids.front();
    }
    std::vector<Value> expr_values;
    GCRoot expr_values_root(vm.heap, &expr_values);
    lower_expression(expr_id, expr_values);
    if (expr_values.empty())
      expr_values.push_back(Value::nil(make_location(n)));
    fields.push_back(expr_values.front());
    emissions.push_back(
        make_ctor("let", std::span<const Value>(fields.data(), fields.size()), make_location(n)));
    emissions.insert(emissions.end(), expr_values.begin() + 1, expr_values.end());
  }

  void lower_assignment_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    if (kids.empty())
      return;
    std::vector<Value> expr_values;
    GCRoot expr_values_root(vm.heap, &expr_values);
    lower_expression(kids[0], expr_values);
    if (expr_values.empty())
      expr_values.push_back(Value::nil(make_location(n)));
    Value expr = expr_values.front();
    std::array<Value, 2> fields{Value::from_symbol(vm.intern(cst.name_of(n)), make_location(n)),
                                expr};
    emissions.push_back(make_ctor("set", fields, make_location(n)));
    emissions.insert(emissions.end(), expr_values.begin() + 1, expr_values.end());
  }

  void lower_emit_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    if (kids.empty())
      return;
    std::vector<Value> expr_values;
    GCRoot expr_values_root(vm.heap, &expr_values);
    lower_expression(kids[0], expr_values);
    if (expr_values.empty())
      expr_values.push_back(Value::nil(make_location(n)));
    std::array<Value, 1> fields{expr_values.front()};
    emissions.push_back(make_ctor("emit", fields, make_location(n)));
    emissions.insert(emissions.end(), expr_values.begin() + 1, expr_values.end());
  }

  void lower_throw_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    if (kids.empty())
      return;
    std::vector<Value> expr_values;
    GCRoot expr_values_root(vm.heap, &expr_values);
    lower_expression(kids[0], expr_values);
    if (expr_values.empty())
      expr_values.push_back(Value::nil(make_location(n)));
    std::array<Value, 1> fields{expr_values.front()};
    emissions.push_back(make_ctor("throw", fields, make_location(n)));
    emissions.insert(emissions.end(), expr_values.begin() + 1, expr_values.end());
  }

  void lower_exit_statement(NodeId id, std::vector<Value>& emissions) {
    const Node& n = node(id);
    std::vector<Value> fields;
    const std::string_view name = cst.name_of(n);
    if (!name.empty()) {
      fields.push_back(Value::from_symbol(vm.intern(name), make_location(n)));
      if ((n.flags & flags::DYNAMIC) != 0)
        fields.push_back(Value::from_bool(true, make_location(n)));
    }
    emissions.push_back(
        make_ctor("exit", std::span<const Value>(fields.data(), fields.size()), make_location(n)));
  }

  void lower_label_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    Value body = make_ctor("block", {}, make_location(n));
    if (!kids.empty())
      body = lower_body_node(kids[0]);
    std::array<Value, 2> fields{Value::from_symbol(vm.intern(cst.name_of(n)), make_location(n)),
                                body};
    emissions.push_back(make_ctor("label", fields, make_location(n)));
  }

  Value lower_body_node(NodeId id) {
    const Node& n = node(id);
    std::vector<Value> statements;
    GCRoot statements_root(vm.heap, &statements);
    lower_block_statements(id, statements);
    Value block = make_ctor("block", std::span<const Value>(statements.data(), statements.size()),
                            make_location(n));
    const bool arg_block = n.kind == NodeKind::ARG_BLOCK || (n.flags & flags::ARGUMENT) != 0;
    if (!arg_block) {
      return block;
    }
    GCRoot block_root(vm.heap, &block);
    std::vector<Value> required;
    std::vector<Value> optional;
    GCRoot required_root(vm.heap, &required);
    GCRoot optional_root(vm.heap, &optional);
    Value rest_value = Value::nil(make_location(n));
    for (NodeId child : children(n)) {
      const Node& c = node(child);
      if (c.kind != NodeKind::PARAMETER_LIST) {
        continue;
      }
      for (NodeId param_id : children(c)) {
        const Node& param = node(param_id);
        if (param.kind != NodeKind::PARAMETER) {
          continue;
        }
        const bool is_rest = (param.flags & flags::REST) != 0;
        const bool is_optional = (param.flags & flags::OPTIONAL) != 0;
        if (is_rest) {
          if ((param.flags & flags::UNNAMED) != 0 || cst.name_of(param).empty()) {
            rest_value = Value::from_bool(true, make_location(param));
          } else {
            rest_value = Value::from_symbol(vm.intern(cst.name_of(param)), make_location(param));
          }
        } else if (is_optional) {
          optional.push_back(
              Value::from_symbol(vm.intern(cst.name_of(param)), make_location(param)));
        } else {
          required.push_back(
              Value::from_symbol(vm.intern(cst.name_of(param)), make_location(param)));
        }
      }
    }
    Value required_array = make_ctor(
        "array", std::span<const Value>(required.data(), required.size()), make_location(n));
    GCRoot required_array_root(vm.heap, &required_array);
    Value optional_array = make_ctor(
        "array", std::span<const Value>(optional.data(), optional.size()), make_location(n));
    GCRoot optional_array_root(vm.heap, &optional_array);
    std::array<Value, 4> fields{required_array, optional_array, rest_value, block};
    return make_ctor("argblock", fields, make_location(n));
  }

  void lower_block_statements(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    for (NodeId child : children(id)) {
      const Node& c = node(child);
      if (c.kind == NodeKind::COMMENT)
        continue;
      if (c.kind == NodeKind::ERROR) {
        std::string message = node_message(cst, c);
        emissions.push_back(make_error(message, make_location(c)));
        return;
      }
      if (!is_statement_node(c))
        continue;
      std::vector<Value> statement_values;
      GCRoot statement_values_root(vm.heap, &statement_values);
      lower_statement(child, statement_values);
      std::vector<Value> values;
      std::vector<Value> diagnostics;
      GCRoot values_root(vm.heap, &values);
      GCRoot diagnostics_root(vm.heap, &diagnostics);
      split_statement_emissions(statement_values, values, diagnostics);
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      emissions.insert(emissions.end(), values.begin(), values.end());
    }
  }

  void lower_fun_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    std::vector<Value> required;
    std::vector<Value> optional;
    GCRoot required_root(vm.heap, &required);
    GCRoot optional_root(vm.heap, &optional);
    Value rest_value = Value::nil(make_location(n));
    NodeId body_id = no_node;
    for (NodeId child : kids) {
      const Node& c = node(child);
      if (c.kind == NodeKind::PARAMETER_LIST) {
        for (NodeId param_id : children(c)) {
          const Node& param = node(param_id);
          if (param.kind != NodeKind::PARAMETER)
            continue;
          const bool is_rest = (param.flags & flags::REST) != 0;
          const bool is_optional = (param.flags & flags::OPTIONAL) != 0;
          if (is_rest) {
            if ((param.flags & flags::UNNAMED) != 0 || cst.name_of(param).empty())
              rest_value = Value::from_bool(true, make_location(param));
            else
              rest_value = Value::from_symbol(vm.intern(cst.name_of(param)), make_location(param));
          } else if (is_optional) {
            optional.push_back(
                Value::from_symbol(vm.intern(cst.name_of(param)), make_location(param)));
          } else {
            required.push_back(
                Value::from_symbol(vm.intern(cst.name_of(param)), make_location(param)));
          }
        }
      } else if (c.kind == NodeKind::BLOCK) {
        body_id = child;
      }
    }
    Value required_array = make_ctor(
        "array", std::span<const Value>(required.data(), required.size()), make_location(n));
    GCRoot required_array_root(vm.heap, &required_array);
    Value optional_array = make_ctor(
        "array", std::span<const Value>(optional.data(), optional.size()), make_location(n));
    GCRoot optional_array_root(vm.heap, &optional_array);
    Value body =
        body_id != no_node ? lower_body_node(body_id) : make_ctor("block", {}, make_location(n));
    GCRoot body_root(vm.heap, &body);
    std::array<Value, 5> fields{Value::from_symbol(vm.intern(cst.name_of(n)), make_location(n)),
                                required_array, optional_array, rest_value, body};
    const char* ctor = n.kind == NodeKind::MACRO_DECLARATION ? "defmacro" : "defun";
    emissions.push_back(make_ctor(ctor, fields, make_location(n)));
  }

  void lower_type_statement(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    std::vector<Value> required;
    std::vector<Value> optional;
    GCRoot required_root(vm.heap, &required);
    GCRoot optional_root(vm.heap, &optional);
    Value rest_value = Value::nil(make_location(n));
    for (NodeId child : children(n)) {
      const Node& c = node(child);
      if (c.kind != NodeKind::TYPE_FIELD_LIST)
        continue;
      for (NodeId field_id : children(c)) {
        const Node& field = node(field_id);
        if (field.kind != NodeKind::TYPE_FIELD)
          continue;
        const bool is_rest = (field.flags & flags::REST) != 0;
        const bool is_optional = (field.flags & flags::OPTIONAL) != 0;
        if (is_rest) {
          if ((field.flags & flags::UNNAMED) != 0 || cst.name_of(field).empty())
            rest_value = Value::from_bool(true, make_location(field));
          else
            rest_value = Value::from_symbol(vm.intern(cst.name_of(field)), make_location(field));
          continue;
        }
        const std::string_view field_name = cst.name_of(field);
        const std::string_view hint = cst.text_of(field);
        Value name_value = Value::from_symbol(vm.intern(field_name), make_location(field));
        Value hint_value = hint.empty() ? Value::nil(make_location(field))
                                        : Value::from_symbol(vm.intern(hint), make_location(field));
        std::array<Value, 2> parts{name_value, hint_value};
        Value descriptor = make_ctor("array", parts, make_location(field));
        if (is_optional)
          optional.push_back(descriptor);
        else
          required.push_back(descriptor);
      }
    }
    Value required_array = make_ctor(
        "array", std::span<const Value>(required.data(), required.size()), make_location(n));
    GCRoot required_array_root(vm.heap, &required_array);
    Value optional_array = make_ctor(
        "array", std::span<const Value>(optional.data(), optional.size()), make_location(n));
    GCRoot optional_array_root(vm.heap, &optional_array);
    std::array<Value, 4> fields{Value::from_symbol(vm.intern(cst.name_of(n)), make_location(n)),
                                required_array, optional_array, rest_value};
    emissions.push_back(make_ctor("type", fields, make_location(n)));
  }
  void lower_expression_escape(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    for (NodeId child : children(n)) {
      lower_expression(child, emissions);
    }
  }

  void lower_escape_node(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const std::string_view name = cst.name_of(n);
    if (name.empty()) {
      std::vector<Value> lowered;
      GCRoot lowered_root(vm.heap, &lowered);
      for (NodeId child : children(n)) {
        lower_value_node(child, lowered);
      }
      for (const Value& value : lowered) {
        bool duplicate = false;
        if (value.is_object() && value.object != nullptr) {
          const bool is_diag = (vm.error_symbol && value.object->ctor_symbol == *vm.error_symbol) ||
                               (vm.warn_symbol && value.object->ctor_symbol == *vm.warn_symbol);
          if (is_diag) {
            for (const Value& existing : emissions) {
              if (!existing.is_object() || existing.object == nullptr) {
                continue;
              }
              if (existing.object->ctor_symbol != value.object->ctor_symbol) {
                continue;
              }
              const std::span<const Value> existing_fields = existing.object->fields();
              const std::span<const Value> value_fields = value.object->fields();
              if (existing_fields.size() == value_fields.size() && !existing_fields.empty() &&
                  existing_fields.front().is_string() && value_fields.front().is_string() &&
                  existing_fields.front().string != nullptr &&
                  value_fields.front().string != nullptr &&
                  existing_fields.front().string->view() == value_fields.front().string->view()) {
                duplicate = true;
                break;
              }
            }
          }
        }
        if (!duplicate) {
          emissions.push_back(value);
        }
      }
      return;
    }
    std::vector<Value> fields;
    std::vector<Value> warnings;
    GCRoot fields_root(vm.heap, &fields);
    GCRoot warnings_root(vm.heap, &warnings);
    for (NodeId child : children(n)) {
      std::vector<Value> child_values;
      GCRoot child_values_root(vm.heap, &child_values);
      lower_value_node(child, child_values);
      if (child_values.empty()) {
        continue;
      }
      fields.push_back(child_values.front());
      for (std::size_t i = 1; i < child_values.size(); ++i) {
        warnings.push_back(child_values[i]);
      }
    }
    emissions.push_back(
        make_ctor(name, std::span<const Value>(fields.data(), fields.size()), make_location(n)));
    emissions.insert(emissions.end(), warnings.begin(), warnings.end());
  }

  void lower_value_node(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    switch (n.kind) {
    case NodeKind::PLAIN_TEXT:
      emissions.push_back(
          Value::from_string(vm.heap.allocate_string(cst.text_of(n)), make_location(n)));
      return;
    case NodeKind::LITERAL_BACKSLASH:
      emissions.push_back(Value::from_string(vm.heap.allocate_string("\\"), make_location(n)));
      return;
    case NodeKind::COMMENT:
      return;
    case NodeKind::ERROR:
      emissions.push_back(make_error(node_message(cst, n), make_location(n)));
      return;
    case NodeKind::NIL_VALUE:
      emissions.push_back(Value::nil(make_location(n)));
      return;
    case NodeKind::BOOL_VALUE: {
      const std::string_view text = cst.text_of(n);
      emissions.push_back(Value::from_bool(text == "true", make_location(n)));
      return;
    }
    case NodeKind::INT_VALUE: {
      const std::string text(cst.text_of(n));
      std::int64_t parsed = 0;
      try {
        std::size_t index = 0;
        parsed = std::stoll(text, &index, 10);
        (void)index;
      } catch (...) {
        parsed = 0;
      }
      emissions.push_back(Value::from_int(parsed, make_location(n)));
      return;
    }
    case NodeKind::FLOAT_VALUE: {
      const std::string text(cst.text_of(n));
      double parsed = 0.0;
      try {
        parsed = std::stod(text);
      } catch (...) {
        parsed = 0.0;
      }
      emissions.push_back(Value::from_float(parsed, make_location(n)));
      return;
    }
    case NodeKind::STRING_VALUE:
      emissions.push_back(
          Value::from_string(vm.heap.allocate_string(cst.text_of(n)), make_location(n)));
      return;
    case NodeKind::CHAR_VALUE:
      emissions.push_back(make_char_value(cst.text_of(n), make_location(n)));
      return;
    case NodeKind::SYMBOL_VALUE: {
      std::string_view name = cst.name_of(n);
      if (name.empty())
        name = cst.text_of(n);
      emissions.push_back(Value::from_symbol(vm.intern(name), make_location(n)));
      return;
    }
    case NodeKind::ARRAY_VALUE: {
      std::vector<Value> items;
      GCRoot items_root(vm.heap, &items);
      for (NodeId child : children(n)) {
        lower_value_node(child, items);
      }
      Array* array = vm.heap.allocate_array(items.size());
      std::span<Value> slots = array->slots();
      for (std::size_t i = 0; i < items.size(); ++i) {
        slots[i] = items[i];
      }
      array->length = items.size();
      emissions.push_back(Value::from_array(array, make_location(n)));
      return;
    }
    case NodeKind::CLOSURE_VALUE:
      return;
    case NodeKind::EXPRESSION_ESCAPE: {
      lower_expression_escape(id, emissions);
      return;
    }
    case NodeKind::WRAPPING_ESCAPE:
    case NodeKind::INLINE_READER_ESCAPE:
    case NodeKind::BLOCK_READER_ESCAPE:
      lower_escape_node(id, emissions);
      return;
    case NodeKind::STATEMENT_BLOCK:
      lower_statement_block(id, emissions);
      return;
    default:
      if (is_statement_node(n)) {
        lower_statement(id, emissions);
        return;
      }
      lower_expression(id, emissions);
      return;
    }
  }

  void lower_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    switch (n.kind) {
    case NodeKind::VARIABLE_EXPRESSION: {
      std::string_view name = cst.name_of(n);
      if (name.empty())
        name = cst.text_of(n);
      emissions.push_back(Value::from_symbol(vm.intern(name), make_location(n)));
      return;
    }
    case NodeKind::INT_LITERAL: {
      const std::string text(cst.text_of(n));
      std::size_t index = 0;
      long long parsed = 0;
      bool overflow = false;
      try {
        parsed = std::stoll(text, &index, 10);
      } catch (const std::out_of_range&) {
        overflow = true;
        parsed = text.find('-') != std::string::npos ? std::numeric_limits<long long>::min()
                                                     : std::numeric_limits<long long>::max();
      } catch (...) {
        parsed = 0;
      }
      emissions.push_back(Value::from_int(static_cast<std::int64_t>(parsed), make_location(n)));
      if (overflow) {
        emissions.push_back(make_warn("integer overflow", make_location(n)));
      }
      return;
    }
    case NodeKind::FLOAT_LITERAL: {
      const std::string text(cst.text_of(n));
      double parsed = 0.0;
      bool overflow = false;
      try {
        parsed = std::stod(text);
        if (!std::isfinite(parsed))
          overflow = true;
      } catch (const std::out_of_range&) {
        overflow = true;
        parsed = text.find('-') != std::string::npos ? -std::numeric_limits<double>::infinity()
                                                     : std::numeric_limits<double>::infinity();
      } catch (...) {
        parsed = 0.0;
      }
      emissions.push_back(Value::from_float(parsed, make_location(n)));
      if (overflow) {
        emissions.push_back(make_warn("float overflow", make_location(n)));
      }
      return;
    }
    case NodeKind::STRING_LITERAL: {
      const auto kids = children(n);
      if (!kids.empty()) {
        lower_value_node(kids[0], emissions);
      } else {
        emissions.push_back(
            Value::from_string(vm.heap.allocate_string(cst.text_of(n)), make_location(n)));
      }
      return;
    }
    case NodeKind::CHAR_LITERAL:
      emissions.push_back(make_char_value(cst.text_of(n), make_location(n)));
      return;
    case NodeKind::CHAR_VALUE:
      emissions.push_back(make_char_value(cst.text_of(n), make_location(n)));
      return;
    case NodeKind::NIL_VALUE:
      emissions.push_back(Value::nil(make_location(n)));
      return;
    case NodeKind::BOOL_VALUE: {
      const std::string_view text = cst.text_of(n);
      emissions.push_back(Value::from_bool(text == "true", make_location(n)));
      return;
    }
    case NodeKind::GROUPED_EXPRESSION: {
      for (NodeId child : children(n)) {
        lower_expression(child, emissions);
      }
      return;
    }
    case NodeKind::CALL_EXPRESSION:
      lower_call_expression(id, emissions);
      return;
    case NodeKind::BLOCK_EXPRESSION: {
      std::vector<Value> stmt_values;
      GCRoot stmt_values_root(vm.heap, &stmt_values);
      for (NodeId child : children(n)) {
        const Node& c = node(child);
        if (is_statement_node(c)) {
          lower_statement(child, stmt_values);
        } else {
          lower_expression(child, stmt_values);
        }
      }
      if (!stmt_values.empty()) {
        stmt_values.front().source = make_location(n);
        emissions.insert(emissions.end(), stmt_values.begin(), stmt_values.end());
      }
      return;
    }
    case NodeKind::BLOCK:
    case NodeKind::ARG_BLOCK:
    case NodeKind::TRAILING_BODY: {
      Value body = lower_body_node(id);
      emissions.push_back(body);
      return;
    }
    case NodeKind::QUOTE_EXPRESSION:
    case NodeKind::UNQUOTE_EXPRESSION:
      lower_quote_expression(id, emissions);
      return;
    case NodeKind::SPLICE_EXPRESSION: {
      std::vector<Value> values;
      GCRoot values_root(vm.heap, &values);
      for (NodeId child : children(n)) {
        lower_expression(child, values);
      }
      if (values.empty())
        values.push_back(Value::nil(make_location(n)));
      const std::array<Value, 1> fields{values.front()};
      emissions.push_back(make_ctor("splice", fields, make_location(n)));
      emissions.insert(emissions.end(), values.begin() + 1, values.end());
      return;
    }
    case NodeKind::UNARY_EXPRESSION:
    case NodeKind::OR_EXPRESSION:
    case NodeKind::AND_EXPRESSION:
    case NodeKind::EQUALITY_EXPRESSION:
    case NodeKind::COMPARISON_EXPRESSION:
    case NodeKind::ADDITIVE_EXPRESSION:
    case NodeKind::MULTIPLICATIVE_EXPRESSION:
      lower_operator_expression(id, emissions);
      return;
    case NodeKind::PIPE_EXPRESSION:
      lower_pipe_expression(id, emissions);
      return;
    case NodeKind::MEMBER_EXPRESSION:
      lower_member_expression(id, emissions);
      return;
    case NodeKind::INDEX_EXPRESSION:
      lower_index_expression(id, emissions);
      return;
    case NodeKind::MATCH_EXPRESSION:
      lower_match_expression(id, emissions);
      return;
    case NodeKind::ERROR:
      emissions.push_back(make_error(node_message(cst, n), make_location(n)));
      return;
    case NodeKind::EXPRESSION_ESCAPE:
      lower_expression_escape(id, emissions);
      return;
    case NodeKind::WRAPPING_ESCAPE:
    case NodeKind::INLINE_READER_ESCAPE:
    case NodeKind::BLOCK_READER_ESCAPE:
      lower_escape_node(id, emissions);
      return;
    case NodeKind::COMMENT:
      return;
    default:
      lower_value_node(id, emissions);
      return;
    }
  }

  void lower_quote_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const std::string_view name = n.kind == NodeKind::QUOTE_EXPRESSION ? "quote" : "unquote";
    std::vector<Value> args;
    std::vector<Value> warnings;
    GCRoot args_root(vm.heap, &args);
    GCRoot warnings_root(vm.heap, &warnings);
    for (NodeId child : children(n)) {
      const Node& c = node(child);
      if (c.kind == NodeKind::COMMENT) {
        continue;
      }
      std::vector<Value> values;
      GCRoot values_root(vm.heap, &values);
      if (is_statement_node(c)) {
        lower_statement(child, values);
      } else {
        lower_expression(child, values);
      }
      if (values.empty()) {
        args.push_back(Value::nil(make_location(c)));
      } else {
        args.push_back(values.front());
        for (std::size_t i = 1; i < values.size(); ++i) {
          warnings.push_back(values[i]);
        }
      }
    }
    const SourceLocation location = make_location(n);
    Value argument = Value::nil(location);
    if (args.size() == 1) {
      argument = args.front();
    } else {
      argument = make_ctor("do", std::span<const Value>(args.data(), args.size()), location);
    }
    GCRoot argument_root(vm.heap, &argument);
    const std::array<Value, 1> fields{argument};
    emissions.push_back(make_ctor(name, fields, location));
    emissions.insert(emissions.end(), warnings.begin(), warnings.end());
  }

  void lower_call_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    std::vector<Value> args;
    std::vector<Value> warnings;
    GCRoot args_root(vm.heap, &args);
    GCRoot warnings_root(vm.heap, &warnings);
    for (NodeId child : children(n)) {
      const Node& c = node(child);
      if (c.kind == NodeKind::TRAILING_BODY || c.kind == NodeKind::BLOCK ||
          c.kind == NodeKind::ARG_BLOCK) {
        args.push_back(lower_body_node(child));
        continue;
      }
      std::vector<Value> expr_values;
      GCRoot expr_values_root(vm.heap, &expr_values);
      lower_expression(child, expr_values);
      if (expr_values.empty()) {
        args.push_back(Value::nil(make_location(c)));
      } else {
        args.push_back(expr_values.front());
        for (std::size_t i = 1; i < expr_values.size(); ++i)
          warnings.push_back(expr_values[i]);
      }
    }
    const std::string_view name = cst.name_of(n);
    emissions.push_back(
        make_ctor(name, std::span<const Value>(args.data(), args.size()), make_location(n)));
    emissions.insert(emissions.end(), warnings.begin(), warnings.end());
  }

  void lower_pipe_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    std::string_view op = cst.text_of(n);
    if (op.empty())
      op = cst.name_of(n);
    std::vector<NodeId> fields;
    auto collect_forward = [&](auto&& self, NodeId node_id) -> void {
      const Node& current = node(node_id);
      const auto kids = children(current);
      if (current.kind == NodeKind::PIPE_EXPRESSION && kids.size() == 2 &&
          cst.text_of(current) == op) {
        self(self, kids[0]);
        fields.push_back(kids[1]);
      } else {
        fields.push_back(node_id);
      }
    };
    auto collect_reverse = [&](auto&& self, NodeId node_id) -> void {
      const Node& current = node(node_id);
      const auto kids = children(current);
      if (current.kind == NodeKind::PIPE_EXPRESSION && kids.size() == 2 &&
          cst.text_of(current) == op) {
        fields.push_back(kids[0]);
        self(self, kids[1]);
      } else {
        fields.push_back(node_id);
      }
    };
    if (op == "<|") {
      collect_reverse(collect_reverse, id);
    } else {
      collect_forward(collect_forward, id);
    }
    std::vector<Value> args;
    std::vector<Value> warnings;
    GCRoot args_root(vm.heap, &args);
    GCRoot warnings_root(vm.heap, &warnings);
    for (NodeId field_id : fields) {
      std::vector<Value> expr_values;
      GCRoot expr_values_root(vm.heap, &expr_values);
      lower_expression(field_id, expr_values);
      if (expr_values.empty()) {
        args.push_back(Value::nil(make_location(node(field_id))));
      } else {
        args.push_back(expr_values.front());
        for (std::size_t i = 1; i < expr_values.size(); ++i)
          warnings.push_back(expr_values[i]);
      }
    }
    emissions.push_back(make_ctor(op == "<|" ? "rthread" : "thread",
                                  std::span<const Value>(args.data(), args.size()),
                                  make_location(n)));
    emissions.insert(emissions.end(), warnings.begin(), warnings.end());
  }

  void lower_operator_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    std::string_view op = cst.text_of(n);
    if (op.empty())
      op = cst.name_of(n);
    std::string ctor_name;
    if (op == "+")
      ctor_name = "add";
    else if (op == "-")
      ctor_name = "sub";
    else if (op == "*")
      ctor_name = "mult";
    else if (op == "/")
      ctor_name = "div";
    else if (op == "%")
      ctor_name = "mod";
    else if (op == "==")
      ctor_name = "eq";
    else if (op == "!=")
      ctor_name = "neq";
    else if (op == "<")
      ctor_name = "less";
    else if (op == ">")
      ctor_name = "greater";
    else if (op == "<=")
      ctor_name = "less_eq";
    else if (op == ">=")
      ctor_name = "greater_eq";
    else if (op == "and")
      ctor_name = "and";
    else if (op == "or")
      ctor_name = "or";
    else if (op == "!")
      ctor_name = "not";
    else
      ctor_name = std::string(op);

    std::vector<Value> args;
    std::vector<Value> warnings;
    GCRoot args_root(vm.heap, &args);
    GCRoot warnings_root(vm.heap, &warnings);
    for (NodeId child : children(n)) {
      std::vector<Value> expr_values;
      GCRoot expr_values_root(vm.heap, &expr_values);
      lower_expression(child, expr_values);
      if (expr_values.empty()) {
        args.push_back(Value::nil(make_location(node(child))));
      } else {
        args.push_back(expr_values.front());
        for (std::size_t i = 1; i < expr_values.size(); ++i)
          warnings.push_back(expr_values[i]);
      }
    }
    emissions.push_back(
        make_ctor(ctor_name, std::span<const Value>(args.data(), args.size()), make_location(n)));
    emissions.insert(emissions.end(), warnings.begin(), warnings.end());
  }

  void lower_member_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    if (kids.empty())
      return;
    std::vector<Value> receiver_values;
    GCRoot receiver_values_root(vm.heap, &receiver_values);
    lower_expression(kids[0], receiver_values);
    if (receiver_values.empty())
      receiver_values.push_back(Value::nil(make_location(n)));
    Value receiver = receiver_values.front();
    std::array<Value, 2> fields{receiver,
                                Value::from_symbol(vm.intern(cst.name_of(n)), make_location(n))};
    emissions.push_back(make_ctor("at", fields, make_location(n)));
    emissions.insert(emissions.end(), receiver_values.begin() + 1, receiver_values.end());
  }

  void lower_index_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    if (kids.size() < 2)
      return;
    std::vector<Value> receiver_values;
    GCRoot receiver_values_root(vm.heap, &receiver_values);
    lower_expression(kids[0], receiver_values);
    if (receiver_values.empty())
      receiver_values.push_back(Value::nil(make_location(n)));
    Value receiver = receiver_values.front();
    std::vector<Value> trailing;
    GCRoot trailing_root(vm.heap, &trailing);
    trailing.insert(trailing.end(), receiver_values.begin() + 1, receiver_values.end());

    std::vector<Value> index_values;
    GCRoot index_values_root(vm.heap, &index_values);
    lower_expression(kids[1], index_values);
    if (index_values.empty())
      index_values.push_back(Value::nil(make_location(n)));
    Value index = index_values.front();
    trailing.insert(trailing.end(), index_values.begin() + 1, index_values.end());

    std::array<Value, 2> fields{receiver, index};
    emissions.push_back(make_ctor("at", fields, make_location(n)));
    emissions.insert(emissions.end(), trailing.begin(), trailing.end());
  }

  Value lower_pattern(NodeId id) {
    const Node& n = node(id);
    switch (n.kind) {
    case NodeKind::BIND_PATTERN: {
      std::string_view name = cst.name_of(n);
      if (name.empty())
        name = cst.text_of(n);
      if (name == "_") {
        return make_ctor("any", {}, make_location(n));
      }
      return Value::from_symbol(vm.intern(name), make_location(n));
    }
    case NodeKind::LITERAL_PATTERN: {
      const auto kids = children(n);
      if (!kids.empty()) {
        std::vector<Value> vals;
        GCRoot vals_root(vm.heap, &vals);
        lower_expression(kids[0], vals);
        if (!vals.empty())
          return vals.front();
      }
      std::string_view text = cst.text_of(n);
      if (text == "true")
        return Value::from_bool(true, make_location(n));
      if (text == "false")
        return Value::from_bool(false, make_location(n));
      if (text == "nil")
        return Value::nil(make_location(n));
      return Value::from_symbol(vm.intern(text), make_location(n));
    }
    case NodeKind::REST_PATTERN: {
      std::vector<Value> args;
      GCRoot args_root(vm.heap, &args);
      const std::string_view name = cst.name_of(n);
      if (!name.empty()) {
        args.push_back(Value::from_symbol(vm.intern(name), make_location(n)));
      } else {
        for (NodeId child : children(n)) {
          std::vector<Value> vals;
          GCRoot vals_root(vm.heap, &vals);
          lower_expression(child, vals);
          if (!vals.empty())
            args.push_back(vals.front());
        }
      }
      return make_ctor("any", std::span<const Value>(args.data(), args.size()), make_location(n));
    }
    case NodeKind::CONSTRUCTOR_PATTERN: {
      std::vector<Value> fields;
      GCRoot fields_root(vm.heap, &fields);
      for (NodeId child : children(n)) {
        fields.push_back(lower_pattern(child));
      }
      return make_ctor(cst.name_of(n), std::span<const Value>(fields.data(), fields.size()),
                       make_location(n));
    }
    default: {
      std::vector<Value> vals;
      GCRoot vals_root(vm.heap, &vals);
      lower_expression(id, vals);
      if (!vals.empty())
        return vals.front();
      return Value::nil(make_location(n));
    }
    }
  }

  void lower_match_expression(NodeId id, std::vector<Value>& emissions) {
    GCRoot emissions_root(vm.heap, &emissions);
    const Node& n = node(id);
    const auto kids = children(n);
    if (kids.empty())
      return;
    std::vector<Value> subject_values;
    GCRoot subject_values_root(vm.heap, &subject_values);
    lower_expression(kids[0], subject_values);
    std::vector<Value> subject_split_values;
    std::vector<Value> subject_diags;
    GCRoot subject_split_values_root(vm.heap, &subject_split_values);
    GCRoot subject_diags_root(vm.heap, &subject_diags);
    split_statement_emissions(subject_values, subject_split_values, subject_diags);
    emissions.insert(emissions.end(), subject_diags.begin(), subject_diags.end());
    Value subject =
        subject_split_values.empty() ? Value::nil(make_location(n)) : subject_split_values.front();
    std::vector<Value> fields;
    GCRoot fields_root(vm.heap, &fields);
    fields.push_back(subject);
    for (std::size_t i = 1; i < kids.size(); ++i) {
      const Node& child = node(kids[i]);
      if (child.kind == NodeKind::MATCH_BRANCH) {
        const auto branch_kids = children(kids[i]);
        if (branch_kids.size() >= 2) {
          fields.push_back(lower_pattern(branch_kids[0]));
          Value body = lower_body_node(branch_kids[1]);
          fields.push_back(body);
        }
      }
    }
    emissions.push_back(
        make_ctor("match", std::span<const Value>(fields.data(), fields.size()), make_location(n)));
  }
};

}

void lower_to_values(const Cst& cst, VM& vm, std::vector<Value>& emissions) {
  Lowerer lowerer{cst, vm};
  lowerer.lower_document(emissions);
}

Reader::Reader(std::string input) : source(std::move(input)) {}

Cst Reader::read(VM& vm) {
  Parser parser(std::move(source));
  source = parser.source;
  return parser.parse_document(vm);
}

std::string_view Reader::source_text() const { return source; }

}
}
