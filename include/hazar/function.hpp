#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>
#include <variant>
#include <vector>

#include <hazar/value.hpp>

namespace hazar {

struct VM;

constexpr std::uint32_t VARIADIC = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint64_t NO_WORK = 0;

enum class ResultKind : std::uint8_t {
  NORMAL,
  INTERRUPT,
  EXIT,
};

struct Result {
  ResultKind kind = ResultKind::NORMAL;
  std::uint64_t discriminant = NO_WORK;

  static Result normal() { return Result{ResultKind::NORMAL, NO_WORK}; }
  static Result interrupt() { return Result{ResultKind::INTERRUPT, NO_WORK}; }
  static Result exit(std::uint64_t target) { return Result{ResultKind::EXIT, target}; }

  bool is_normal() const { return kind == ResultKind::NORMAL; }
  bool is_interrupt() const { return kind == ResultKind::INTERRUPT; }
  bool is_exit() const { return kind == ResultKind::EXIT; }
};

using NativeFunction = std::function<Result(
    VM& vm, std::span<Value> args, std::vector<Value>& emissions, SourceLocation call_site)>;

struct UserFunction {
  Closure* body = nullptr;
  std::vector<SymbolId> parameters;
  std::optional<SymbolId> rest;
};

namespace vm {
namespace eval {
Result invoke_user_function(VM& vm, const UserFunction& function, std::span<Value> args,
                            std::vector<Value>& emissions, SourceLocation call_site,
                            std::optional<SymbolId> name);
}
}

struct Function {
  std::uint32_t lower = 0;
  std::uint32_t upper = VARIADIC;
  bool is_macro = false;
  bool expand_emissions = true;
  std::optional<SymbolId> name;
  std::variant<NativeFunction, UserFunction> implementation;

  bool is_variadic() const;
  bool accepts(std::size_t count) const;
  Result invoke(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                SourceLocation call_site) const;
};

inline bool Function::is_variadic() const { return upper == VARIADIC; }

inline bool Function::accepts(std::size_t count) const {
  if (count < lower) {
    return false;
  }
  return upper == VARIADIC || count <= upper;
}

inline Result Function::invoke(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                               SourceLocation call_site) const {
  return std::visit(
      [&](const auto& implementation) -> Result {
        using Implementation = std::decay_t<decltype(implementation)>;
        if constexpr (std::is_same_v<Implementation, NativeFunction>) {
          return implementation(vm, args, emissions, call_site);
        } else {
          return hazar::vm::eval::invoke_user_function(vm, implementation, args, emissions,
                                                       call_site, name);
        }
      },
      implementation);
}

}
