#include <hazar/vm/builtins.hpp>

#include <hazar/fixed_string.hpp>
#include <hazar/hash_reader.hpp>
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
                       bool is_macro = false, bool expand_emissions = true) {
  Function function;
  function.lower = lower;
  function.upper = upper;
  function.is_macro = is_macro;
  function.expand_emissions = expand_emissions;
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

Result eq_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                   SourceLocation location) {
  (void)vm;
  if (args.size() != 2) {
    return emit_error(vm, emissions, "eq expects two arguments", location);
  }
  emissions.push_back(Value::from_bool(values_equal(args[0], args[1]), location));
  return Result::normal();
}

Result neq_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  (void)vm;
  if (args.size() != 2) {
    return emit_error(vm, emissions, "neq expects two arguments", location);
  }
  emissions.push_back(Value::from_bool(!values_equal(args[0], args[1]), location));
  return Result::normal();
}

Result not_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "not expects one argument", location);
  }
  if (!args[0].is_bool()) {
    return emit_error(vm, emissions, "not expects a boolean", location);
  }
  emissions.push_back(Value::from_bool(!args[0].boolean, location));
  return Result::normal();
}

template <bool IsAnd>
Result logical_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                        SourceLocation location) {
  if (args.empty()) {
    return emit_error(
        vm, emissions,
        IsAnd ? "and expects at least one argument" : "or expects at least one argument", location);
  }
  bool result = IsAnd;
  for (const Value& arg : args) {
    if (!arg.is_bool()) {
      return emit_error(vm, emissions, IsAnd ? "and expects booleans" : "or expects booleans",
                        location);
    }
    if constexpr (IsAnd) {
      result = result && arg.boolean;
    } else {
      result = result || arg.boolean;
    }
  }
  emissions.push_back(Value::from_bool(result, location));
  return Result::normal();
}

enum class OrderOperation {
  LESS,
  GREATER,
  LESS_EQUAL,
  GREATER_EQUAL,
};

template <OrderOperation Operation>
Result compare_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                        SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "comparison expects two arguments", location);
  }
  const ValueOrder order = compare_values(args[0], args[1]);
  bool result = false;
  bool incomparable = false;
  if (order == ValueOrder::INCOMPARABLE) {
    const bool numeric_pair =
        (args[0].is_int() || args[0].is_float()) && (args[1].is_int() || args[1].is_float());
    incomparable = !numeric_pair;
  } else if constexpr (Operation == OrderOperation::LESS) {
    result = order == ValueOrder::LESS;
  } else if constexpr (Operation == OrderOperation::GREATER) {
    result = order == ValueOrder::GREATER;
  } else if constexpr (Operation == OrderOperation::LESS_EQUAL) {
    result = order == ValueOrder::LESS || order == ValueOrder::EQUAL;
  } else {
    result = order == ValueOrder::GREATER || order == ValueOrder::EQUAL;
  }
  emissions.push_back(Value::from_bool(result, location));
  if (incomparable) {
    emit_warning(vm, emissions, "incomparable types", location);
  }
  return Result::normal();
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

Result id_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                   SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "id expects one argument", location);
  }
  emissions.push_back(args[0]);
  return Result::normal();
}

Result len_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "len expects one argument", location);
  }
  if (args[0].is_string() && args[0].string != nullptr) {
    const std::string_view text = args[0].string->view();
    std::int64_t count = 0;
    for (const char c : text) {
      if ((static_cast<unsigned char>(c) & 0xC0u) != 0x80u) {
        ++count;
      }
    }
    emissions.push_back(Value::from_int(count, location));
    return Result::normal();
  }
  if (args[0].is_array() && args[0].array != nullptr) {
    emissions.push_back(
        Value::from_int(static_cast<std::int64_t>(args[0].array->length), location));
    return Result::normal();
  }
  return emit_error(vm, emissions, "len expects a string or array", location);
}

