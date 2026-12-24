#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <hazar/value.hpp>

namespace hazar {

struct VM;

class Reader {
public:
  struct State {
    std::size_t position;
    bool beginning_of_line;
  };

  explicit Reader(std::string source);

  void read(VM& vm, std::vector<Value>& emissions);

  bool interrupted() const;
  std::string_view source_text() const;

  bool at_end() const;
  char peek() const;
  std::string_view remaining() const;
  bool starts_with(std::string_view text) const;
  bool at_beginning_of_line() const;
  State save_state() const;
  void restore_state(State state);
  void advance(std::size_t count);
  char next_char();
  void skip_ws();

  std::optional<std::size_t> marker_length() const;
  bool parse_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_comment();
  bool parse_let_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_fun_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_type_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_assignment_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_emit_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_throw_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_exit_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_label_statement(VM& vm, std::vector<Value>& emissions);
  bool parse_body(VM& vm, std::vector<Value>& statements, bool allow_raw, bool& raw);
  bool parse_expression(VM& vm, std::vector<Value>& emissions, bool allow_trailing_body = true);
  bool parse_number(VM& vm, std::vector<Value>& emissions);
  bool parse_string_value(VM& vm, std::vector<Value>& emissions);
  std::optional<std::string> parse_name();

  Value make_ctor(VM& vm, std::string_view name, std::span<const Value> fields,
                  SourceLocation location = {});
  SourceLocation make_location(std::size_t start, std::size_t end) const;
  SourceLocation current_location() const;

  void fail_handler();
  bool handler_failed() const;

  bool failure_pending() const;
  void fail(std::string message);
  void clear_failure();

  void read_line_contents(VM& vm, std::vector<Value>& emissions, std::vector<Value>& warnings);

private:
  struct ReadFailure {
    std::string message;
    std::size_t position = 0;
  };

  std::string source;
  std::size_t position = 0;
  bool beginning_of_line = true;
  bool was_interrupted = false;
  bool handler_failed_flag = false;
  std::optional<std::size_t> active_escape_start;
  std::optional<ReadFailure> failure;
  std::optional<std::string> wrap_closing;
  std::size_t body_depth = 0;

  bool parse_expression_impl(VM& vm, std::vector<Value>& parsed, bool allow_trailing_body,
                             int min_precedence, bool stop_at_closing);
  bool parse_primary_expression(VM& vm, std::vector<Value>& parsed, bool allow_trailing_body);

  struct StatementStart {
    std::size_t length;
    std::vector<std::string> flags;
  };

  void push_reader_error(VM& vm, std::vector<Value>& emissions, std::string_view message,
                         SourceLocation location);
  void collapse_statement_context();
  bool parse_match_expression(VM& vm, std::vector<Value>& emissions);
  bool parse_bind_pattern(VM& vm, Value& pattern, std::vector<SymbolId>& binders,
                          std::vector<Value>& warnings);
  void read_document(VM& vm, std::vector<Value>& emissions);
  std::optional<StatementStart> statement_start();
  void read_statement_block(VM& vm, std::vector<Value>& emissions, const StatementStart& start);
  bool read_wrap_content(VM& vm, std::vector<Value>& content, std::vector<Value>& warnings,
                         std::string_view closing);
  bool try_wrap_escape(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                       std::vector<Value>& emissions, std::vector<Value>& warnings);
  bool try_reading_escape(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                          std::vector<Value>& emissions, std::vector<Value>& warnings);
  void handle_backslash(VM& vm, std::vector<Value>& emissions, std::vector<Value>& warnings);
  void flush_plain(VM& vm, std::string& plain, std::optional<std::size_t>& plain_start,
                   std::vector<Value>& emissions, std::size_t end);
  void append_plain(std::string& plain, std::optional<std::size_t>& plain_start, char c,
                    std::size_t char_position);
  void push_warning(VM& vm, std::vector<Value>& emissions, std::string_view message,
                    SourceLocation location);
  void skip_to_line_end();
  bool parse_unicode_escape(std::string& out);
};

}
