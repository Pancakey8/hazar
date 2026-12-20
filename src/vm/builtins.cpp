#include <hazar/vm/builtins.hpp>

#include <hazar/fixed_string.hpp>
#include <hazar/vm.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hazar {
namespace vm {
namespace builtins {
namespace {

Function make_function(std::uint32_t lower, std::uint32_t upper, NativeFunction implementation) {
  Function function;
  function.lower = lower;
  function.upper = upper;
  function.implementation = std::move(implementation);
  return function;
}

std::array<Value, 1> one_field(const Value& value) { return {value}; }

Value make_warning(VM& vm, std::string_view message, SourceLocation location) {
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const auto fields = one_field(message_value);
  return vm.reader.make_ctor(vm, "warn", fields, location);
}

void emit_warning(VM& vm, std::vector<Value>& emissions, std::string_view message,
                  SourceLocation location) {
  emissions.push_back(make_warning(vm, message, location));
}

bool emit_error(VM& vm, std::vector<Value>& emissions, std::string_view message,
                SourceLocation location) {
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const auto fields = one_field(message_value);
  emissions.clear();
  emissions.push_back(vm.reader.make_ctor(vm, "error", fields, location));
  return true;
}

std::string string_argument(const Value& value) {
  if (!value.is_string() || value.string == nullptr) {
    return {};
  }
  return std::string(value.string->view());
}

bool all_numbers(std::span<Value> args) {
  for (const Value& arg : args) {
    if (!arg.is_int() && !arg.is_float()) {
      return false;
    }
  }
  return true;
}

std::int64_t saturating_add(std::int64_t a, std::int64_t b, bool& overflow) {
  std::int64_t result = 0;
  if (__builtin_add_overflow(a, b, &result)) {
    overflow = true;
    return b >= 0 ? std::numeric_limits<std::int64_t>::max()
                  : std::numeric_limits<std::int64_t>::min();
  }
  return result;
}

std::int64_t saturating_sub(std::int64_t a, std::int64_t b, bool& overflow) {
  std::int64_t result = 0;
  if (__builtin_sub_overflow(a, b, &result)) {
    overflow = true;
    return b < 0 ? std::numeric_limits<std::int64_t>::max()
                 : std::numeric_limits<std::int64_t>::min();
  }
  return result;
}

std::int64_t saturating_mul(std::int64_t a, std::int64_t b, bool& overflow) {
  std::int64_t result = 0;
  if (__builtin_mul_overflow(a, b, &result)) {
    overflow = true;
    const bool negative = (a < 0) != (b < 0);
    return negative ? std::numeric_limits<std::int64_t>::min()
                    : std::numeric_limits<std::int64_t>::max();
  }
  return result;
}

template <FixedString Operation> Function make_arithmetic_function() {
  return make_function(
      2, VARIADIC, [](VM& vm, std::span<Value> args, std::vector<Value>& emissions) -> bool {
        constexpr std::string_view operation = Operation.view();
        const SourceLocation location = vm.reader.current_location();
        if (args.size() < 2) {
          return emit_error(vm, emissions, "not enough arguments", location);
        }
        if (!all_numbers(args)) {
          return emit_error(vm, emissions, "arguments must be numbers", location);
        }
        bool use_float = false;
        for (const Value& arg : args) {
          use_float = use_float || arg.is_float();
        }
        bool overflow = false;
        bool zero_division = false;
        if (use_float) {
          double accumulator =
              args[0].is_float() ? args[0].floating : static_cast<double>(args[0].integer);
          for (std::size_t i = 1; i < args.size(); ++i) {
            const double operand =
                args[i].is_float() ? args[i].floating : static_cast<double>(args[i].integer);
            if constexpr (operation == "add") {
              accumulator += operand;
            } else if constexpr (operation == "sub") {
              accumulator -= operand;
            } else if constexpr (operation == "mult") {
              accumulator *= operand;
            } else {
              if (operand == 0.0) {
                accumulator = 0.0;
                zero_division = true;
              } else {
                accumulator /= operand;
              }
            }
            if (!std::isfinite(accumulator)) {
              overflow = true;
            }
          }
          emissions.push_back(Value::from_float(accumulator, location));
        } else {
          std::int64_t accumulator = args[0].integer;
          for (std::size_t i = 1; i < args.size(); ++i) {
            const std::int64_t operand = args[i].integer;
            if constexpr (operation == "add") {
              accumulator = saturating_add(accumulator, operand, overflow);
            } else if constexpr (operation == "sub") {
              accumulator = saturating_sub(accumulator, operand, overflow);
            } else if constexpr (operation == "mult") {
              accumulator = saturating_mul(accumulator, operand, overflow);
            } else {
              if (operand == 0) {
                accumulator = 0;
                zero_division = true;
              } else if (accumulator == std::numeric_limits<std::int64_t>::min() && operand == -1) {
                accumulator = std::numeric_limits<std::int64_t>::max();
                overflow = true;
              } else {
                accumulator /= operand;
              }
            }
          }
          emissions.push_back(Value::from_int(accumulator, location));
        }
        if (overflow) {
          emit_warning(vm, emissions, "arithmetic overflow", location);
        }
        if (zero_division) {
          emit_warning(vm, emissions, "division by zero", location);
        }
        return false;
      });
}

bool let_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions) {
  const SourceLocation location = vm.reader.current_location();
  if (args.size() != 2) {
    return emit_error(vm, emissions, "let expects two arguments", location);
  }
  if (!args[0].is_string() || args[0].string == nullptr) {
    return emit_error(vm, emissions, "let expects a string name", location);
  }
  const std::string name = string_argument(args[0]);
  if (vm.variables.contains(name)) {
    return emit_error(vm, emissions, "variable already defined", location);
  }
  vm.variables.emplace(name, args[1]);
  emissions.push_back(args[1]);
  return false;
}

bool var_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions) {
  const SourceLocation location = vm.reader.current_location();
  if (args.size() != 1) {
    return emit_error(vm, emissions, "var expects one argument", location);
  }
  if (!args[0].is_string() || args[0].string == nullptr) {
    return emit_error(vm, emissions, "var expects a string name", location);
  }
  const std::string name = string_argument(args[0]);
  const auto it = vm.variables.find(name);
  if (it != vm.variables.end()) {
    emissions.push_back(it->second);
    return false;
  }
  emissions.push_back(Value::nil(location));
  emit_warning(vm, emissions, "unresolved variable", location);
  return false;
}

template <FixedString Constructor> Function make_constructor_wrap() {
  return make_function(
      1, VARIADIC, [](VM& vm, std::span<Value> args, std::vector<Value>& emissions) -> bool {
        const SourceLocation location = vm.reader.current_location();
        const std::span<const Value> fields(args.data(), args.size());
        emissions.push_back(vm.reader.make_ctor(vm, Constructor.view(), fields, location));
        return false;
      });
}

template <FixedString Constructor> Function make_heading_reader() {
  return make_function(0, 0, [](VM& vm, std::span<Value>, std::vector<Value>& emissions) -> bool {
    while (!vm.reader.at_end() && (vm.reader.peek() == ' ' || vm.reader.peek() == '\t')) {
      vm.reader.advance(1);
    }
    std::vector<Value> content;
    vm.reader.read_line_contents(vm, content);
    if (content.empty()) {
      vm.reader.fail_handler();
      return false;
    }
    if (!vm.reader.at_end() && vm.reader.peek() == '\r') {
      vm.reader.advance(1);
      if (!vm.reader.at_end() && vm.reader.peek() == '\n') {
        vm.reader.advance(1);
      }
    } else if (!vm.reader.at_end() && vm.reader.peek() == '\n') {
      vm.reader.advance(1);
    }
    const SourceLocation location = vm.reader.current_location();
    const std::span<const Value> fields(content.data(), content.size());
    emissions.push_back(vm.reader.make_ctor(vm, Constructor.view(), fields, location));
    return false;
  });
}

void register_variables(VM& vm) {
  vm.variables.insert_or_assign("nil", Value::nil());
  vm.variables.insert_or_assign("true", Value::from_bool(true));
  vm.variables.insert_or_assign("false", Value::from_bool(false));
}

void register_constructors(VM& vm) {
  constexpr std::array<std::string_view, 7> names = {
      "error", "warn", "italic", "bold", "heading1", "heading2", "heading3",
  };
  for (const std::string_view name : names) {
    (void)vm.define_ctor(name);
  }
}

void register_functions(VM& vm) {
  (void)vm.define_function("add", make_arithmetic_function<fixed_string("add")>());
  (void)vm.define_function("sub", make_arithmetic_function<fixed_string("sub")>());
  (void)vm.define_function("mult", make_arithmetic_function<fixed_string("mult")>());
  (void)vm.define_function("div", make_arithmetic_function<fixed_string("div")>());
  (void)vm.define_function("let", make_function(2, 2, let_function));
  (void)vm.define_function("var", make_function(1, 1, var_function));
}

void register_escapes(VM& vm) {
  vm.wrap_escapes.insert("*", make_constructor_wrap<fixed_string("bold")>());
  vm.wrap_escapes.insert("/", make_constructor_wrap<fixed_string("italic")>());
  vm.read_escapes.insert("=",
                         ReadingHandler{false, make_heading_reader<fixed_string("heading1")>()});
  vm.read_escapes.insert("==",
                         ReadingHandler{false, make_heading_reader<fixed_string("heading2")>()});
  vm.read_escapes.insert("===",
                         ReadingHandler{false, make_heading_reader<fixed_string("heading3")>()});
}

}

void register_builtins(VM& vm) {
  register_variables(vm);
  register_constructors(vm);
  register_functions(vm);
  register_escapes(vm);
}

}
}
}