Result call_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location, SymbolId work_symbol) {
  if (args.empty()) {
    return emit_error(vm, emissions, "call expects a closure", location);
  }
  const Value& callee = args.back();
  if (!callee.is_closure() || callee.closure == nullptr) {
    return emit_error(vm, emissions, "call expects a closure", location);
  }
  const std::span<Value> call_args(args.data(), args.size() - 1);
  return eval::invoke_closure_with_args(vm, callee.closure, call_args, emissions, location,
                                        work_symbol);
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

Result array_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  Array* array = vm.heap.allocate_array(args.size());
  std::span<Value> slots = array->slots();
  for (std::size_t i = 0; i < args.size(); ++i) {
    slots[i] = args[i];
  }
  array->length = args.size();
  emissions.push_back(Value::from_array(array, location));
  return Result::normal();
}

Result any_function(VM& vm, std::span<Value>, std::vector<Value>& emissions,
                    SourceLocation location) {
  static std::uint64_t counter = 0;
  std::string name = "any";
  name.append(std::to_string(counter));
  ++counter;
  emissions.push_back(Value::from_symbol(vm.intern(name), location));
  return Result::normal();
}

bool array_argument(const Value& value) { return value.is_array() && value.array != nullptr; }

Result push_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location) {
  if (!array_argument(args[0])) {
    return emit_error(vm, emissions, "push expects an array", location);
  }
  Array* array = args[0].array;
  vm.heap.array_reserve(*array, array->length + 1);
  array->slots()[array->length] = args[1];
  ++array->length;
  emissions.push_back(args[0]);
  return Result::normal();
}

Result pop_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (!array_argument(args[0])) {
    return emit_error(vm, emissions, "pop expects an array", location);
  }
  Array* array = args[0].array;
  if (array->length == 0) {
    emissions.push_back(Value::nil(location));
    emit_warning(vm, emissions, "pop from empty array", location);
    return Result::normal();
  }
  --array->length;
  Value value = array->slots()[array->length];
  array->slots()[array->length] = Value::nil();
  emissions.push_back(value);
  return Result::normal();
}

Result forever_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                        SourceLocation location, SymbolId work_symbol) {
  if (args.size() != 1 || !args[0].is_closure() || args[0].closure == nullptr) {
    return emit_error(vm, emissions, "forever expects a closure", location);
  }
  std::vector<Value> diagnostics;
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  for (;;) {
    std::vector<Value> iteration;
    GCRoot iteration_root(vm.heap, &iteration);
    const Result status =
        eval::invoke_closure(vm, args[0].closure, iteration, location, work_symbol);
    std::vector<Value> values;
    std::vector<Value> iteration_diagnostics;
    GCRoot values_root(vm.heap, &values);
    GCRoot iteration_diagnostics_root(vm.heap, &iteration_diagnostics);
    eval::split_emissions(vm, iteration, values, iteration_diagnostics);
    emissions.insert(emissions.end(), values.begin(), values.end());
    diagnostics.insert(diagnostics.end(), iteration_diagnostics.begin(),
                       iteration_diagnostics.end());
    if (!status.is_normal()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return status;
    }
  }
}

Result loop_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "loop expects one argument", location);
  }
  const SymbolId break_symbol = vm.intern("break");
  const SymbolId continue_symbol = vm.intern("continue");
  const SymbolId call_symbol = vm.intern("call");
  const SymbolId forever_symbol = vm.intern("forever");
  std::vector<Value> built;
  GCRoot built_root(vm.heap, &built);
  {
    const std::array<Value, 1> fields{args[0]};
    built.push_back(vm.make_object(call_symbol, fields, location));
  }
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(*vm.block_symbol, fields, location));
  }
  {
    const std::array<Value, 2> fields{Value::from_symbol(continue_symbol), built.back()};
    built.push_back(vm.make_object(*vm.label_symbol, fields, location));
  }
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(*vm.block_symbol, fields, location));
  }
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(forever_symbol, fields, location));
  }
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(*vm.block_symbol, fields, location));
  }
  {
    const std::array<Value, 2> fields{Value::from_symbol(break_symbol), built.back()};
    built.push_back(vm.make_object(*vm.label_symbol, fields, location));
  }
  emissions.push_back(built.back());
  return Result::normal();
}

