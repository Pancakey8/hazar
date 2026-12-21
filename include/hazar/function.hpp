#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <variant>
#include <vector>

#include <hazar/value.hpp>

namespace hazar {

struct VM;

constexpr std::uint32_t VARIADIC = std::numeric_limits<std::uint32_t>::max();

using NativeFunction = std::function<bool(VM& vm, std::span<Value> args,
                                          std::vector<Value>& emissions, SourceLocation call_site)>;

struct Function {
  std::uint32_t lower = 0;
  std::uint32_t upper = VARIADIC;
  bool is_macro = false;
  std::variant<NativeFunction> implementation;

  bool is_variadic() const;
  bool accepts(std::size_t count) const;
  bool invoke(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
              SourceLocation call_site) const;
};

inline bool Function::is_variadic() const { return upper == VARIADIC; }

inline bool Function::accepts(std::size_t count) const {
  if (count < lower) {
    return false;
  }
  return upper == VARIADIC || count <= upper;
}

inline bool Function::invoke(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                             SourceLocation call_site) const {
  return std::visit(
      [&](const auto& function) -> bool { return function(vm, args, emissions, call_site); },
      implementation);
}

}
