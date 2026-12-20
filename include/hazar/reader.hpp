#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <hazar/value.hpp>
#include <hazar/vm.hpp>

namespace hazar {

using CtorTable = std::unordered_map<std::string, std::uint32_t>;

class Reader {
  public:
    explicit Reader(std::string source);

    void read(VM& vm, std::vector<Value>& emissions);

    const CtorTable& ctors() const;
    bool interrupted() const;

    void pretty_print(const std::vector<Value>& values, std::ostream& out) const;

  private:
    struct State {
        std::size_t position;
        bool beginning_of_line;
    };

    std::string source;
    std::size_t position = 0;
    bool beginning_of_line = true;
    bool was_interrupted = false;
    CtorTable ctor_table;
    std::uint32_t next_ctor_kind = 0;

    bool at_end() const;
    char peek() const;
    std::string_view remaining() const;
    bool starts_with(std::string_view text) const;
    State save_state() const;
    void restore_state(State state);
    void advance(std::size_t count);
    void skip_ws();

    std::optional<std::size_t> marker_length() const;
    void read_document(VM& vm, std::vector<Value>& emissions);
    void read_statement_block(VM& vm, std::vector<Value>& emissions);
    bool read_wrap_content(VM& vm, std::vector<Value>& emissions, std::string_view closing);
    bool try_wrap_escape(VM& vm, std::string& plain, std::vector<Value>& emissions);
    bool try_reading_escape(VM& vm, std::string& plain, std::vector<Value>& emissions);
    void handle_backslash(VM& vm, std::string& plain, std::vector<Value>& emissions);
    void flush_plain(VM& vm, std::string& plain, std::vector<Value>& emissions);
    void skip_to_line_end();

    std::optional<Value> parse_statement(VM& vm);
    std::optional<Value> parse_let_statement(VM& vm);
    std::optional<Value> parse_expression(VM& vm);
    std::optional<Value> parse_number(VM& vm);
    std::optional<Value> parse_string_value(VM& vm);
    bool parse_unicode_escape(std::string& out);
    std::optional<std::string> parse_name();
    std::uint32_t intern_ctor(std::string_view name);
    Value make_ctor(VM& vm, std::string_view name, std::span<const Value> fields);
};

}
