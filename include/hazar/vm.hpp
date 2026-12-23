#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <hazar/function.hpp>
#include <hazar/radix.hpp>
#include <hazar/reader.hpp>
#include <hazar/value.hpp>

namespace hazar {

struct ReadingHandler {
  bool allow_inline = false;
  Function handler;
};

struct CallFrame {
  std::size_t binding_top = 0;
  std::size_t capture_count = 0;
  std::uint64_t work_id = NO_WORK;
};

struct Work {
  std::uint64_t id = NO_WORK;
  std::optional<SymbolId> symbol;
};

struct VM {
  Heap heap;
  std::deque<Binding> bindings;
  std::vector<CallFrame> call_stack;
  std::vector<Work> work_stack;
  std::uint64_t next_work_id = 1;
  std::vector<Value>* emission_sink = nullptr;
  Upvalue* open_upvalues = nullptr;
  std::deque<Upvalue> upvalue_pool;
  std::vector<std::string> symbol_names;
  std::unordered_map<std::string, SymbolId> symbol_ids;
  std::unordered_map<SymbolId, Value> variables;
  std::unordered_map<SymbolId, Function> functions;
  std::unordered_set<SymbolId> ctors;
  RadixTree<Function> wrap_escapes;
  RadixTree<ReadingHandler> read_escapes;
  Reader reader;
  std::optional<SymbolId> error_symbol;
  std::optional<SymbolId> warn_symbol;
  std::optional<SymbolId> let_symbol;
  std::optional<SymbolId> block_symbol;
  std::optional<SymbolId> rawblock_symbol;
  std::optional<SymbolId> emit_symbol;
  std::optional<SymbolId> throw_symbol;
  std::optional<SymbolId> exit_symbol;
  std::optional<SymbolId> label_symbol;

  explicit VM(std::string source);

  SymbolId intern(std::string_view name);
  std::string_view symbol_name(SymbolId symbol) const;
  const std::vector<std::string>& symbols() const;
  Value make_object(SymbolId symbol, std::span<const Value> fields, SourceLocation location = {});

  bool define_function(std::string_view name, Function function);
  std::optional<SymbolId> define_ctor(std::string_view name);
  std::optional<SymbolId> ctor_symbol(std::string_view name) const;

  void mark_roots(Heap& target) const;
  std::size_t frame_start() const;
  std::uint64_t push_work(std::optional<SymbolId> symbol);
  void pop_top_work();
  void push_frame(std::optional<SymbolId> work_symbol, std::size_t capture_count = 0);
  void pop_frame();
  void push_binding(SymbolId symbol, Value value);
  bool declare_binding(SymbolId symbol, Value value);
  std::optional<Value> lookup_binding(SymbolId symbol) const;
  Value* find_binding_in_frame(std::size_t frame, SymbolId symbol);
  Upvalue* capture_upvalue(Value* location, SymbolId symbol);
  Upvalue* capture_closed(SymbolId symbol, Value value, bool resolved = true);
  void close_upvalues(std::size_t top);
};

struct EmissionScope {
  explicit EmissionScope(VM& vm, std::vector<Value>& emissions);
  ~EmissionScope();
  EmissionScope(const EmissionScope&) = delete;
  EmissionScope& operator=(const EmissionScope&) = delete;
  EmissionScope(EmissionScope&&) = delete;
  EmissionScope& operator=(EmissionScope&&) = delete;

  VM& vm;
  std::vector<Value>* previous;
};

}
