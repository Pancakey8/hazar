#include <hazar/vm/builtins.hpp>

#include <hazar/fixed_string.hpp>
#include <hazar/vm.hpp>
#include <hazar/vm/eval.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hazar {
namespace vm {
namespace builtins {
namespace {

Function make_function(std::uint32_t lower, std::uint32_t upper, NativeFunction implementation,
                       bool is_macro = false) {
  Function function;
  function.lower = lower;
  function.upper = upper;
  function.is_macro = is_macro;
  function.implementation = std::move(implementation);
  return function;
}

std::array<Value, 1> one_field(const Value& value) { return {value}; }

Value make_diagnostic(VM& vm, std::optional<SymbolId> symbol, std::string_view message,
                      SourceLocation location) {
  if (!symbol) {
    return Value::nil(location);
  }
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const auto fields = one_field(message_value);
  return vm.make_object(*symbol, fields, location);
}

void emit_warning(VM& vm, std::vector<Value>& emissions, std::string_view message,
                  SourceLocation location) {
  emissions.push_back(make_diagnostic(vm, vm.warn_symbol, message, location));
}

Result emit_error(VM& vm, std::vector<Value>& emissions, std::string_view message,
                  SourceLocation location) {
  emissions.clear();
  emissions.push_back(make_diagnostic(vm, vm.error_symbol, message, location));
  return Result::interrupt();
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
      2, VARIADIC,
      [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
         SourceLocation call_site) -> Result {
        constexpr std::string_view operation = Operation.view();
        const SourceLocation location = call_site;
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
        return Result::normal();
      });
}

Result call_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location, SymbolId work_symbol) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "call expects one argument", location);
  }
  if (!args[0].is_closure() || args[0].closure == nullptr) {
    return emit_error(vm, emissions, "call expects a closure", location);
  }
  return eval::invoke_closure(vm, args[0].closure, emissions, location, work_symbol);
}

Result do_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions, SourceLocation) {
  EmissionScope emission_scope(vm, emissions);
  std::vector<Value> last_values;
  std::vector<Value> diagnostics;
  GCRoot last_root(vm.heap, &last_values);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  for (const Value& arg : args) {
    std::vector<Value> result;
    GCRoot result_root(vm.heap, &result);
    Result status = eval::evaluate_value(vm, arg, result);
    if (!status.is_normal()) {
      if (status.is_exit()) {
        emissions.insert(emissions.end(), result.begin(), result.end());
        return status;
      }
      emissions = std::move(result);
      return status;
    }
    std::vector<Value> values;
    std::vector<Value> arg_diagnostics;
    GCRoot values_root(vm.heap, &values);
    GCRoot arg_diagnostics_root(vm.heap, &arg_diagnostics);
    eval::split_emissions(vm, result, values, arg_diagnostics);
    last_values = std::move(values);
    diagnostics.insert(diagnostics.end(), arg_diagnostics.begin(), arg_diagnostics.end());
  }
  emissions.insert(emissions.end(), last_values.begin(), last_values.end());
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result quiet_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation) {
  if (args.empty()) {
    return Result::normal();
  }
  EmissionScope emission_scope(vm, emissions);
  std::vector<Value> result;
  GCRoot result_root(vm.heap, &result);
  Result status = eval::evaluate_value(vm, args.front(), result);
  if (!status.is_normal()) {
    if (status.is_exit()) {
      emissions.insert(emissions.end(), result.begin(), result.end());
      return status;
    }
    emissions = std::move(result);
    return status;
  }
  std::vector<Value> values;
  std::vector<Value> diagnostics;
  eval::split_emissions(vm, result, values, diagnostics);
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Function make_constructor_wrap(SymbolId ctor_symbol) {
  return make_function(1, VARIADIC,
                       [ctor_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                     SourceLocation location) -> Result {
                         const std::span<const Value> fields(args.data(), args.size());
                         emissions.push_back(vm.make_object(ctor_symbol, fields, location));
                         return Result::normal();
                       });
}

Function make_heading_reader(SymbolId ctor_symbol) {
  return make_function(0, 0,
                       [ctor_symbol](VM& vm, std::span<Value>, std::vector<Value>& emissions,
                                     SourceLocation) -> Result {
                         while (!vm.reader.at_end() &&
                                (vm.reader.peek() == ' ' || vm.reader.peek() == '\t')) {
                           vm.reader.advance(1);
                         }
                         std::vector<Value> content;
                         std::vector<Value> warnings;
                         GCRoot content_root(vm.heap, &content);
                         GCRoot warnings_root(vm.heap, &warnings);
                         vm.reader.read_line_contents(vm, content, warnings);
                         if (content.empty()) {
                           vm.reader.fail_handler();
                           return Result::normal();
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
                         emissions.push_back(vm.make_object(ctor_symbol, fields, location));
                         emissions.insert(emissions.end(), warnings.begin(), warnings.end());
                         return Result::normal();
                       });
}

void register_variables(VM& vm) {
  vm.variables.insert_or_assign(vm.intern("nil"), Value::nil());
  vm.variables.insert_or_assign(vm.intern("true"), Value::from_bool(true));
  vm.variables.insert_or_assign(vm.intern("false"), Value::from_bool(false));
}

void register_constructors(VM& vm) {
  constexpr std::array<std::string_view, 7> names = {
      "error", "warn", "italic", "bold", "heading1", "heading2", "heading3",
  };
  for (const std::string_view name : names) {
    (void)vm.define_ctor(name);
  }
  vm.error_symbol = vm.ctor_symbol("error");
  vm.warn_symbol = vm.ctor_symbol("warn");
}

void register_functions(VM& vm) {
  (void)vm.define_function("add", make_arithmetic_function<fixed_string("add")>());
  (void)vm.define_function("sub", make_arithmetic_function<fixed_string("sub")>());
  (void)vm.define_function("mult", make_arithmetic_function<fixed_string("mult")>());
  (void)vm.define_function("div", make_arithmetic_function<fixed_string("div")>());
  const SymbolId call_symbol = vm.intern("call");
  (void)vm.define_function(
      "call",
      make_function(1, 1,
                    [call_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                      return call_function(vm, args, emissions, location, call_symbol);
                    }));
  (void)vm.define_function("do", make_function(1, VARIADIC, do_function, true));
  (void)vm.define_function("quiet", make_function(1, 1, quiet_function, true));
  vm.let_symbol = vm.intern("let");
  vm.block_symbol = vm.intern("block");
  vm.rawblock_symbol = vm.intern("rawblock");
  vm.emit_symbol = vm.intern("emit");
  vm.throw_symbol = vm.intern("throw");
  vm.exit_symbol = vm.intern("exit");
  vm.label_symbol = vm.intern("label");
}

void register_escapes(VM& vm) {
  vm.wrap_escapes.insert("*", make_constructor_wrap(vm.intern("bold")));
  vm.wrap_escapes.insert("/", make_constructor_wrap(vm.intern("italic")));
  vm.read_escapes.insert("=", ReadingHandler{false, make_heading_reader(vm.intern("heading1"))});
  vm.read_escapes.insert("==", ReadingHandler{false, make_heading_reader(vm.intern("heading2"))});
  vm.read_escapes.insert("===", ReadingHandler{false, make_heading_reader(vm.intern("heading3"))});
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