Result while_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "while expects a condition and a closure", location);
  }
  const SymbolId break_symbol = vm.intern("break");
  const SymbolId call_symbol = vm.intern("call");
  const SymbolId loop_symbol = vm.intern("loop");
  std::vector<Value> built;
  GCRoot built_root(vm.heap, &built);
  {
    const std::array<Value, 2> fields{Value::from_symbol(break_symbol), Value::from_bool(true)};
    built.push_back(vm.make_object(*vm.exit_symbol, fields, location));
  }
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(*vm.block_symbol, fields, location));
  }
  const Value exit_block = built.back();
  built.push_back(vm.make_object(*vm.any_symbol, {}, location));
  const Value any_pattern = built.back();
  {
    const std::array<Value, 1> fields{args[1]};
    built.push_back(vm.make_object(call_symbol, fields, location));
  }
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(*vm.block_symbol, fields, location));
  }
  const Value call_block = built.back();
  const std::array<Value, 7> match_fields{
      args[0],   Value::from_bool(false), exit_block, Value::nil(), exit_block, any_pattern,
      call_block};
  built.push_back(vm.make_object(*vm.match_symbol, match_fields, location));
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(*vm.block_symbol, fields, location));
  }
  {
    const std::array<Value, 1> fields{built.back()};
    built.push_back(vm.make_object(loop_symbol, fields, location));
  }
  emissions.push_back(built.back());
  return Result::normal();
}

bool read_symbol_array(VM& vm, const Value& value, std::vector<SymbolId>& out) {
  if (value.is_array() && value.array != nullptr) {
    for (const Value& element : value.array->elements()) {
      if (!element.is_symbol()) {
        return false;
      }
      out.push_back(element.symbol);
    }
    return true;
  }
  if (value.is_object() && value.object != nullptr && vm.array_symbol &&
      value.object->ctor_symbol == *vm.array_symbol) {
    for (const Value& field : value.object->fields()) {
      if (!field.is_symbol()) {
        return false;
      }
      out.push_back(field.symbol);
    }
    return true;
  }
  return false;
}

bool has_duplicate(std::span<const SymbolId> symbols) {
  for (std::size_t i = 0; i < symbols.size(); ++i) {
    for (std::size_t j = i + 1; j < symbols.size(); ++j) {
      if (symbols[i] == symbols[j]) {
        return true;
      }
    }
  }
  return false;
}

