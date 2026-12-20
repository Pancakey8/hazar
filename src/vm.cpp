#include <hazar/vm.hpp>

#include <hazar/vm/builtins.hpp>

#include <utility>

namespace hazar {

VM::VM(std::string source) : reader(std::move(source)) { vm::builtins::register_builtins(*this); }

bool VM::define_function(std::string_view name, Function function) {
  const std::string key(name);
  if (ctors.contains(key)) {
    return false;
  }
  functions.insert_or_assign(key, std::move(function));
  return true;
}

std::optional<std::uint32_t> VM::define_ctor(std::string_view name) {
  const std::string key(name);
  if (functions.contains(key)) {
    return std::nullopt;
  }
  auto [it, inserted] = ctors.try_emplace(key, next_ctor_kind);
  if (inserted) {
    ++next_ctor_kind;
  }
  return it->second;
}

std::optional<std::uint32_t> VM::ctor_kind(std::string_view name) const {
  const auto it = ctors.find(std::string(name));
  if (it == ctors.end()) {
    return std::nullopt;
  }
  return it->second;
}

}
