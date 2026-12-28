#include <hazar/vm.hpp>

#include <hazar/cst.hpp>
#include <hazar/vm/builtins.hpp>

#include <utility>

namespace hazar {

VM::VM(std::string source_text) : source(std::move(source_text)) {
  heap.set_root_marker([this](Heap& target) { mark_roots(target); });
  push_frame(std::nullopt, 0);
  vm::builtins::register_builtins(*this);
}

void VM::read(std::vector<Value>& emissions) {
  cst::Reader reader(source);
  const cst::Cst cst = reader.read(*this);
  cst::lower_to_values(cst, *this, emissions);
}

std::string_view VM::source_text() const { return source; }

SymbolId VM::intern(std::string_view name) {
  std::string key(name);
  const auto it = symbol_ids.find(key);
  if (it != symbol_ids.end()) {
    return it->second;
  }
  const SymbolId symbol = static_cast<SymbolId>(symbol_names.size());
  symbol_names.push_back(key);
  symbol_ids.emplace(std::move(key), symbol);
  return symbol;
}

std::string_view VM::symbol_name(SymbolId symbol) const {
  if (symbol >= symbol_names.size()) {
    return {};
  }
  return symbol_names[symbol];
}

const std::vector<std::string>& VM::symbols() const { return symbol_names; }

Value VM::make_object(SymbolId symbol, std::span<const Value> fields, SourceLocation location) {
  GCRoot fields_root(heap, fields);
  Object* object = heap.allocate_object(symbol, static_cast<std::uint32_t>(fields.size()));
  std::span<Value> slots = object->fields();
  for (std::size_t i = 0; i < fields.size(); ++i) {
    slots[i] = fields[i];
  }
  return Value::from_object(object, location);
}

bool VM::define_function(std::string_view name, Function function, bool redefine) {
  const SymbolId symbol = intern(name);
  if (ctors.contains(symbol)) {
    return false;
  }
  if (!redefine && functions.contains(symbol)) {
    return false;
  }
  function.name = symbol;
  functions.insert_or_assign(symbol, std::move(function));
  return true;
}

bool VM::is_special_operator(SymbolId symbol) const {
  const std::initializer_list<std::optional<SymbolId>> specials = {
      let_symbol,      splice_symbol,  block_symbol,  argblock_symbol, emit_symbol,
      throw_symbol,    exit_symbol,    label_symbol,  array_symbol,    defun_symbol,
      defmacro_symbol, set_symbol,     match_symbol,  type_symbol,     at_symbol,
      quote_symbol,    unquote_symbol, thread_symbol, rthread_symbol,
  };
  for (const std::optional<SymbolId>& special : specials) {
    if (special && *special == symbol) {
      return true;
    }
  }
  return false;
}

std::optional<SymbolId> VM::define_ctor(std::string_view name) {
  const SymbolId symbol = intern(name);
  if (functions.contains(symbol)) {
    return std::nullopt;
  }
  ctors.insert(symbol);
  return symbol;
}

bool VM::define_constructor(std::string_view name, CtorInfo info) {
  const SymbolId symbol = intern(name);
  if (functions.contains(symbol) || is_special_operator(symbol) || ctors.contains(symbol)) {
    return false;
  }
  ctors.insert(symbol);
  ctor_infos.emplace(symbol, std::move(info));
  return true;
}

void VM::set_ctor_info(SymbolId symbol, CtorInfo info) {
  ctor_infos.insert_or_assign(symbol, std::move(info));
}

const CtorInfo* VM::ctor_info(SymbolId symbol) const {
  const auto found = ctor_infos.find(symbol);
  if (found == ctor_infos.end()) {
    return nullptr;
  }
  return &found->second;
}

std::optional<SymbolId> VM::ctor_symbol(std::string_view name) const {
  const auto ids = symbol_ids.find(std::string(name));
  if (ids == symbol_ids.end()) {
    return std::nullopt;
  }
  if (!ctors.contains(ids->second)) {
    return std::nullopt;
  }
  return ids->second;
}

void VM::mark_roots(Heap& target) const {
  for (const auto& entry : variables) {
    target.mark_value(entry.second);
  }
  for (const Binding& binding : bindings) {
    target.mark_value(binding.value);
    if (binding.upvalue != nullptr) {
      target.mark_value(binding.upvalue->value());
    }
  }
  for (const FunctionBinding& binding : function_bindings) {
    const auto* user = std::get_if<UserFunction>(&binding.function.implementation);
    if (user != nullptr && user->body != nullptr) {
      target.mark_header(&user->body->header);
    }
  }
  for (Upvalue* upvalue = open_upvalues; upvalue != nullptr; upvalue = upvalue->next) {
    if (upvalue->location != nullptr) {
      target.mark_value(*upvalue->location);
    }
  }
  for (const CallFrame& frame : call_stack) {
    if (frame.closure != nullptr) {
      target.mark_header(&frame.closure->header);
    }
  }
  for (const auto& entry : functions) {
    const auto* user = std::get_if<UserFunction>(&entry.second.implementation);
    if (user != nullptr && user->body != nullptr) {
      target.mark_header(&user->body->header);
    }
  }
}

std::size_t VM::frame_start() const {
  if (call_stack.empty()) {
    return 0;
  }
  return call_stack.back().binding_top;
}

std::uint64_t VM::push_work(std::optional<SymbolId> symbol) {
  const std::uint64_t id = next_work_id++;
  const std::uint64_t generation = next_work_generation++;
  work_stack.push_back(Work{id, generation, symbol});
  return id;
}

void VM::pop_top_work() {
  if (work_stack.empty()) {
    return;
  }
  const std::uint64_t id = work_stack.back().id;
  if (!call_stack.empty() && call_stack.back().work_id == id) {
    const std::size_t top = call_stack.back().binding_top;
    close_upvalues(top);
    bindings.resize(top);
    function_bindings.resize(call_stack.back().function_top);
    call_stack.pop_back();
  }
  work_stack.pop_back();
}

void VM::push_frame(std::optional<SymbolId> work_symbol, std::size_t capture_count) {
  const std::uint64_t id = push_work(work_symbol);
  call_stack.push_back(
      CallFrame{bindings.size(), function_bindings.size(), capture_count, id, nullptr});
}

void VM::pop_frame() {
  if (call_stack.empty()) {
    return;
  }
  const std::uint64_t id = call_stack.back().work_id;
  while (!work_stack.empty() && work_stack.back().id != id) {
    pop_top_work();
  }
  const std::size_t top = call_stack.back().binding_top;
  close_upvalues(top);
  bindings.resize(top);
  function_bindings.resize(call_stack.back().function_top);
  call_stack.pop_back();
  if (!work_stack.empty() && work_stack.back().id == id) {
    work_stack.pop_back();
  }
}

std::optional<Work> VM::find_work(SymbolId symbol) const {
  for (auto it = work_stack.rbegin(); it != work_stack.rend(); ++it) {
    if (it->symbol && *it->symbol == symbol) {
      return *it;
    }
  }
  return std::nullopt;
}

std::optional<Work> VM::find_work_newer_than(SymbolId symbol, std::uint64_t work_id) const {
  for (auto it = work_stack.rbegin(); it != work_stack.rend(); ++it) {
    if (it->id <= work_id) {
      break;
    }
    if (it->symbol && *it->symbol == symbol) {
      return *it;
    }
  }
  return std::nullopt;
}

std::optional<Work> VM::find_work_generation(SymbolId symbol, std::uint64_t generation) const {
  for (auto it = work_stack.rbegin(); it != work_stack.rend(); ++it) {
    if (it->symbol && *it->symbol == symbol && it->generation == generation) {
      return *it;
    }
  }
  return std::nullopt;
}

std::optional<ResolvedWorkCapture> VM::find_work_capture(SymbolId symbol) const {
  for (auto frame = call_stack.rbegin(); frame != call_stack.rend(); ++frame) {
    if (frame->closure == nullptr) {
      continue;
    }
    for (const WorkCapture& capture : frame->closure->works()) {
      if (capture.symbol == symbol) {
        return ResolvedWorkCapture{capture, frame->work_id};
      }
    }
  }
  return std::nullopt;
}

bool VM::declare_function(SymbolId symbol, Function function) {
  if (is_special_operator(symbol) || ctors.contains(symbol)) {
    return false;
  }
  const std::size_t start = call_stack.empty() ? 0 : call_stack.back().function_top;
  for (std::size_t i = function_bindings.size(); i > start; --i) {
    if (function_bindings[i - 1].symbol == symbol) {
      return false;
    }
  }
  function_bindings.push_back(FunctionBinding{symbol, std::move(function)});
  return true;
}

const Function* VM::lookup_function(SymbolId symbol) const {
  for (auto it = function_bindings.rbegin(); it != function_bindings.rend(); ++it) {
    if (it->symbol == symbol) {
      return &it->function;
    }
  }
  const auto found = functions.find(symbol);
  if (found != functions.end()) {
    return &found->second;
  }
  return nullptr;
}

void VM::push_binding(SymbolId symbol, Value value, Upvalue* upvalue) {
  bindings.push_back(Binding{symbol, value, upvalue});
}

bool VM::can_declare_binding(SymbolId symbol) const {
  const CallFrame& frame = call_stack.back();
  const std::size_t start = frame.binding_top + frame.capture_count;
  for (std::size_t i = bindings.size(); i > start; --i) {
    if (bindings[i - 1].symbol == symbol) {
      return false;
    }
  }
  return true;
}

bool VM::declare_binding(SymbolId symbol, Value value) {
  if (!can_declare_binding(symbol)) {
    return false;
  }
  bindings.push_back(Binding{symbol, value});
  return true;
}

bool VM::assign_binding(SymbolId symbol, Value value) {
  const std::size_t start = frame_start();
  for (std::size_t i = bindings.size(); i > start; --i) {
    Binding& binding = bindings[i - 1];
    if (binding.symbol != symbol) {
      continue;
    }
    binding.value = value;
    if (binding.upvalue != nullptr) {
      binding.upvalue->value() = value;
    }
    return true;
  }
  const auto global = variables.find(symbol);
  if (global != variables.end()) {
    global->second = value;
    return true;
  }
  return false;
}

std::optional<Value> VM::lookup_binding(SymbolId symbol) const {
  const std::size_t start = frame_start();
  for (std::size_t i = bindings.size(); i > start; --i) {
    const Binding& binding = bindings[i - 1];
    if (binding.symbol == symbol) {
      return binding.upvalue != nullptr ? binding.upvalue->value() : binding.value;
    }
  }
  const auto global = variables.find(symbol);
  if (global != variables.end()) {
    return global->second;
  }
  return std::nullopt;
}

Binding* VM::find_binding_in_frame(std::size_t frame, SymbolId symbol) {
  if (frame >= call_stack.size()) {
    return nullptr;
  }
  const std::size_t start = call_stack[frame].binding_top;
  const std::size_t end =
      frame + 1 < call_stack.size() ? call_stack[frame + 1].binding_top : bindings.size();
  for (std::size_t i = end; i > start; --i) {
    if (bindings[i - 1].symbol == symbol) {
      return &bindings[i - 1];
    }
  }
  return nullptr;
}

Upvalue* VM::capture_upvalue(Value* location, SymbolId symbol) {
  for (Upvalue* upvalue = open_upvalues; upvalue != nullptr; upvalue = upvalue->next) {
    if (upvalue->location == location) {
      return upvalue;
    }
  }
  upvalue_pool.push_back(Upvalue{symbol, location, Value::nil(), open_upvalues, true});
  open_upvalues = &upvalue_pool.back();
  return open_upvalues;
}

Upvalue* VM::capture_closed(SymbolId symbol, Value value, bool resolved) {
  upvalue_pool.push_back(Upvalue{symbol, nullptr, value, nullptr, resolved});
  Upvalue* upvalue = &upvalue_pool.back();
  upvalue->location = &upvalue->closed;
  return upvalue;
}

EmissionScope::EmissionScope(VM& vm_ref, std::vector<Value>& emissions)
    : vm(vm_ref), previous(vm_ref.emission_sink) {
  vm.emission_sink = &emissions;
}

EmissionScope::~EmissionScope() { vm.emission_sink = previous; }

ReadContextScope::ReadContextScope(VM& target, ReadContext& context)
    : vm(target), previous(target.read_context) {
  vm.read_context = &context;
}

ReadContextScope::~ReadContextScope() { vm.read_context = previous; }

void VM::close_upvalues(std::size_t top) {
  Upvalue** link = &open_upvalues;
  while (*link != nullptr) {
    Upvalue* upvalue = *link;
    bool below = false;
    for (std::size_t i = top; i < bindings.size(); ++i) {
      if (upvalue->location == &bindings[i].value) {
        below = true;
        break;
      }
    }
    if (below) {
      upvalue->close();
      *link = upvalue->next;
    } else {
      link = &upvalue->next;
    }
  }
}

}