Result analyze_function_body(VM& vm, const Value& required_value, const Value& optional_value,
                             const Value& rest_value, const Value& body_value,
                             std::string_view kind, bool is_macro, std::optional<SymbolId> name,
                             std::vector<Value>& emissions, SourceLocation location,
                             Function* function_out, Closure** closure_out) {
  std::vector<SymbolId> required;
  std::vector<SymbolId> optional;
  if (!read_symbol_array(vm, required_value, required)) {
    std::string message(kind);
    message.append(" expects an array of required arguments");
    return emit_error(vm, emissions, message, location);
  }
  if (!read_symbol_array(vm, optional_value, optional)) {
    std::string message(kind);
    message.append(" expects an array of optional arguments");
    return emit_error(vm, emissions, message, location);
  }
  std::vector<SymbolId> named_parameters = required;
  named_parameters.insert(named_parameters.end(), optional.begin(), optional.end());
  std::optional<SymbolId> rest_name;
  RestKind rest_kind = RestKind::NONE;
  bool has_rest = false;
  if (rest_value.is_symbol()) {
    rest_name = rest_value.symbol;
    rest_kind = RestKind::NAMED;
    has_rest = true;
  } else if (rest_value.is_bool() && rest_value.boolean) {
    rest_kind = RestKind::UNNAMED;
    has_rest = true;
  } else if (!rest_value.is_nil()) {
    std::string message(kind);
    message.append(" expects a rest argument descriptor");
    return emit_error(vm, emissions, message, location);
  }
  std::vector<SymbolId> parameters = named_parameters;
  if (rest_name) {
    parameters.push_back(*rest_name);
  }
  if (has_duplicate(parameters)) {
    std::string message(kind);
    message.append(" has duplicate arguments");
    return emit_error(vm, emissions, message, location);
  }
  if (!body_value.is_object() || body_value.object == nullptr || !vm.block_symbol ||
      body_value.object->ctor_symbol != *vm.block_symbol) {
    std::string message(kind);
    message.append(" expects a block body");
    return emit_error(vm, emissions, message, location);
  }
  const std::uint32_t lower = static_cast<std::uint32_t>(required.size());
  const std::uint32_t upper =
      has_rest ? VARIADIC : static_cast<std::uint32_t>(named_parameters.size());
  const Value closure = eval::touch_block(
      vm, body_value, parameters, function_out == nullptr ? lower : 0,
      function_out == nullptr ? upper : 0,
      function_out == nullptr ? std::span<const SymbolId>(named_parameters)
                              : std::span<const SymbolId>(),
      function_out == nullptr ? rest_kind : RestKind::NONE, rest_name.value_or(0));
  if (!closure.is_closure() || closure.closure == nullptr) {
    std::string message(kind);
    message.append(" could not form a closure");
    return emit_error(vm, emissions, message, location);
  }
  if (function_out != nullptr) {
    Function function;
    function.lower = lower;
    function.upper = upper;
    function.is_macro = is_macro;
    function.implementation = UserFunction{closure.closure, named_parameters, rest_name};
    if (name) {
      function.name = *name;
    }
    *function_out = std::move(function);
  } else if (closure_out != nullptr) {
    *closure_out = closure.closure;
  }
  return Result::normal();
}

Result define_function_macro(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                             SourceLocation location, bool is_macro) {
  const std::string_view kind = is_macro ? "defmacro" : "defun";
  if (args.size() != 5) {
    std::string message(kind);
    message.append(" expects five arguments");
    return emit_error(vm, emissions, message, location);
  }
  if (!args[0].is_symbol()) {
    std::string message(kind);
    message.append(" expects a symbol name");
    return emit_error(vm, emissions, message, location);
  }
  const SymbolId name = args[0].symbol;
  if (vm.is_special_operator(name)) {
    std::string message = "cannot define over special operator: ";
    message.append(vm.symbol_name(name));
    return emit_error(vm, emissions, message, location);
  }
  if (vm.ctors.contains(name)) {
    std::string message = "constructor already defined: ";
    message.append(vm.symbol_name(name));
    return emit_error(vm, emissions, message, location);
  }
  Function function;
  const Result analyzed =
      analyze_function_body(vm, args[1], args[2], args[3], args[4], kind, is_macro, name, emissions,
                            location, &function, nullptr);
  if (!analyzed.is_normal()) {
    return analyzed;
  }
  if (vm.call_stack.size() > 1) {
    if (!vm.declare_function(name, std::move(function))) {
      std::string message = "function already defined: ";
      message.append(vm.symbol_name(name));
      return emit_error(vm, emissions, message, location);
    }
    return Result::normal();
  }
  if (vm.functions.contains(name)) {
    std::string message = "function already defined: ";
    message.append(vm.symbol_name(name));
    return emit_error(vm, emissions, message, location);
  }
  if (!vm.define_function(vm.symbol_name(name), std::move(function), false)) {
    std::string message = "cannot define function: ";
    message.append(vm.symbol_name(name));
    return emit_error(vm, emissions, message, location);
  }
  return Result::normal();
}

