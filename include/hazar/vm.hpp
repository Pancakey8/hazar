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
#include <hazar/read_context.hpp>
#include <hazar/value.hpp>

namespace hazar {

struct ReadingHandler {
  bool allow_inline = false;
  Function handler;
};

struct CallFrame {
  std::size_t binding_top = 0;
  std::size_t function_top = 0;
  std::size_t capture_count = 0;
  std::uint64_t work_id = NO_WORK;
  Closure* closure = nullptr;
};

struct FunctionBinding {
  SymbolId symbol;
  Function function;
};

struct CtorField {
  SymbolId name = 0;
  std::optional<SymbolId> type_hint;
  bool optional = false;
};

struct CtorInfo {
  std::vector<CtorField> fields;
  std::optional<SymbolId> rest_name;
  std::uint32_t lower = 0;
  std::uint32_t upper = 0;
};

struct Work {
  std::uint64_t id = NO_WORK;
  std::uint64_t generation = 0;
  std::optional<SymbolId> symbol;
};

struct ResolvedWorkCapture {
  WorkCapture capture;
  std::uint64_t frame_work_id = NO_WORK;
};

struct VM {
  Heap heap;
  std::deque<Binding> bindings;
  std::deque<FunctionBinding> function_bindings;
  std::vector<CallFrame> call_stack;
  std::vector<Work> work_stack;
  std::uint64_t next_work_id = 1;
  std::uint64_t next_work_generation = 1;
  std::size_t macro_depth = 0;
  std::vector<Value>* emission_sink = nullptr;
  Upvalue* open_upvalues = nullptr;
  std::deque<Upvalue> upvalue_pool;
  std::vector<std::string> symbol_names;
  std::unordered_map<std::string, SymbolId> symbol_ids;
  std::unordered_map<SymbolId, Value> variables;
  std::unordered_map<SymbolId, Function> functions;
  std::unordered_map<SymbolId, CtorInfo> ctor_infos;
  std::unordered_set<SymbolId> ctors;
  RadixTree<Function> wrap_escapes;
  RadixTree<ReadingHandler> read_escapes;
  std::string source;
  ReadContext* read_context = nullptr;
  std::optional<SymbolId> error_symbol;
  std::optional<SymbolId> warn_symbol;
  std::optional<SymbolId> let_symbol;
  std::optional<SymbolId> splice_symbol;
  std::optional<SymbolId> block_symbol;
  std::optional<SymbolId> argblock_symbol;
  std::optional<SymbolId> emit_symbol;
  std::optional<SymbolId> throw_symbol;
  std::optional<SymbolId> exit_symbol;
  std::optional<SymbolId> label_symbol;
  std::optional<SymbolId> array_symbol;
  std::optional<SymbolId> defun_symbol;
  std::optional<SymbolId> defmacro_symbol;
  std::optional<SymbolId> set_symbol;
  std::optional<SymbolId> match_symbol;
  std::optional<SymbolId> any_symbol;
  std::optional<SymbolId> type_symbol;
  std::optional<SymbolId> at_symbol;
  std::optional<SymbolId> quote_symbol;
  std::optional<SymbolId> unquote_symbol;
  std::optional<SymbolId> thread_symbol;
  std::optional<SymbolId> rthread_symbol;
  std::optional<SymbolId> it_symbol;

  explicit VM(std::string source);

  void read(std::vector<Value>& emissions);
  std::string_view source_text() const;

  SymbolId intern(std::string_view name);
  std::string_view symbol_name(SymbolId symbol) const;
  const std::vector<std::string>& symbols() const;
  Value make_object(SymbolId symbol, std::span<const Value> fields, SourceLocation location = {});

  bool define_function(std::string_view name, Function function, bool redefine = true);
  std::optional<SymbolId> define_ctor(std::string_view name);
  std::optional<SymbolId> ctor_symbol(std::string_view name) const;
  bool define_constructor(std::string_view name, CtorInfo info);
  void set_ctor_info(SymbolId symbol, CtorInfo info);
  const CtorInfo* ctor_info(SymbolId symbol) const;
  bool is_special_operator(SymbolId symbol) const;

  void mark_roots(Heap& target) const;
  std::size_t frame_start() const;
  std::uint64_t push_work(std::optional<SymbolId> symbol);
  void pop_top_work();
  void push_frame(std::optional<SymbolId> work_symbol, std::size_t capture_count = 0);
  void pop_frame();
  std::optional<Work> find_work(SymbolId symbol) const;
  std::optional<Work> find_work_newer_than(SymbolId symbol, std::uint64_t work_id) const;
  std::optional<Work> find_work_generation(SymbolId symbol, std::uint64_t generation) const;
  std::optional<ResolvedWorkCapture> find_work_capture(SymbolId symbol) const;
  bool declare_function(SymbolId symbol, Function function);
  const Function* lookup_function(SymbolId symbol) const;
  void push_binding(SymbolId symbol, Value value, Upvalue* upvalue = nullptr);
  bool can_declare_binding(SymbolId symbol) const;
  bool declare_binding(SymbolId symbol, Value value);
  bool assign_binding(SymbolId symbol, Value value);
  std::optional<Value> lookup_binding(SymbolId symbol) const;
  Binding* find_binding_in_frame(std::size_t frame, SymbolId symbol);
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
