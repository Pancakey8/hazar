#include <hazar/vm.hpp>

#include <hazar/vm/builtins.hpp>

#include <utility>

namespace hazar {

VM::VM(std::string source) : reader(std::move(source)) {
  heap.set_root_marker([this](Heap& target) { mark_roots(target); });
  push_frame(std::nullopt, 0);
  vm::builtins::register_builtins(*this);
}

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

bool VM::define_function(std::string_view name, Function function) {
  const SymbolId symbol = intern(name);
  if (ctors.contains(symbol)) {
    return false;
  }
  functions.insert_or_assign(symbol, std::move(function));
  return true;
}

std::optional<SymbolId> VM::define_ctor(std::string_view name) {
  const SymbolId symbol = intern(name);
  if (functions.contains(symbol)) {
    return std::nullopt;
  }
  ctors.insert(symbol);
  return symbol;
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
  }
  for (Upvalue* upvalue = open_upvalues; upvalue != nullptr; upvalue = upvalue->next) {
    if (upvalue->location != nullptr) {
      target.mark_value(*upvalue->location);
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
  work_stack.push_back(Work{id, symbol});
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
    call_stack.pop_back();
  }
  work_stack.pop_back();
}

void VM::push_frame(std::optional<SymbolId> work_symbol, std::size_t capture_count) {
  const std::uint64_t id = push_work(work_symbol);
  call_stack.push_back(CallFrame{bindings.size(), capture_count, id});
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
  call_stack.pop_back();
  if (!work_stack.empty() && work_stack.back().id == id) {
    work_stack.pop_back();
  }
}

void VM::push_binding(SymbolId symbol, Value value) { bindings.push_back(Binding{symbol, value}); }

bool VM::declare_binding(SymbolId symbol, Value value) {
  const CallFrame& frame = call_stack.back();
  const std::size_t start = frame.binding_top + frame.capture_count;
  for (std::size_t i = bindings.size(); i > start; --i) {
    if (bindings[i - 1].symbol == symbol) {
      return false;
    }
  }
  bindings.push_back(Binding{symbol, value});
  return true;
}

std::optional<Value> VM::lookup_binding(SymbolId symbol) const {
  const std::size_t start = frame_start();
  for (std::size_t i = bindings.size(); i > start; --i) {
    if (bindings[i - 1].symbol == symbol) {
      return bindings[i - 1].value;
    }
  }
  const auto global = variables.find(symbol);
  if (global != variables.end()) {
    return global->second;
  }
  return std::nullopt;
}

Value* VM::find_binding_in_frame(std::size_t frame, SymbolId symbol) {
  if (frame >= call_stack.size()) {
    return nullptr;
  }
  const std::size_t start = call_stack[frame].binding_top;
  const std::size_t end =
      frame + 1 < call_stack.size() ? call_stack[frame + 1].binding_top : bindings.size();
  for (std::size_t i = end; i > start; --i) {
    if (bindings[i - 1].symbol == symbol) {
      return &bindings[i - 1].value;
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