Result argblock_macro(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 4) {
    return emit_error(vm, emissions, "argblock expects four arguments", location);
  }
  Closure* closure = nullptr;
  const Result analyzed =
      analyze_function_body(vm, args[0], args[1], args[2], args[3], "argblock", false, std::nullopt,
                            emissions, location, nullptr, &closure);
  if (!analyzed.is_normal()) {
    return analyzed;
  }
  emissions.push_back(Value::from_closure(closure, location));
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
                         ReadContext& context = *vm.read_context;
                         while (!context.at_end() &&
                                (context.peek() == ' ' || context.peek() == '\t')) {
                           context.advance(1);
                         }
                         std::vector<Value> content;
                         std::vector<Value> warnings;
                         GCRoot content_root(vm.heap, &content);
                         GCRoot warnings_root(vm.heap, &warnings);
                         context.read_line_contents(vm, content, warnings);
                         if (content.empty()) {
                           context.fail_handler();
                           return Result::normal();
                         }
                         if (!context.at_end() && context.peek() == '\r') {
                           context.advance(1);
                           if (!context.at_end() && context.peek() == '\n') {
                             context.advance(1);
                           }
                         } else if (!context.at_end() && context.peek() == '\n') {
                           context.advance(1);
                         }
                         const SourceLocation location = context.current_location();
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
  constexpr std::array<std::string_view, 11> names = {
      "error",    "warn", "italic", "bold",  "heading1", "heading2",
      "heading3", "text", "ulist",  "olist", "table",
  };
  for (const std::string_view name : names) {
    (void)vm.define_ctor(name);
  }
  vm.error_symbol = vm.ctor_symbol("error");
  vm.warn_symbol = vm.ctor_symbol("warn");
  const SymbolId message_symbol = vm.intern("message");
  CtorInfo diagnostic;
  diagnostic.fields.push_back(CtorField{message_symbol, std::nullopt, false});
  diagnostic.lower = 1;
  diagnostic.upper = 1;
  if (vm.error_symbol) {
    vm.set_ctor_info(*vm.error_symbol, diagnostic);
  }
  if (vm.warn_symbol) {
    vm.set_ctor_info(*vm.warn_symbol, diagnostic);
  }
  const SymbolId contents_symbol = vm.intern("contents");
  CtorInfo wrapped;
  wrapped.rest_name = contents_symbol;
  wrapped.lower = 0;
  wrapped.upper = VARIADIC;
  for (const std::string_view name :
       {"italic", "bold", "heading1", "heading2", "heading3", "text", "ulist"}) {
    if (const auto symbol = vm.ctor_symbol(name)) {
      vm.set_ctor_info(*symbol, wrapped);
    }
  }
  CtorInfo ordered;
  ordered.lower = 0;
  ordered.upper = VARIADIC;
  if (const auto symbol = vm.ctor_symbol("olist")) {
    vm.set_ctor_info(*symbol, ordered);
  }
  CtorInfo table;
  table.fields.push_back(CtorField{vm.intern("col_count"), std::nullopt, false});
  table.fields.push_back(CtorField{vm.intern("header"), std::nullopt, false});
  table.fields.push_back(CtorField{vm.intern("adjustments"), std::nullopt, false});
  table.lower = 3;
  table.upper = VARIADIC;
  if (const auto symbol = vm.ctor_symbol("table")) {
    vm.set_ctor_info(*symbol, table);
  }
}

