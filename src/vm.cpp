#include <hazar/vm.hpp>

#include <hazar/vm/builtins.hpp>

#include <utility>

namespace hazar {

VM::VM(std::string source) : reader(std::move(source)) { vm::builtins::register_builtins(*this); }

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

}