void register_functions(VM& vm) {
  vm.let_symbol = vm.intern("let");
  vm.splice_symbol = vm.intern("splice");
  vm.block_symbol = vm.intern("block");
  vm.argblock_symbol = vm.intern("argblock");
  vm.emit_symbol = vm.intern("emit");
  vm.throw_symbol = vm.intern("throw");
  vm.exit_symbol = vm.intern("exit");
  vm.label_symbol = vm.intern("label");
  vm.array_symbol = vm.intern("array");
  vm.defun_symbol = vm.intern("defun");
  vm.defmacro_symbol = vm.intern("defmacro");
  vm.set_symbol = vm.intern("set");
  vm.match_symbol = vm.intern("match");
  vm.any_symbol = vm.intern("any");
  vm.type_symbol = vm.intern("type");
  vm.at_symbol = vm.intern("at");
  vm.quote_symbol = vm.intern("quote");
  vm.unquote_symbol = vm.intern("unquote");
  (void)vm.define_function("add", make_arithmetic_function<fixed_string("add")>());
  (void)vm.define_function("sub", make_arithmetic_function<fixed_string("sub")>());
  (void)vm.define_function("mult", make_arithmetic_function<fixed_string("mult")>());
  (void)vm.define_function("div", make_arithmetic_function<fixed_string("div")>());
  (void)vm.define_function("id", make_function(1, 1, id_function));
  (void)vm.define_function("len", make_function(1, 1, len_function));
  const SymbolId call_symbol = vm.intern("call");
  (void)vm.define_function(
      "call",
      make_function(1, VARIADIC,
                    [call_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                      return call_function(vm, args, emissions, location, call_symbol);
                    }));
  (void)vm.define_function("do", make_function(1, VARIADIC, do_function, true, false));
  (void)vm.define_function("quiet", make_function(1, 1, quiet_function, true, false));
  (void)vm.define_function("array", make_function(0, VARIADIC, array_function));
  (void)vm.define_function("any", make_function(0, 0, any_function));
  const SymbolId forever_symbol = vm.intern("forever");
  (void)vm.define_function(
      "forever",
      make_function(1, 1,
                    [forever_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                     SourceLocation location) -> Result {
                      return forever_function(vm, args, emissions, location, forever_symbol);
                    }));
  (void)vm.define_function("loop", make_function(1, 1, loop_function, true));
  (void)vm.define_function("while", make_function(2, 2, while_function, true));
  (void)vm.define_function("eq", make_function(2, 2, eq_function));
  (void)vm.define_function("neq", make_function(2, 2, neq_function));
  (void)vm.define_function("not", make_function(1, 1, not_function));
  (void)vm.define_function("and", make_function(1, VARIADIC, logical_function<true>));
  (void)vm.define_function("or", make_function(1, VARIADIC, logical_function<false>));
  (void)vm.define_function("less", make_function(2, 2, compare_function<OrderOperation::LESS>));
  (void)vm.define_function("greater",
                           make_function(2, 2, compare_function<OrderOperation::GREATER>));
  (void)vm.define_function("less_eq",
                           make_function(2, 2, compare_function<OrderOperation::LESS_EQUAL>));
  (void)vm.define_function("greater_eq",
                           make_function(2, 2, compare_function<OrderOperation::GREATER_EQUAL>));
  (void)vm.define_function("push", make_function(2, 2, push_function));
  (void)vm.define_function("pop", make_function(1, 1, pop_function));
  (void)vm.define_function("defun",
                           make_function(
                               5, 5,
                               [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                                 return define_function_macro(vm, args, emissions, location, false);
                               },
                               true));
  (void)vm.define_function("defmacro",
                           make_function(
                               5, 5,
                               [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                                 return define_function_macro(vm, args, emissions, location, true);
                               },
                               true));
  (void)vm.define_function("argblock",
                           make_function(
                               4, 4,
                               [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                                 return argblock_macro(vm, args, emissions, location);
                               },
                               true));
}

void register_escapes(VM& vm) {
  vm.wrap_escapes.insert("*", make_constructor_wrap(vm.intern("bold")));
  vm.wrap_escapes.insert("/", make_constructor_wrap(vm.intern("italic")));
  vm.read_escapes.insert("=", ReadingHandler{false, make_heading_reader(vm.intern("heading1"))});
  vm.read_escapes.insert("==", ReadingHandler{false, make_heading_reader(vm.intern("heading2"))});
  vm.read_escapes.insert("===", ReadingHandler{false, make_heading_reader(vm.intern("heading3"))});
  vm.read_escapes.insert("#list", ReadingHandler{false, hash_reader::make_list_reader()});
  vm.read_escapes.insert("#table", ReadingHandler{false, hash_reader::make_table_reader()});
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
