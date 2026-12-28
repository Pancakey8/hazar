#include <hazar/vm/builtins.hpp>

#include <hazar/fixed_string.hpp>
#include <hazar/hash_reader.hpp>
#include <hazar/unicode.hpp>
#include <hazar/utf8.hpp>
#include <hazar/vm.hpp>
#include <hazar/vm/eval.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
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

double number_as_double(const Value& value) {
  return value.is_float() ? value.floating : static_cast<double>(value.integer);
}

bool any_float(std::span<Value> args) {
  for (const Value& arg : args) {
    if (arg.is_float()) {
      return true;
    }
  }
  return false;
}

void warn_nonfinite(VM& vm, std::vector<Value>& emissions, double result, SourceLocation location) {
  if (std::isnan(result)) {
    emit_warning(vm, emissions, "math domain error", location);
  } else if (std::isinf(result)) {
    emit_warning(vm, emissions, "arithmetic overflow", location);
  }
}

bool is_truthy_value(const Value& value) {
  if (value.is_nil()) {
    return false;
  }
  return !value.is_bool() || value.boolean;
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

Result mod_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "mod expects two arguments", location);
  }
  if (!all_numbers(args)) {
    return emit_error(vm, emissions, "mod expects numbers", location);
  }
  if (any_float(args)) {
    const double divisor = number_as_double(args[1]);
    if (divisor == 0.0) {
      emissions.push_back(Value::from_float(0.0, location));
      emit_warning(vm, emissions, "division by zero", location);
      return Result::normal();
    }
    const double dividend = number_as_double(args[0]);
    double result = std::fmod(dividend, divisor);
    if (result != 0.0 && ((result < 0.0) != (divisor < 0.0))) {
      result += divisor;
    }
    emissions.push_back(Value::from_float(result, location));
    warn_nonfinite(vm, emissions, result, location);
    return Result::normal();
  }
  const std::int64_t divisor = args[1].integer;
  if (divisor == 0) {
    emissions.push_back(Value::from_int(0, location));
    emit_warning(vm, emissions, "division by zero", location);
    return Result::normal();
  }
  const std::int64_t dividend = args[0].integer;
  if (divisor == -1) {
    emissions.push_back(Value::from_int(0, location));
    return Result::normal();
  }
  std::int64_t result = dividend % divisor;
  if (result != 0 && ((result < 0) != (divisor < 0))) {
    result += divisor;
  }
  emissions.push_back(Value::from_int(result, location));
  return Result::normal();
}

Result abs_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "abs expects one argument", location);
  }
  if (!all_numbers(args)) {
    return emit_error(vm, emissions, "abs expects a number", location);
  }
  if (args[0].is_float()) {
    emissions.push_back(Value::from_float(std::fabs(args[0].floating), location));
    return Result::normal();
  }
  if (args[0].integer == std::numeric_limits<std::int64_t>::min()) {
    emissions.push_back(Value::from_int(std::numeric_limits<std::int64_t>::max(), location));
    emit_warning(vm, emissions, "arithmetic overflow", location);
    return Result::normal();
  }
  const std::int64_t result = args[0].integer < 0 ? -args[0].integer : args[0].integer;
  emissions.push_back(Value::from_int(result, location));
  return Result::normal();
}

template <bool IsMin>
Result min_max_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                        SourceLocation location) {
  const std::string_view name = IsMin ? "min" : "max";
  if (args.empty()) {
    std::string message(name);
    message.append(" expects at least one argument");
    return emit_error(vm, emissions, message, location);
  }
  if (!all_numbers(args)) {
    std::string message(name);
    message.append(" expects numbers");
    return emit_error(vm, emissions, message, location);
  }
  if (any_float(args)) {
    double result = number_as_double(args[0]);
    for (std::size_t i = 1; i < args.size(); ++i) {
      const double operand = number_as_double(args[i]);
      result = IsMin ? std::fmin(result, operand) : std::fmax(result, operand);
    }
    emissions.push_back(Value::from_float(result, location));
    if (std::isnan(result)) {
      emit_warning(vm, emissions, "math domain error", location);
    }
    return Result::normal();
  }
  std::int64_t result = args[0].integer;
  for (std::size_t i = 1; i < args.size(); ++i) {
    const std::int64_t operand = args[i].integer;
    if (IsMin ? operand < result : operand > result) {
      result = operand;
    }
  }
  emissions.push_back(Value::from_int(result, location));
  return Result::normal();
}

Result clamp_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 3) {
    return emit_error(vm, emissions, "clamp expects three arguments", location);
  }
  if (!all_numbers(args)) {
    return emit_error(vm, emissions, "clamp expects numbers", location);
  }
  if (any_float(args)) {
    const double value = number_as_double(args[0]);
    const double low = number_as_double(args[1]);
    const double high = number_as_double(args[2]);
    if (low > high) {
      return emit_error(vm, emissions, "clamp expects lo <= hi", location);
    }
    double result = value;
    if (result < low) {
      result = low;
    }
    if (result > high) {
      result = high;
    }
    emissions.push_back(Value::from_float(result, location));
    if (std::isnan(result)) {
      emit_warning(vm, emissions, "math domain error", location);
    }
    return Result::normal();
  }
  if (args[1].integer > args[2].integer) {
    return emit_error(vm, emissions, "clamp expects lo <= hi", location);
  }
  std::int64_t result = args[0].integer;
  if (result < args[1].integer) {
    result = args[1].integer;
  }
  if (result > args[2].integer) {
    result = args[2].integer;
  }
  emissions.push_back(Value::from_int(result, location));
  return Result::normal();
}

enum class RoundDirection {
  FLOOR,
  CEIL,
  TRUNC,
};

template <RoundDirection Direction>
Result round_direction_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                SourceLocation location) {
  const std::string_view name = Direction == RoundDirection::FLOOR  ? "floor"
                                : Direction == RoundDirection::CEIL ? "ceil"
                                                                    : "trunc";
  if (args.size() != 1) {
    std::string message(name);
    message.append(" expects one argument");
    return emit_error(vm, emissions, message, location);
  }
  if (!all_numbers(args)) {
    std::string message(name);
    message.append(" expects a number");
    return emit_error(vm, emissions, message, location);
  }
  if (args[0].is_int()) {
    emissions.push_back(args[0]);
    return Result::normal();
  }
  double result = args[0].floating;
  if constexpr (Direction == RoundDirection::FLOOR) {
    result = std::floor(result);
  } else if constexpr (Direction == RoundDirection::CEIL) {
    result = std::ceil(result);
  } else {
    result = std::trunc(result);
  }
  emissions.push_back(Value::from_float(result, location));
  return Result::normal();
}

bool round_integer_places(std::int64_t value, std::int64_t places, std::int64_t& result,
                          bool& overflow) {
  overflow = false;
  if (places >= 0) {
    result = value;
    return true;
  }
  if (places < -19) {
    result = 0;
    return true;
  }
  const int count = static_cast<int>(-places);
  std::uint64_t factor = 1;
  for (int i = 0; i < count; ++i) {
    factor *= 10;
  }
  const bool negative = value < 0;
  const std::uint64_t magnitude =
      negative ? static_cast<std::uint64_t>(-(value + 1)) + 1 : static_cast<std::uint64_t>(value);
  std::uint64_t quotient = magnitude / factor;
  const std::uint64_t remainder = magnitude % factor;
  if (remainder >= factor - remainder) {
    ++quotient;
  }
  if (quotient > std::numeric_limits<std::uint64_t>::max() / factor) {
    overflow = true;
    result = negative ? std::numeric_limits<std::int64_t>::min()
                      : std::numeric_limits<std::int64_t>::max();
    return true;
  }
  const std::uint64_t rounded = quotient * factor;
  const std::uint64_t negative_limit =
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1;
  if ((!negative &&
       rounded > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) ||
      (negative && rounded > negative_limit)) {
    overflow = true;
    result = negative ? std::numeric_limits<std::int64_t>::min()
                      : std::numeric_limits<std::int64_t>::max();
    return true;
  }
  if (negative) {
    result = rounded == negative_limit ? std::numeric_limits<std::int64_t>::min()
                                       : -static_cast<std::int64_t>(rounded);
  } else {
    result = static_cast<std::int64_t>(rounded);
  }
  return true;
}

Result round_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.empty() || args.size() > 2) {
    return emit_error(vm, emissions, "round expects one or two arguments", location);
  }
  if (!args[0].is_int() && !args[0].is_float()) {
    return emit_error(vm, emissions, "round expects a number", location);
  }
  std::int64_t places = 0;
  if (args.size() == 2) {
    if (!args[1].is_int()) {
      return emit_error(vm, emissions, "round expects an integer precision", location);
    }
    places = args[1].integer;
  }
  if (args[0].is_int()) {
    std::int64_t result = args[0].integer;
    bool overflow = false;
    (void)round_integer_places(args[0].integer, places, result, overflow);
    emissions.push_back(Value::from_int(result, location));
    if (overflow) {
      emit_warning(vm, emissions, "arithmetic overflow", location);
    }
    return Result::normal();
  }
  const double value = args[0].floating;
  double result = value;
  if (std::isfinite(value) && value != 0.0) {
    if (places > 308) {
      result = value;
    } else if (places < -308) {
      result = 0.0;
    } else if (places >= 0) {
      const double factor = std::pow(10.0, static_cast<double>(places));
      const double scaled = value * factor;
      if (std::isfinite(scaled)) {
        result = std::round(scaled) / factor;
      }
    } else {
      const double factor = std::pow(10.0, static_cast<double>(-places));
      result = std::round(value / factor) * factor;
    }
  }
  emissions.push_back(Value::from_float(result, location));
  if (std::isinf(result) && std::isfinite(value)) {
    emit_warning(vm, emissions, "arithmetic overflow", location);
  }
  return Result::normal();
}

bool integer_power(std::int64_t base, std::uint64_t exponent, std::int64_t& result,
                   bool& overflow) {
  overflow = false;
  std::int64_t accumulator = 1;
  while (exponent > 0) {
    if ((exponent & 1u) != 0) {
      accumulator = saturating_mul(accumulator, base, overflow);
    }
    exponent >>= 1u;
    if (exponent > 0) {
      base = saturating_mul(base, base, overflow);
    }
  }
  result = accumulator;
  return true;
}

Result pow_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "pow expects two arguments", location);
  }
  if (!all_numbers(args)) {
    return emit_error(vm, emissions, "pow expects numbers", location);
  }
  if (args[0].is_int() && args[1].is_int() && args[1].integer >= 0) {
    std::int64_t result = 1;
    bool overflow = false;
    (void)integer_power(args[0].integer, static_cast<std::uint64_t>(args[1].integer), result,
                        overflow);
    emissions.push_back(Value::from_int(result, location));
    if (overflow) {
      emit_warning(vm, emissions, "arithmetic overflow", location);
    }
    return Result::normal();
  }
  const double base = number_as_double(args[0]);
  const double exponent = number_as_double(args[1]);
  const double result = std::pow(base, exponent);
  emissions.push_back(Value::from_float(result, location));
  warn_nonfinite(vm, emissions, result, location);
  return Result::normal();
}

using FloatUnary = double (*)(double);

Function make_float_unary_function(std::string_view name, FloatUnary function) {
  return make_function(1, 1,
                       [name, function](VM& vm, std::span<Value> args,
                                        std::vector<Value>& emissions,
                                        SourceLocation location) -> Result {
                         if (args.size() != 1) {
                           std::string message(name);
                           message.append(" expects one argument");
                           return emit_error(vm, emissions, message, location);
                         }
                         if (!args[0].is_int() && !args[0].is_float()) {
                           std::string message(name);
                           message.append(" expects a number");
                           return emit_error(vm, emissions, message, location);
                         }
                         const double input = number_as_double(args[0]);
                         const double result = function(input);
                         emissions.push_back(Value::from_float(result, location));
                         if (std::isnan(result)) {
                           emit_warning(vm, emissions, "math domain error", location);
                         } else if (std::isinf(result) && std::isfinite(input)) {
                           emit_warning(vm, emissions, "arithmetic overflow", location);
                         }
                         return Result::normal();
                       });
}

Result atan2_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "atan2 expects two arguments", location);
  }
  if (!all_numbers(args)) {
    return emit_error(vm, emissions, "atan2 expects numbers", location);
  }
  const double y = number_as_double(args[0]);
  const double x = number_as_double(args[1]);
  const double result = std::atan2(y, x);
  emissions.push_back(Value::from_float(result, location));
  warn_nonfinite(vm, emissions, result, location);
  return Result::normal();
}

template <bool IsSum>
Result sum_prod_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                         SourceLocation location) {
  const std::string_view name = IsSum ? "sum" : "prod";
  if (args.size() != 1 || !args[0].is_array() || args[0].array == nullptr) {
    std::string message(name);
    message.append(" expects an array");
    return emit_error(vm, emissions, message, location);
  }
  GCRoot input_root(vm.heap, args[0]);
  const Array* array = args[0].array;
  for (const Value& element : array->elements()) {
    if (!element.is_int() && !element.is_float()) {
      std::string message(name);
      message.append(" expects an array of numbers");
      return emit_error(vm, emissions, message, location);
    }
  }
  if (array->length == 0) {
    emissions.push_back(Value::from_int(IsSum ? 0 : 1, location));
    return Result::normal();
  }
  bool has_float = false;
  for (const Value& element : array->elements()) {
    if (element.is_float()) {
      has_float = true;
      break;
    }
  }
  if (has_float) {
    double accumulator = IsSum ? 0.0 : 1.0;
    for (const Value& element : array->elements()) {
      const double operand = number_as_double(element);
      if constexpr (IsSum) {
        accumulator += operand;
      } else {
        accumulator *= operand;
      }
    }
    emissions.push_back(Value::from_float(accumulator, location));
    warn_nonfinite(vm, emissions, accumulator, location);
    return Result::normal();
  }
  std::int64_t accumulator = IsSum ? 0 : 1;
  bool overflow = false;
  for (const Value& element : array->elements()) {
    if constexpr (IsSum) {
      accumulator = saturating_add(accumulator, element.integer, overflow);
    } else {
      accumulator = saturating_mul(accumulator, element.integer, overflow);
    }
  }
  emissions.push_back(Value::from_int(accumulator, location));
  if (overflow) {
    emit_warning(vm, emissions, "arithmetic overflow", location);
  }
  return Result::normal();
}

Result truthy_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                       SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "truthy expects one argument", location);
  }
  emissions.push_back(Value::from_bool(is_truthy_value(args[0]), location));
  return Result::normal();
}

Result falsy_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "falsy expects one argument", location);
  }
  emissions.push_back(Value::from_bool(!is_truthy_value(args[0]), location));
  return Result::normal();
}

Result when_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location, SymbolId work_symbol) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "when expects an expression and a closure", location);
  }
  if (!args[1].is_closure() || args[1].closure == nullptr) {
    return emit_error(vm, emissions, "when expects a closure", location);
  }
  if (!is_truthy_value(args[0])) {
    return Result::normal();
  }
  return eval::invoke_closure_with_args(vm, args[1].closure, std::span<Value>(), emissions,
                                        location, work_symbol);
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
    const std::int64_t count =
        static_cast<std::int64_t>(utf8::codepoint_count(args[0].string->view()));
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

Result fn_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                   SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "fn expects one argument", location);
  }
  if (!args[0].is_symbol()) {
    return emit_error(vm, emissions, "fn expects a symbol", location);
  }
  const SymbolId symbol = args[0].symbol;
  const Function* function = vm.lookup_function(symbol);
  if (function != nullptr && function->is_macro) {
    std::string message = "cannot make closure from macro: ";
    message.append(vm.symbol_name(symbol));
    return emit_error(vm, emissions, message, location);
  }
  if (function == nullptr || vm.is_special_operator(symbol) || vm.ctors.contains(symbol)) {
    std::string message = "unknown function: ";
    message.append(vm.symbol_name(symbol));
    return emit_error(vm, emissions, message, location);
  }
  if (const auto* user = std::get_if<UserFunction>(&function->implementation)) {
    Closure* body = user->body;
    if (body == nullptr) {
      return emit_error(vm, emissions, "user function has no body", location);
    }
    GCRoot body_root(vm.heap, &body->header);
    RestKind rest_kind = RestKind::NONE;
    SymbolId rest_symbol = 0;
    if (user->rest) {
      rest_kind = RestKind::NAMED;
      rest_symbol = *user->rest;
    } else if (function->upper == VARIADIC) {
      rest_kind = RestKind::UNNAMED;
    }
    Closure* clone = vm.heap.allocate_closure(
        body->capture_count, body->work_capture_count, body->text(), function->lower,
        function->upper, user->parameters, rest_kind, rest_symbol, ClosureKind::LEXICAL, 0);
    GCRoot clone_root(vm.heap, &clone->header);
    const std::span<Upvalue*> source_captures = body->captures();
    const std::span<Upvalue*> target_captures = clone->captures();
    for (std::size_t i = 0; i < source_captures.size() && i < target_captures.size(); ++i) {
      target_captures[i] = source_captures[i];
    }
    const std::span<const WorkCapture> source_works = body->works();
    const std::span<WorkCapture> target_works = clone->works();
    for (std::size_t i = 0; i < source_works.size() && i < target_works.size(); ++i) {
      target_works[i] = source_works[i];
    }
    emissions.push_back(Value::from_closure(clone, location));
    return Result::normal();
  }
  Closure* wrapper = vm.heap.allocate_closure(0, 0, {}, function->lower, function->upper, {},
                                              RestKind::NONE, 0, ClosureKind::NATIVE_REF, symbol);
  emissions.push_back(Value::from_closure(wrapper, location));
  return Result::normal();
}

Result arity_query_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                            SourceLocation location, std::string_view name, int mode) {
  if (args.size() != 1) {
    std::string message(name);
    message.append(" expects a closure");
    return emit_error(vm, emissions, message, location);
  }
  if (!args[0].is_closure() || args[0].closure == nullptr) {
    std::string message(name);
    message.append(" expects a closure");
    return emit_error(vm, emissions, message, location);
  }
  const Closure* closure = args[0].closure;
  const Value max_value =
      closure->upper == VARIADIC
          ? Value::nil(location)
          : Value::from_int(static_cast<std::int64_t>(closure->upper), location);
  if (mode == 0) {
    emissions.push_back(Value::from_int(static_cast<std::int64_t>(closure->lower), location));
  } else if (mode == 1) {
    emissions.push_back(max_value);
  } else {
    emissions.push_back(Value::from_int(static_cast<std::int64_t>(closure->lower), location));
    emissions.push_back(max_value);
  }
  return Result::normal();
}

Result make_wrapper_closure(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                            SourceLocation location, std::string_view name, ClosureKind kind,
                            std::uint32_t lower, std::uint32_t upper) {
  if (args.size() != 1 || !args[0].is_closure() || args[0].closure == nullptr) {
    std::string message(name);
    message.append(" expects a closure");
    return emit_error(vm, emissions, message, location);
  }
  GCRoot target_root(vm.heap, args[0]);
  const std::array<Value, 1> text{args[0]};
  Closure* wrapper =
      vm.heap.allocate_closure(0, 0, text, lower, upper, {}, RestKind::NONE, 0, kind, 0);
  emissions.push_back(Value::from_closure(wrapper, location));
  return Result::normal();
}

bool string_argument(const Value& value);
bool array_argument(const Value& value);
bool decode_valid_codepoints(std::string_view text, std::vector<char32_t>& out);
Result emit_new_array(VM& vm, std::span<const Value> values, SourceLocation location,
                      std::vector<Value>& emissions);

Result chars_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "chars expects one argument", location);
  }
  if (string_argument(args[0])) {
    GCRoot input_root(vm.heap, args[0]);
    std::vector<char32_t> codepoints;
    if (!decode_valid_codepoints(args[0].string->view(), codepoints)) {
      return emit_error(vm, emissions, "chars expects a valid UTF-8 string", location);
    }
    std::vector<Value> chars;
    chars.reserve(codepoints.size());
    for (const char32_t codepoint : codepoints) {
      chars.push_back(Value::from_char(codepoint, location));
    }
    return emit_new_array(vm, chars, location, emissions);
  }
  if (array_argument(args[0])) {
    emissions.push_back(args[0]);
    return Result::normal();
  }
  return emit_error(vm, emissions, "chars expects a string or array", location);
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

Result named_error(VM& vm, std::vector<Value>& emissions, std::string_view name,
                   std::string_view suffix, SourceLocation location) {
  std::string message(name);
  message.append(suffix);
  return emit_error(vm, emissions, message, location);
}

bool array_size_valid(std::size_t count) {
  return count <= (std::numeric_limits<std::size_t>::max() - sizeof(Buffer)) / sizeof(Value);
}

Array* make_array_copy(VM& vm, std::span<const Value> values, bool& fits) {
  fits = array_size_valid(values.size());
  if (!fits) {
    return nullptr;
  }
  GCRoot values_root(vm.heap, values);
  Array* array = vm.heap.allocate_array(values.size());
  GCRoot array_root(vm.heap, &array->header);
  std::span<Value> slots = array->slots();
  for (std::size_t i = 0; i < values.size(); ++i) {
    slots[i] = values[i];
  }
  array->length = values.size();
  return array;
}

Result emit_new_array(VM& vm, std::span<const Value> values, SourceLocation location,
                      std::vector<Value>& emissions) {
  bool fits = false;
  Array* array = make_array_copy(vm, values, fits);
  if (!fits) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  emissions.push_back(Value::from_array(array, location));
  return Result::normal();
}

Result emit_empty_array(VM& vm, SourceLocation location, std::vector<Value>& emissions) {
  return emit_new_array(vm, std::span<const Value>(), location, emissions);
}

void snapshot_array(const Value& array_value, std::vector<Value>& out) {
  const Array* array = array_value.array;
  out.reserve(array->length);
  for (std::size_t i = 0; i < array->length; ++i) {
    out.push_back(array->elements()[i]);
  }
}

Value extract_callback_error(VM& vm, const std::vector<Value>& raw, SourceLocation location) {
  if (vm.error_symbol) {
    for (const Value& emission : raw) {
      if (emission.is_object() && emission.object != nullptr &&
          emission.object->ctor_symbol == *vm.error_symbol) {
        return emission;
      }
    }
  }
  if (!raw.empty()) {
    return raw.front();
  }
  return make_diagnostic(vm, vm.error_symbol, "evaluation failed", location);
}

Result invoke_array_callback(VM& vm, Closure* closure, std::span<Value> args,
                             SourceLocation location, SymbolId work_symbol, Value& value,
                             Value& error, std::vector<Value>& diagnostics,
                             std::vector<Value>& emissions) {
  std::vector<Value> raw;
  GCRoot raw_root(vm.heap, &raw);
  const Result status =
      eval::invoke_closure_with_args(vm, closure, args, raw, location, work_symbol);
  if (status.is_exit()) {
    std::vector<Value> values;
    std::vector<Value> callback_diagnostics;
    GCRoot values_root(vm.heap, &values);
    GCRoot callback_diagnostics_root(vm.heap, &callback_diagnostics);
    eval::split_emissions(vm, raw, values, callback_diagnostics);
    emissions.insert(emissions.end(), values.begin(), values.end());
    diagnostics.insert(diagnostics.end(), callback_diagnostics.begin(), callback_diagnostics.end());
    return status;
  }
  if (status.is_interrupt()) {
    error = extract_callback_error(vm, raw, location);
    return status;
  }
  std::vector<Value> values;
  std::vector<Value> callback_diagnostics;
  GCRoot values_root(vm.heap, &values);
  GCRoot callback_diagnostics_root(vm.heap, &callback_diagnostics);
  eval::split_emissions(vm, raw, values, callback_diagnostics);
  value = values.empty() ? Value::nil(location) : values.back();
  diagnostics.insert(diagnostics.end(), callback_diagnostics.begin(), callback_diagnostics.end());
  return Result::normal();
}

Result commit_in_place(VM& vm, const Value& original, std::span<const Value> values,
                       SourceLocation location, std::vector<Value>& emissions) {
  if (!array_argument(original)) {
    return emit_error(vm, emissions, "expected an array", location);
  }
  Array* array = original.array;
  GCRoot array_root(vm.heap, &array->header);
  GCRoot original_root(vm.heap, original);
  GCRoot values_root(vm.heap, values);
  if (!array_size_valid(values.size())) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  const std::size_t old_length = array->length;
  if (values.size() > array->capacity) {
    vm.heap.array_reserve(*array, values.size());
  }
  std::span<Value> slots = array->slots();
  for (std::size_t i = 0; i < values.size(); ++i) {
    slots[i] = values[i];
  }
  if (values.size() < old_length) {
    for (std::size_t i = values.size(); i < old_length; ++i) {
      slots[i] = Value::nil();
    }
  }
  array->length = values.size();
  emissions.push_back(original);
  return Result::normal();
}

struct StringUnit {
  std::size_t offset = 0;
  std::size_t length = 0;
  char32_t codepoint = utf8::INVALID_CODEPOINT;
};

void decode_string_units(std::string_view text, std::vector<StringUnit>& out) {
  out.clear();
  out.reserve(text.size());
  std::size_t offset = 0;
  while (offset < text.size()) {
    const utf8::Decoded decoded = utf8::decode(text, offset);
    StringUnit unit;
    unit.offset = offset;
    unit.length = decoded.length;
    unit.codepoint = decoded.valid ? decoded.codepoint : utf8::INVALID_CODEPOINT;
    out.push_back(unit);
    offset += decoded.length;
  }
}

void decode_string_codepoints(std::string_view text, std::vector<char32_t>& out) {
  out.clear();
  out.reserve(text.size());
  std::size_t offset = 0;
  while (offset < text.size()) {
    const utf8::Decoded decoded = utf8::decode(text, offset);
    out.push_back(decoded.valid ? decoded.codepoint : utf8::INVALID_CODEPOINT);
    offset += decoded.length;
  }
}

Value allocate_utf8_string(VM& vm, std::string_view text, SourceLocation location) {
  return Value::from_string(vm.heap.allocate_string(text), location);
}

bool string_argument(const Value& value) { return value.is_string() && value.string != nullptr; }

bool decode_valid_codepoints(std::string_view text, std::vector<char32_t>& out) {
  out.clear();
  out.reserve(text.size());
  std::size_t offset = 0;
  while (offset < text.size()) {
    const utf8::Decoded decoded = utf8::decode(text, offset);
    if (!decoded.valid || !utf8::is_scalar(decoded.codepoint)) {
      return false;
    }
    out.push_back(decoded.codepoint);
    offset += decoded.length;
  }
  return true;
}

bool append_encoded_codepoint(char32_t codepoint, std::string& out) {
  if (out.size() > out.max_size() - 4) {
    return false;
  }
  return utf8::encode(codepoint, out);
}

Result emit_from_chars(VM& vm, std::span<const Value> chars, std::string_view name,
                       SourceLocation location, std::vector<Value>& emissions) {
  std::string out;
  if (chars.size() <= out.max_size() / 4) {
    out.reserve(chars.size() * 4);
  }
  for (const Value& value : chars) {
    if (!value.is_char()) {
      std::string message(name);
      message.append(" expects character results");
      return emit_error(vm, emissions, message, location);
    }
    if (!append_encoded_codepoint(value.character, out)) {
      return emit_error(vm, emissions, "string size overflow", location);
    }
  }
  emissions.push_back(allocate_utf8_string(vm, out, location));
  return Result::normal();
}

Result snapshot_sequence(VM& vm, const Value& input, bool allow_array, bool allow_string,
                         std::string_view name, std::vector<Value>& out, bool& is_string,
                         SourceLocation location, std::vector<Value>& emissions) {
  is_string = false;
  out.clear();
  if (allow_array && array_argument(input)) {
    snapshot_array(input, out);
    return Result::normal();
  }
  if (allow_string && string_argument(input)) {
    std::vector<char32_t> codepoints;
    if (!decode_valid_codepoints(input.string->view(), codepoints)) {
      std::string message(name);
      message.append(" expects a valid UTF-8 string");
      return emit_error(vm, emissions, message, location);
    }
    is_string = true;
    out.reserve(codepoints.size());
    for (const char32_t codepoint : codepoints) {
      out.push_back(Value::from_char(codepoint, location));
    }
    return Result::normal();
  }
  std::string message(name);
  if (allow_array && allow_string) {
    message.append(" expects an array or string");
  } else if (allow_array) {
    message.append(" expects an array");
  } else {
    message.append(" expects a string");
  }
  return emit_error(vm, emissions, message, location);
}

bool unit_bytes_equal(std::string_view left_text, const StringUnit& left,
                      std::string_view right_text, const StringUnit& right) {
  return left.length == right.length && left_text.substr(left.offset, left.length) ==
                                            right_text.substr(right.offset, right.length);
}

Result append_split_segment(VM& vm, std::vector<Value>& results, std::string_view segment,
                            SourceLocation location, std::vector<Value>& emissions) {
  if (results.size() == std::numeric_limits<std::size_t>::max() ||
      !array_size_valid(results.size() + 1)) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  const Value value = allocate_utf8_string(vm, segment, location);
  results.push_back(value);
  return Result::normal();
}

Result trim_impl(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                 SourceLocation location, std::string_view name, bool trim_start, bool trim_end) {
  if (args.empty() || args.size() > 2) {
    std::string message(name);
    message.append(" expects one or two arguments");
    return emit_error(vm, emissions, message, location);
  }
  if (!args[0].is_string() || args[0].string == nullptr) {
    std::string message(name);
    message.append(" expects a string");
    return emit_error(vm, emissions, message, location);
  }
  const bool use_whitespace = args.size() == 1;
  std::vector<char32_t> explicit_whitespace;
  if (args.size() == 2) {
    const Value& ws = args[1];
    if (ws.is_string()) {
      if (ws.string != nullptr) {
        std::vector<char32_t> codepoints;
        decode_string_codepoints(ws.string->view(), codepoints);
        for (const char32_t codepoint : codepoints) {
          if (codepoint != utf8::INVALID_CODEPOINT) {
            explicit_whitespace.push_back(codepoint);
          }
        }
      }
    } else if (ws.is_array() && ws.array != nullptr) {
      const Array* array = ws.array;
      explicit_whitespace.reserve(array->length);
      for (const Value& element : array->elements()) {
        if (!element.is_char()) {
          std::string message(name);
          message.append(" expects a string or array of characters");
          return emit_error(vm, emissions, message, location);
        }
        explicit_whitespace.push_back(element.character);
      }
    } else {
      std::string message(name);
      message.append(" expects a string or array of characters");
      return emit_error(vm, emissions, message, location);
    }
    std::sort(explicit_whitespace.begin(), explicit_whitespace.end());
    explicit_whitespace.erase(std::unique(explicit_whitespace.begin(), explicit_whitespace.end()),
                              explicit_whitespace.end());
  }
  const auto should_strip = [&](char32_t codepoint) {
    if (codepoint == utf8::INVALID_CODEPOINT) {
      return false;
    }
    if (use_whitespace) {
      return unicode::is_white_space(codepoint);
    }
    return std::binary_search(explicit_whitespace.begin(), explicit_whitespace.end(), codepoint);
  };
  GCRoot input_root(vm.heap, args[0]);
  const std::string_view text = args[0].string->view();
  std::vector<StringUnit> units;
  decode_string_units(text, units);
  std::size_t first = 0;
  std::size_t last = units.size();
  if (trim_start) {
    while (first < last && should_strip(units[first].codepoint)) {
      ++first;
    }
  }
  if (trim_end) {
    while (last > first && should_strip(units[last - 1].codepoint)) {
      --last;
    }
  }
  if (first >= last) {
    emissions.push_back(allocate_utf8_string(vm, {}, location));
    return Result::normal();
  }
  const std::size_t begin = units[first].offset;
  const std::size_t end = units[last - 1].offset + units[last - 1].length;
  emissions.push_back(allocate_utf8_string(vm, text.substr(begin, end - begin), location));
  return Result::normal();
}

Function make_trim_function(std::string_view name, bool trim_start, bool trim_end) {
  return make_function(
      1, 2,
      [name, trim_start, trim_end](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                   SourceLocation location) -> Result {
        return trim_impl(vm, args, emissions, location, name, trim_start, trim_end);
      });
}

template <typename Predicate>
Function make_character_predicate_function(std::string_view name, Predicate predicate) {
  return make_function(1, 1,
                       [name, predicate](VM& vm, std::span<Value> args,
                                         std::vector<Value>& emissions,
                                         SourceLocation location) -> Result {
                         if (args.size() != 1) {
                           std::string message(name);
                           message.append(" expects one argument");
                           return emit_error(vm, emissions, message, location);
                         }
                         const Value& input = args[0];
                         bool result = false;
                         if (input.is_char()) {
                           result = predicate(input.character);
                         } else if (input.is_string() && input.string != nullptr) {
                           std::vector<char32_t> codepoints;
                           decode_string_codepoints(input.string->view(), codepoints);
                           result = std::all_of(codepoints.begin(), codepoints.end(), predicate);
                         } else {
                           std::string message(name);
                           message.append(" expects a character or string");
                           return emit_error(vm, emissions, message, location);
                         }
                         emissions.push_back(Value::from_bool(result, location));
                         return Result::normal();
                       });
}

template <typename Mapper> Function make_case_map_function(std::string_view name, Mapper mapper) {
  return make_function(1, 1,
                       [name, mapper](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                      SourceLocation location) -> Result {
                         if (args.size() != 1) {
                           std::string message(name);
                           message.append(" expects one argument");
                           return emit_error(vm, emissions, message, location);
                         }
                         const Value& input = args[0];
                         if (input.is_char()) {
                           emissions.push_back(Value::from_char(mapper(input.character), location));
                           return Result::normal();
                         }
                         if (!input.is_string() || input.string == nullptr) {
                           std::string message(name);
                           message.append(" expects a character or string");
                           return emit_error(vm, emissions, message, location);
                         }
                         GCRoot input_root(vm.heap, input);
                         const std::string_view text = input.string->view();
                         std::string out;
                         out.reserve(text.size());
                         std::size_t offset = 0;
                         while (offset < text.size()) {
                           const utf8::Decoded decoded = utf8::decode(text, offset);
                           if (decoded.valid) {
                             const char32_t mapped = mapper(decoded.codepoint);
                             if (!utf8::encode(mapped, out)) {
                               out.append(text.substr(offset, decoded.length));
                             }
                           } else {
                             out.append(text.substr(offset, decoded.length));
                           }
                           offset += decoded.length;
                         }
                         emissions.push_back(allocate_utf8_string(vm, out, location));
                         return Result::normal();
                       });
}

Result lines_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "lines expects one argument", location);
  }
  if (!args[0].is_string() || args[0].string == nullptr) {
    return emit_error(vm, emissions, "lines expects a string", location);
  }
  GCRoot input_root(vm.heap, args[0]);
  const std::string_view text = args[0].string->view();
  std::vector<Value> results;
  GCRoot results_root(vm.heap, &results);
  std::size_t segment_start = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const utf8::Decoded decoded = utf8::decode(text, offset);
    if (decoded.valid && (decoded.codepoint == U'\r' || decoded.codepoint == U'\n')) {
      const Result appended = append_split_segment(
          vm, results, text.substr(segment_start, offset - segment_start), location, emissions);
      if (!appended.is_normal()) {
        return appended;
      }
      std::size_t next = offset + decoded.length;
      if (decoded.codepoint == U'\r' && next < text.size()) {
        const utf8::Decoded following = utf8::decode(text, next);
        if (following.valid && following.codepoint == U'\n') {
          next += following.length;
        }
      }
      offset = next;
      segment_start = offset;
    } else {
      offset += decoded.length;
    }
  }
  const Result appended =
      append_split_segment(vm, results, text.substr(segment_start), location, emissions);
  if (!appended.is_normal()) {
    return appended;
  }
  return emit_new_array(vm, results, location, emissions);
}

Result words_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "words expects one argument", location);
  }
  if (!args[0].is_string() || args[0].string == nullptr) {
    return emit_error(vm, emissions, "words expects a string", location);
  }
  GCRoot input_root(vm.heap, args[0]);
  const std::string_view text = args[0].string->view();
  std::vector<Value> results;
  GCRoot results_root(vm.heap, &results);
  bool in_token = false;
  std::size_t token_start = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const utf8::Decoded decoded = utf8::decode(text, offset);
    const bool whitespace = decoded.valid && unicode::is_white_space(decoded.codepoint);
    if (whitespace) {
      if (in_token) {
        const Result appended = append_split_segment(
            vm, results, text.substr(token_start, offset - token_start), location, emissions);
        if (!appended.is_normal()) {
          return appended;
        }
        in_token = false;
      }
    } else if (!in_token) {
      token_start = offset;
      in_token = true;
    }
    offset += decoded.length;
  }
  if (in_token) {
    const Result appended =
        append_split_segment(vm, results, text.substr(token_start), location, emissions);
    if (!appended.is_normal()) {
      return appended;
    }
  }
  return emit_new_array(vm, results, location, emissions);
}

Result split_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "split expects two arguments", location);
  }
  if (!args[0].is_string() || args[0].string == nullptr) {
    return emit_error(vm, emissions, "split expects a string", location);
  }
  std::string separator_storage;
  std::string_view separator_text;
  if (args[1].is_char()) {
    if (!utf8::encode(args[1].character, separator_storage) || separator_storage.empty()) {
      return emit_error(vm, emissions, "split expects a non-empty separator", location);
    }
    separator_text = separator_storage;
  } else if (args[1].is_string()) {
    if (args[1].string == nullptr || args[1].string->view().empty()) {
      return emit_error(vm, emissions, "split expects a non-empty separator", location);
    }
    separator_text = args[1].string->view();
  } else {
    return emit_error(vm, emissions, "split expects a character or string", location);
  }
  GCRoot input_root(vm.heap, args[0]);
  GCRoot separator_root(vm.heap, args[1]);
  const std::string_view text = args[0].string->view();
  std::vector<StringUnit> units;
  decode_string_units(text, units);
  std::vector<StringUnit> separator_units;
  decode_string_units(separator_text, separator_units);
  if (separator_units.empty()) {
    return emit_error(vm, emissions, "split expects a non-empty separator", location);
  }
  std::vector<Value> results;
  GCRoot results_root(vm.heap, &results);
  const std::size_t separator_size = separator_units.size();
  std::size_t segment_start = 0;
  std::size_t index = 0;
  while (index < units.size()) {
    bool matches = separator_size <= units.size() - index;
    for (std::size_t i = 0; matches && i < separator_size; ++i) {
      if (!unit_bytes_equal(text, units[index + i], separator_text, separator_units[i])) {
        matches = false;
      }
    }
    if (matches) {
      const Result appended = append_split_segment(
          vm, results, text.substr(segment_start, units[index].offset - segment_start), location,
          emissions);
      if (!appended.is_normal()) {
        return appended;
      }
      index += separator_size;
      segment_start = index < units.size() ? units[index].offset : text.size();
    } else {
      ++index;
    }
  }
  const Result appended =
      append_split_segment(vm, results, text.substr(segment_start), location, emissions);
  if (!appended.is_normal()) {
    return appended;
  }
  return emit_new_array(vm, results, location, emissions);
}

Result split_by_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                         SourceLocation location, SymbolId work_symbol) {
  if (args.size() != 2) {
    return named_error(vm, emissions, "split_by", " expects a string and a closure", location);
  }
  if (!args[0].is_string() || args[0].string == nullptr) {
    return named_error(vm, emissions, "split_by", " expects a string", location);
  }
  if (!args[1].is_closure() || args[1].closure == nullptr) {
    return named_error(vm, emissions, "split_by", " expects a closure", location);
  }
  GCRoot input_root(vm.heap, args[0]);
  GCRoot closure_root(vm.heap, args[1]);
  const std::string_view text = args[0].string->view();
  std::vector<Value> results;
  std::vector<Value> diagnostics;
  GCRoot results_root(vm.heap, &results);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  std::size_t segment_start = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const utf8::Decoded decoded = utf8::decode(text, offset);
    if (!decoded.valid) {
      offset += decoded.length;
      continue;
    }
    std::array<Value, 1> call_args{Value::from_char(decoded.codepoint, location)};
    const Result status =
        invoke_array_callback(vm, args[1].closure, call_args, location, work_symbol, callback_value,
                              callback_error, diagnostics, emissions);
    if (status.is_interrupt()) {
      emissions.clear();
      emissions.push_back(callback_error);
      return status;
    }
    if (status.is_exit()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return status;
    }
    if (is_truthy_value(callback_value)) {
      const Result appended = append_split_segment(
          vm, results, text.substr(segment_start, offset - segment_start), location, emissions);
      if (!appended.is_normal()) {
        return appended;
      }
      segment_start = offset + decoded.length;
    }
    offset += decoded.length;
  }
  const Result appended =
      append_split_segment(vm, results, text.substr(segment_start), location, emissions);
  if (!appended.is_normal()) {
    return appended;
  }
  const Result emitted = emit_new_array(vm, results, location, emissions);
  if (!emitted.is_normal()) {
    return emitted;
  }
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result join_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "join expects two arguments", location);
  }
  if (!array_argument(args[0])) {
    return emit_error(vm, emissions, "join expects an array of strings", location);
  }
  const Array* array = args[0].array;
  for (const Value& element : array->elements()) {
    if (!element.is_string() || element.string == nullptr) {
      return emit_error(vm, emissions, "join expects an array of strings", location);
    }
  }
  if (!args[1].is_string() || args[1].string == nullptr) {
    return emit_error(vm, emissions, "join expects a string", location);
  }
  GCRoot input_root(vm.heap, args[0]);
  GCRoot separator_root(vm.heap, args[1]);
  const std::string_view separator = args[1].string->view();
  const std::size_t count = array->length;
  const std::size_t max_size = std::numeric_limits<std::size_t>::max();
  std::size_t total = 0;
  for (const Value& element : array->elements()) {
    const std::size_t length = element.string->view().size();
    if (length > max_size - total) {
      return emit_error(vm, emissions, "string size overflow", location);
    }
    total += length;
  }
  if (count > 1) {
    const std::size_t separator_length = separator.size();
    const std::size_t separator_count = count - 1;
    if (separator_length > 0 && separator_count > (max_size - total) / separator_length) {
      return emit_error(vm, emissions, "string size overflow", location);
    }
    total += separator_length * separator_count;
  }
  std::string out;
  if (total > out.max_size()) {
    return emit_error(vm, emissions, "string size overflow", location);
  }
  out.reserve(total);
  for (std::size_t i = 0; i < count; ++i) {
    if (i > 0) {
      out.append(separator);
    }
    out.append(array->elements()[i].string->view());
  }
  emissions.push_back(allocate_utf8_string(vm, out, location));
  return Result::normal();
}

std::size_t clamp_slice_index(std::int64_t index, std::size_t length) {
  if (index >= 0) {
    const std::uint64_t value = static_cast<std::uint64_t>(index);
    if (value >= static_cast<std::uint64_t>(length)) {
      return length;
    }
    return static_cast<std::size_t>(value);
  }
  const std::uint64_t distance = static_cast<std::uint64_t>(-(index + 1)) + 1;
  if (distance >= static_cast<std::uint64_t>(length)) {
    return 0;
  }
  return length - static_cast<std::size_t>(distance);
}

Result slice_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() < 2 || args.size() > 3) {
    return named_error(vm, emissions, "slice", " expects two or three arguments", location);
  }
  if (!array_argument(args[0]) && !string_argument(args[0])) {
    return named_error(vm, emissions, "slice", " expects an array or string", location);
  }
  if (!args[1].is_int()) {
    return named_error(vm, emissions, "slice", " expects an integer start", location);
  }
  if (args.size() == 3 && !args[2].is_int()) {
    return named_error(vm, emissions, "slice", " expects an integer end", location);
  }
  if (string_argument(args[0])) {
    GCRoot input_root(vm.heap, args[0]);
    const std::string_view text = args[0].string->view();
    const std::size_t length = utf8::codepoint_count(text);
    const std::size_t start = clamp_slice_index(args[1].integer, length);
    const std::size_t end = args.size() == 3 ? clamp_slice_index(args[2].integer, length) : length;
    if (end <= start) {
      emissions.push_back(allocate_utf8_string(vm, {}, location));
      return Result::normal();
    }
    const std::size_t begin_byte = utf8::byte_offset(text, start);
    const std::size_t end_byte = utf8::byte_offset(text, end);
    emissions.push_back(
        allocate_utf8_string(vm, text.substr(begin_byte, end_byte - begin_byte), location));
    return Result::normal();
  }
  const Array* array = args[0].array;
  const std::size_t length = array->length;
  const std::size_t start = clamp_slice_index(args[1].integer, length);
  const std::size_t end = args.size() == 3 ? clamp_slice_index(args[2].integer, length) : length;
  if (end <= start) {
    return emit_empty_array(vm, location, emissions);
  }
  const std::size_t count = end - start;
  const Value* base = array->elements().data() + start;
  return emit_new_array(vm, std::span<const Value>(base, count), location, emissions);
}

Result concat_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                       SourceLocation location) {
  if (args.empty()) {
    return named_error(vm, emissions, "concat", " expects at least one array or string", location);
  }
  if (array_argument(args[0])) {
    for (const Value& arg : args) {
      if (!array_argument(arg)) {
        return emit_error(vm, emissions, "concat expects all arrays or all strings", location);
      }
    }
    std::size_t total = 0;
    for (const Value& arg : args) {
      const std::size_t length = arg.array->length;
      if (length > std::numeric_limits<std::size_t>::max() - total) {
        return emit_error(vm, emissions, "array size overflow", location);
      }
      total += length;
    }
    if (!array_size_valid(total)) {
      return emit_error(vm, emissions, "array size overflow", location);
    }
    std::vector<Value> values;
    values.reserve(total);
    GCRoot values_root(vm.heap, &values);
    for (const Value& arg : args) {
      const Array* array = arg.array;
      for (std::size_t i = 0; i < array->length; ++i) {
        values.push_back(array->elements()[i]);
      }
    }
    return emit_new_array(vm, values, location, emissions);
  }
  if (string_argument(args[0])) {
    for (const Value& arg : args) {
      if (!string_argument(arg)) {
        return emit_error(vm, emissions, "concat expects all arrays or all strings", location);
      }
    }
    GCRoot args_root(vm.heap, args);
    std::string out;
    std::size_t total = 0;
    for (const Value& arg : args) {
      const std::size_t length = arg.string->view().size();
      if (length > out.max_size() - total) {
        return emit_error(vm, emissions, "string size overflow", location);
      }
      total += length;
    }
    out.reserve(total);
    for (const Value& arg : args) {
      out.append(arg.string->view());
    }
    emissions.push_back(allocate_utf8_string(vm, out, location));
    return Result::normal();
  }
  return emit_error(vm, emissions, "concat expects all arrays or all strings", location);
}

Result append_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                       SourceLocation location) {
  if (args.empty() || !array_argument(args[0])) {
    return named_error(vm, emissions, "append", " expects an array", location);
  }
  Array* array = args[0].array;
  GCRoot array_root(vm.heap, &array->header);
  GCRoot original_root(vm.heap, args[0]);
  const std::size_t count = args.size() - 1;
  if (count == 0) {
    emissions.push_back(args[0]);
    return Result::normal();
  }
  const std::size_t old_length = array->length;
  if (count > std::numeric_limits<std::size_t>::max() - old_length) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  const std::size_t new_length = old_length + count;
  if (!array_size_valid(new_length)) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  vm.heap.array_reserve(*array, new_length);
  std::span<Value> slots = array->slots();
  for (std::size_t i = 0; i < count; ++i) {
    slots[old_length + i] = args[i + 1];
  }
  array->length = new_length;
  emissions.push_back(args[0]);
  return Result::normal();
}

Result reverse_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                        SourceLocation location, bool copy) {
  const std::string_view name = copy ? "reversed" : "reverse";
  if (args.empty() || !array_argument(args[0])) {
    if (copy && !args.empty() && string_argument(args[0])) {
      GCRoot input_root(vm.heap, args[0]);
      const std::string_view text = args[0].string->view();
      std::vector<StringUnit> units;
      decode_string_units(text, units);
      std::string out;
      if (text.size() <= out.max_size()) {
        out.reserve(text.size());
      }
      for (auto it = units.rbegin(); it != units.rend(); ++it) {
        if (it->codepoint == utf8::INVALID_CODEPOINT) {
          if (it->length > out.max_size() - out.size()) {
            return emit_error(vm, emissions, "string size overflow", location);
          }
          out.append(text.substr(it->offset, it->length));
        } else if (!append_encoded_codepoint(it->codepoint, out)) {
          return emit_error(vm, emissions, "string size overflow", location);
        }
      }
      emissions.push_back(allocate_utf8_string(vm, out, location));
      return Result::normal();
    }
    std::string message(name);
    message.append(copy ? " expects an array or string" : " expects an array");
    return emit_error(vm, emissions, message, location);
  }
  Array* array = args[0].array;
  if (!copy) {
    GCRoot array_root(vm.heap, &array->header);
    std::span<Value> slots = array->slots();
    for (std::size_t i = 0; i < array->length / 2; ++i) {
      std::swap(slots[i], slots[array->length - 1 - i]);
    }
    emissions.push_back(args[0]);
    return Result::normal();
  }
  std::vector<Value> values;
  values.reserve(array->length);
  GCRoot values_root(vm.heap, &values);
  const Array* input = args[0].array;
  for (std::size_t i = input->length; i > 0; --i) {
    values.push_back(input->elements()[i - 1]);
  }
  return emit_new_array(vm, values, location, emissions);
}

Result enumerate_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                          SourceLocation location) {
  if (args.size() != 1) {
    return named_error(vm, emissions, "enumerate", " expects an array or string", location);
  }
  std::vector<Value> input;
  GCRoot input_root(vm.heap, &input);
  if (array_argument(args[0])) {
    snapshot_array(args[0], input);
  } else if (string_argument(args[0])) {
    std::vector<char32_t> codepoints;
    if (!decode_valid_codepoints(args[0].string->view(), codepoints)) {
      return emit_error(vm, emissions, "enumerate expects a valid UTF-8 string", location);
    }
    input.reserve(codepoints.size());
    for (const char32_t codepoint : codepoints) {
      input.push_back(Value::from_char(codepoint, location));
    }
  } else {
    return named_error(vm, emissions, "enumerate", " expects an array or string", location);
  }
  if (!array_size_valid(input.size())) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  std::vector<Value> rows;
  GCRoot rows_root(vm.heap, &rows);
  rows.reserve(input.size());
  for (std::size_t i = 0; i < input.size(); ++i) {
    const std::array<Value, 2> pair{Value::from_int(static_cast<std::int64_t>(i), location),
                                    input[i]};
    bool fits = false;
    Array* row = make_array_copy(vm, pair, fits);
    if (!fits) {
      return emit_error(vm, emissions, "array size overflow", location);
    }
    rows.push_back(Value::from_array(row, location));
  }
  return emit_new_array(vm, rows, location, emissions);
}

Result chunk_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() != 2) {
    return named_error(vm, emissions, "chunk", " expects an array or string and a size", location);
  }
  if (!array_argument(args[0]) && !string_argument(args[0])) {
    return named_error(vm, emissions, "chunk", " expects an array or string", location);
  }
  if (!args[1].is_int() || args[1].integer <= 0) {
    return named_error(vm, emissions, "chunk", " expects a positive integer size", location);
  }
  const std::size_t chunk_size = static_cast<std::size_t>(args[1].integer);
  if (string_argument(args[0])) {
    GCRoot input_root(vm.heap, args[0]);
    const std::string_view text = args[0].string->view();
    std::vector<StringUnit> units;
    decode_string_units(text, units);
    const std::size_t length = units.size();
    const std::size_t count = length / chunk_size + (length % chunk_size != 0 ? 1 : 0);
    if (!array_size_valid(count)) {
      return emit_error(vm, emissions, "array size overflow", location);
    }
    std::vector<Value> chunks;
    GCRoot chunks_root(vm.heap, &chunks);
    chunks.reserve(count);
    std::size_t start = 0;
    while (start < length) {
      const std::size_t remaining = length - start;
      const std::size_t take = remaining < chunk_size ? remaining : chunk_size;
      const std::size_t begin_byte = units[start].offset;
      const std::size_t end_unit = start + take - 1;
      const std::size_t end_byte = units[end_unit].offset + units[end_unit].length;
      chunks.push_back(
          allocate_utf8_string(vm, text.substr(begin_byte, end_byte - begin_byte), location));
      start += take;
    }
    return emit_new_array(vm, chunks, location, emissions);
  }
  const Array* array = args[0].array;
  const std::size_t length = array->length;
  const std::size_t count = length / chunk_size + (length % chunk_size != 0 ? 1 : 0);
  if (!array_size_valid(count)) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  std::vector<Value> chunks;
  GCRoot chunks_root(vm.heap, &chunks);
  chunks.reserve(count);
  std::size_t start = 0;
  while (start < length) {
    const std::size_t remaining = length - start;
    const std::size_t take = remaining < chunk_size ? remaining : chunk_size;
    const Value* base = array->elements().data() + start;
    bool fits = false;
    Array* chunk = make_array_copy(vm, std::span<const Value>(base, take), fits);
    if (!fits) {
      return emit_error(vm, emissions, "array size overflow", location);
    }
    chunks.push_back(Value::from_array(chunk, location));
    start += take;
  }
  return emit_new_array(vm, chunks, location, emissions);
}

void flatten_value(const Value& value, std::int64_t depth, std::vector<Array*>& active,
                   std::vector<Value>& out) {
  if (depth <= 0 || !array_argument(value)) {
    out.push_back(value);
    return;
  }
  Array* array = value.array;
  if (std::find(active.begin(), active.end(), array) != active.end()) {
    out.push_back(value);
    return;
  }
  active.push_back(array);
  for (const Value& element : array->elements()) {
    flatten_value(element, depth - 1, active, out);
  }
  active.pop_back();
}

Result flatten_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                        SourceLocation location) {
  if (args.empty() || args.size() > 2) {
    return named_error(vm, emissions, "flatten", " expects an array and an optional depth",
                       location);
  }
  if (!array_argument(args[0])) {
    return named_error(vm, emissions, "flatten", " expects an array", location);
  }
  std::int64_t depth = 1;
  if (args.size() == 2) {
    if (!args[1].is_int()) {
      return named_error(vm, emissions, "flatten", " expects an integer depth", location);
    }
    depth = args[1].integer;
    if (depth < 0) {
      return named_error(vm, emissions, "flatten", " expects a non-negative depth", location);
    }
  }
  std::vector<Value> values;
  GCRoot values_root(vm.heap, &values);
  std::vector<Array*> active;
  const Array* array = args[0].array;
  for (const Value& element : array->elements()) {
    flatten_value(element, depth, active, values);
  }
  return emit_new_array(vm, values, location, emissions);
}

Result zip_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  for (const Value& arg : args) {
    if (!array_argument(arg)) {
      return named_error(vm, emissions, "zip", " expects arrays", location);
    }
  }
  if (args.empty()) {
    return emit_empty_array(vm, location, emissions);
  }
  if (args.size() == 1) {
    std::vector<Value> values;
    GCRoot values_root(vm.heap, &values);
    snapshot_array(args[0], values);
    return emit_new_array(vm, values, location, emissions);
  }
  std::size_t shortest = args[0].array->length;
  for (const Value& arg : args) {
    shortest = std::min(shortest, arg.array->length);
  }
  if (!array_size_valid(shortest) || !array_size_valid(args.size())) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  std::vector<Value> rows;
  GCRoot rows_root(vm.heap, &rows);
  rows.reserve(shortest);
  for (std::size_t i = 0; i < shortest; ++i) {
    Array* row = vm.heap.allocate_array(args.size());
    GCRoot row_root(vm.heap, &row->header);
    std::span<Value> slots = row->slots();
    for (std::size_t j = 0; j < args.size(); ++j) {
      slots[j] = args[j].array->elements()[i];
    }
    row->length = args.size();
    rows.push_back(Value::from_array(row, location));
  }
  return emit_new_array(vm, rows, location, emissions);
}

Result map_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location, bool in_place, SymbolId work_symbol,
                    std::string_view name) {
  if (args.size() != 2) {
    std::string message(name);
    message.append(in_place ? " expects an array and a closure"
                            : " expects an array or string and a closure");
    return emit_error(vm, emissions, message, location);
  }
  if (!args[1].is_closure() || args[1].closure == nullptr) {
    std::string message(name);
    message.append(" expects a closure");
    return emit_error(vm, emissions, message, location);
  }
  std::vector<Value> input;
  GCRoot input_root(vm.heap, &input);
  bool is_string = false;
  const Result snapshotted =
      snapshot_sequence(vm, args[0], true, !in_place, name, input, is_string, location, emissions);
  if (!snapshotted.is_normal()) {
    return snapshotted;
  }
  GCRoot closure_root(vm.heap, args[1]);
  std::vector<Value> results;
  std::vector<Value> diagnostics;
  GCRoot results_root(vm.heap, &results);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  results.reserve(input.size());
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  for (const Value& element : input) {
    std::array<Value, 1> call_args{element};
    const Result status =
        invoke_array_callback(vm, args[1].closure, call_args, location, work_symbol, callback_value,
                              callback_error, diagnostics, emissions);
    if (status.is_interrupt()) {
      emissions.clear();
      emissions.push_back(callback_error);
      return status;
    }
    if (status.is_exit()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return status;
    }
    if (is_string && !callback_value.is_char()) {
      std::string message(name);
      message.append(" expects character results");
      return emit_error(vm, emissions, message, location);
    }
    results.push_back(callback_value);
  }
  Result committed = is_string
                         ? emit_from_chars(vm, results, name, location, emissions)
                         : (in_place ? commit_in_place(vm, args[0], results, location, emissions)
                                     : emit_new_array(vm, results, location, emissions));
  if (!committed.is_normal()) {
    return committed;
  }
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result filter_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                       SourceLocation location, SymbolId work_symbol) {
  if (args.size() != 2) {
    return named_error(vm, emissions, "filter", " expects an array or string and a closure",
                       location);
  }
  if (!args[1].is_closure() || args[1].closure == nullptr) {
    return named_error(vm, emissions, "filter", " expects a closure", location);
  }
  std::vector<Value> input;
  std::vector<Value> results;
  std::vector<Value> diagnostics;
  GCRoot input_root(vm.heap, &input);
  GCRoot results_root(vm.heap, &results);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  bool is_string = false;
  const Result snapshotted =
      snapshot_sequence(vm, args[0], true, true, "filter", input, is_string, location, emissions);
  if (!snapshotted.is_normal()) {
    return snapshotted;
  }
  GCRoot closure_root(vm.heap, args[1]);
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  for (const Value& element : input) {
    std::array<Value, 1> call_args{element};
    const Result status =
        invoke_array_callback(vm, args[1].closure, call_args, location, work_symbol, callback_value,
                              callback_error, diagnostics, emissions);
    if (status.is_interrupt()) {
      emissions.clear();
      emissions.push_back(callback_error);
      return status;
    }
    if (status.is_exit()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return status;
    }
    if (is_truthy_value(callback_value)) {
      results.push_back(element);
    }
  }
  const Result emitted = is_string ? emit_from_chars(vm, results, "filter", location, emissions)
                                   : emit_new_array(vm, results, location, emissions);
  if (!emitted.is_normal()) {
    return emitted;
  }
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result fold_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location, SymbolId work_symbol) {
  if (args.size() < 2 || args.size() > 3) {
    return named_error(vm, emissions, "fold", " expects two or three arguments", location);
  }
  const bool has_init = args.size() == 3;
  const Value& function_value = has_init ? args[2] : args[1];
  if (!function_value.is_closure() || function_value.closure == nullptr) {
    return named_error(vm, emissions, "fold", " expects a closure", location);
  }
  std::vector<Value> input;
  std::vector<Value> diagnostics;
  GCRoot input_root(vm.heap, &input);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  bool is_string = false;
  const Result snapshotted =
      snapshot_sequence(vm, args[0], true, true, "fold", input, is_string, location, emissions);
  if (!snapshotted.is_normal()) {
    return snapshotted;
  }
  GCRoot closure_root(vm.heap, function_value);
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  if (!has_init && input.empty()) {
    emissions.push_back(Value::nil(location));
    emit_warning(vm, emissions, is_string ? "fold on empty string" : "fold on empty array",
                 location);
    return Result::normal();
  }
  if (!has_init && input.size() == 1) {
    emissions.push_back(input.front());
    return Result::normal();
  }
  Value accumulator = has_init ? args[1] : input.front();
  GCRoot accumulator_root(vm.heap, &accumulator);
  const std::size_t start = has_init ? 0 : 1;
  for (std::size_t i = start; i < input.size(); ++i) {
    std::array<Value, 2> call_args{accumulator, input[i]};
    const Result status =
        invoke_array_callback(vm, function_value.closure, call_args, location, work_symbol,
                              callback_value, callback_error, diagnostics, emissions);
    if (status.is_interrupt()) {
      emissions.clear();
      emissions.push_back(callback_error);
      return status;
    }
    if (status.is_exit()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return status;
    }
    accumulator = callback_value;
  }
  emissions.push_back(accumulator);
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result quantification_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                               SourceLocation location, SymbolId work_symbol, bool for_all) {
  const std::string_view name = for_all ? "forall" : "exists";
  if (args.size() != 2) {
    std::string message(name);
    message.append(" expects an array or string and a closure");
    return emit_error(vm, emissions, message, location);
  }
  if (!args[1].is_closure() || args[1].closure == nullptr) {
    return named_error(vm, emissions, name, " expects a closure", location);
  }
  std::vector<Value> input;
  std::vector<Value> diagnostics;
  GCRoot input_root(vm.heap, &input);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  bool is_string = false;
  const Result snapshotted =
      snapshot_sequence(vm, args[0], true, true, name, input, is_string, location, emissions);
  if (!snapshotted.is_normal()) {
    return snapshotted;
  }
  GCRoot closure_root(vm.heap, args[1]);
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  bool result = for_all;
  for (const Value& element : input) {
    std::array<Value, 1> call_args{element};
    const Result status =
        invoke_array_callback(vm, args[1].closure, call_args, location, work_symbol, callback_value,
                              callback_error, diagnostics, emissions);
    if (status.is_interrupt()) {
      emissions.clear();
      emissions.push_back(callback_error);
      return status;
    }
    if (status.is_exit()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return status;
    }
    const bool truth = is_truthy_value(callback_value);
    if (for_all ? !truth : truth) {
      result = !for_all;
      break;
    }
  }
  emissions.push_back(Value::from_bool(result, location));
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result find_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location, SymbolId work_symbol) {
  if (args.size() != 2) {
    return named_error(vm, emissions, "find", " expects an array or string and a closure",
                       location);
  }
  if (!args[1].is_closure() || args[1].closure == nullptr) {
    return named_error(vm, emissions, "find", " expects a closure", location);
  }
  std::vector<Value> input;
  std::vector<Value> diagnostics;
  GCRoot input_root(vm.heap, &input);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  bool is_string = false;
  const Result snapshotted =
      snapshot_sequence(vm, args[0], true, true, "find", input, is_string, location, emissions);
  if (!snapshotted.is_normal()) {
    return snapshotted;
  }
  GCRoot closure_root(vm.heap, args[1]);
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  for (std::size_t i = 0; i < input.size(); ++i) {
    std::array<Value, 1> call_args{input[i]};
    const Result status =
        invoke_array_callback(vm, args[1].closure, call_args, location, work_symbol, callback_value,
                              callback_error, diagnostics, emissions);
    if (status.is_interrupt()) {
      emissions.clear();
      emissions.push_back(callback_error);
      return status;
    }
    if (status.is_exit()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return status;
    }
    if (is_truthy_value(callback_value)) {
      emissions.push_back(Value::from_int(static_cast<std::int64_t>(i), location));
      emissions.push_back(Value::from_bool(true, location));
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return Result::normal();
    }
  }
  emissions.push_back(Value::nil(location));
  emissions.push_back(Value::from_bool(false, location));
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result sort_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location, bool in_place, SymbolId work_symbol,
                     std::string_view name) {
  if (args.empty() || args.size() > 2) {
    std::string message(name);
    message.append(in_place ? " expects an array and an optional comparator"
                            : " expects an array or string and an optional comparator");
    return emit_error(vm, emissions, message, location);
  }
  const bool has_comparator = args.size() == 2;
  if (has_comparator && (!args[1].is_closure() || args[1].closure == nullptr)) {
    return named_error(vm, emissions, name, " expects a closure comparator", location);
  }
  std::vector<Value> input;
  std::vector<Value> diagnostics;
  GCRoot input_root(vm.heap, &input);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  bool is_string = false;
  if (in_place) {
    if (!array_argument(args[0])) {
      return named_error(vm, emissions, name, " expects an array", location);
    }
    snapshot_array(args[0], input);
  } else {
    const Result snapshotted =
        snapshot_sequence(vm, args[0], true, true, name, input, is_string, location, emissions);
    if (!snapshotted.is_normal()) {
      return snapshotted;
    }
  }
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  Value failure_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  GCRoot failure_error_root(vm.heap, &failure_error);
  bool failed = false;
  Result failure_status = Result::normal();
  const auto comparator = [&](const Value& left, const Value& right) -> bool {
    if (failed) {
      return false;
    }
    if (!has_comparator) {
      const ValueOrder order = compare_values(left, right);
      if (order == ValueOrder::INCOMPARABLE) {
        failed = true;
        failure_status = Result::interrupt();
        failure_error = make_diagnostic(vm, vm.error_symbol, "incomparable types", location);
        return false;
      }
      return order == ValueOrder::LESS;
    }
    std::array<Value, 2> call_args{left, right};
    const Result status =
        invoke_array_callback(vm, args[1].closure, call_args, location, work_symbol, callback_value,
                              callback_error, diagnostics, emissions);
    if (status.is_interrupt()) {
      failed = true;
      failure_status = status;
      failure_error = callback_error;
      return false;
    }
    if (status.is_exit()) {
      failed = true;
      failure_status = status;
      return false;
    }
    if (!callback_value.is_int() && !callback_value.is_float()) {
      failed = true;
      failure_status = Result::interrupt();
      std::string message(name);
      message.append(" comparator expects a number");
      failure_error = make_diagnostic(vm, vm.error_symbol, message, location);
      return false;
    }
    if (callback_value.is_float()) {
      if (std::isnan(callback_value.floating)) {
        failed = true;
        failure_status = Result::interrupt();
        std::string message(name);
        message.append(" comparator returned NaN");
        failure_error = make_diagnostic(vm, vm.error_symbol, message, location);
        return false;
      }
      return callback_value.floating < 0.0;
    }
    return callback_value.integer < 0;
  };
  std::vector<Value> scratch(input.size(), Value::nil(location));
  GCRoot scratch_root(vm.heap, &scratch);
  auto sort_range = [&](auto&& self, std::size_t begin, std::size_t end) -> void {
    if (failed || end - begin <= 1) {
      return;
    }
    const std::size_t middle = begin + (end - begin) / 2;
    self(self, begin, middle);
    if (failed) {
      return;
    }
    self(self, middle, end);
    if (failed) {
      return;
    }
    std::size_t left = begin;
    std::size_t right = middle;
    std::size_t out = begin;
    while (left < middle && right < end) {
      const bool right_less = comparator(input[right], input[left]);
      if (failed) {
        return;
      }
      if (right_less) {
        scratch[out++] = input[right++];
      } else {
        scratch[out++] = input[left++];
      }
    }
    while (left < middle) {
      scratch[out++] = input[left++];
    }
    while (right < end) {
      scratch[out++] = input[right++];
    }
    for (std::size_t index = begin; index < end; ++index) {
      input[index] = scratch[index];
    }
  };
  sort_range(sort_range, 0, input.size());
  if (failed) {
    if (failure_status.is_exit()) {
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      return failure_status;
    }
    emissions.clear();
    emissions.push_back(failure_error);
    return failure_status;
  }
  Result completed = is_string
                         ? emit_from_chars(vm, input, name, location, emissions)
                         : (in_place ? commit_in_place(vm, args[0], input, location, emissions)
                                     : emit_new_array(vm, input, location, emissions));
  if (!completed.is_normal()) {
    return completed;
  }
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

Result dedup_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location, bool in_place, SymbolId work_symbol,
                      std::string_view name) {
  if (args.empty() || args.size() > 2) {
    std::string message(name);
    message.append(in_place ? " expects an array and an optional comparator"
                            : " expects an array or string and an optional comparator");
    return emit_error(vm, emissions, message, location);
  }
  const bool has_comparator = args.size() == 2;
  if (has_comparator && (!args[1].is_closure() || args[1].closure == nullptr)) {
    return named_error(vm, emissions, name, " expects a closure comparator", location);
  }
  std::vector<Value> input;
  std::vector<Value> results;
  std::vector<Value> diagnostics;
  GCRoot input_root(vm.heap, &input);
  GCRoot results_root(vm.heap, &results);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  bool is_string = false;
  if (in_place) {
    if (!array_argument(args[0])) {
      return named_error(vm, emissions, name, " expects an array", location);
    }
    snapshot_array(args[0], input);
  } else {
    const Result snapshotted =
        snapshot_sequence(vm, args[0], true, true, name, input, is_string, location, emissions);
    if (!snapshotted.is_normal()) {
      return snapshotted;
    }
  }
  Value callback_value = Value::nil(location);
  Value callback_error = Value::nil(location);
  GCRoot callback_value_root(vm.heap, &callback_value);
  GCRoot callback_error_root(vm.heap, &callback_error);
  for (const Value& element : input) {
    bool duplicate = false;
    for (const Value& kept : results) {
      if (!has_comparator) {
        if (values_equal(element, kept)) {
          duplicate = true;
          break;
        }
        continue;
      }
      std::array<Value, 2> call_args{element, kept};
      const Result status =
          invoke_array_callback(vm, args[1].closure, call_args, location, work_symbol,
                                callback_value, callback_error, diagnostics, emissions);
      if (status.is_interrupt()) {
        emissions.clear();
        emissions.push_back(callback_error);
        return status;
      }
      if (status.is_exit()) {
        emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
        return status;
      }
      if (!callback_value.is_int() && !callback_value.is_float()) {
        return named_error(vm, emissions, name, " comparator expects a number", location);
      }
      if (callback_value.is_float() && std::isnan(callback_value.floating)) {
        return named_error(vm, emissions, name, " comparator returned NaN", location);
      }
      const bool equal =
          callback_value.is_float() ? callback_value.floating == 0.0 : callback_value.integer == 0;
      if (equal) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      results.push_back(element);
    }
  }
  Result completed = is_string
                         ? emit_from_chars(vm, results, name, location, emissions)
                         : (in_place ? commit_in_place(vm, args[0], results, location, emissions)
                                     : emit_new_array(vm, results, location, emissions));
  if (!completed.is_normal()) {
    return completed;
  }
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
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
  const SymbolId truthy_symbol = vm.intern("truthy");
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
  const std::array<Value, 1> condition_fields{args[0]};
  const Value truthy_condition = vm.make_object(truthy_symbol, condition_fields, location);
  GCRoot truthy_root(vm.heap, truthy_condition);
  const std::array<Value, 5> match_fields{truthy_condition, Value::from_bool(false), exit_block,
                                          any_pattern, call_block};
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

Result range_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() < 2 || args.size() > 3) {
    return emit_error(vm, emissions, "range expects two or three arguments", location);
  }
  if (!all_numbers(args)) {
    return emit_error(vm, emissions, "range expects numbers", location);
  }
  if (!any_float(args)) {
    const std::int64_t start = args[0].integer;
    const std::int64_t end = args[1].integer;
    const std::int64_t step = args.size() == 3 ? args[2].integer : 1;
    if (step == 0) {
      const Result result = emit_empty_array(vm, location, emissions);
      emit_warning(vm, emissions, "range step must not be zero", location);
      return result;
    }
    if ((step > 0 && start > end) || (step < 0 && start < end)) {
      const Result result = emit_empty_array(vm, location, emissions);
      emit_warning(vm, emissions,
                   step > 0 ? "range step must be negative" : "range step must be positive",
                   location);
      return result;
    }
    if (start == end) {
      return emit_empty_array(vm, location, emissions);
    }
    const std::uint64_t diff =
        step > 0 ? static_cast<std::uint64_t>(end) - static_cast<std::uint64_t>(start)
                 : static_cast<std::uint64_t>(start) - static_cast<std::uint64_t>(end);
    const std::uint64_t stride = step > 0
                                     ? static_cast<std::uint64_t>(step)
                                     : static_cast<std::uint64_t>(-(step + 1)) + std::uint64_t{1};
    const std::uint64_t count = diff / stride + (diff % stride != 0 ? 1 : 0);
    if (count > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
        !array_size_valid(static_cast<std::size_t>(count))) {
      return emit_error(vm, emissions, "array size overflow", location);
    }
    std::vector<Value> values;
    values.reserve(static_cast<std::size_t>(count));
    std::int64_t current = start;
    for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
      values.push_back(Value::from_int(current, location));
      if (i + 1 < static_cast<std::size_t>(count)) {
        current += step;
      }
    }
    return emit_new_array(vm, values, location, emissions);
  }
  const double start = number_as_double(args[0]);
  const double end = number_as_double(args[1]);
  const double step = args.size() == 3 ? number_as_double(args[2]) : 1.0;
  if (!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(step)) {
    return emit_error(vm, emissions, "range expects finite numbers", location);
  }
  if (step == 0.0) {
    const Result result = emit_empty_array(vm, location, emissions);
    emit_warning(vm, emissions, "range step must not be zero", location);
    return result;
  }
  if ((step > 0.0 && start > end) || (step < 0.0 && start < end)) {
    const Result result = emit_empty_array(vm, location, emissions);
    emit_warning(vm, emissions,
                 step > 0.0 ? "range step must be negative" : "range step must be positive",
                 location);
    return result;
  }
  if (start == end) {
    return emit_empty_array(vm, location, emissions);
  }
  const double span = step > 0.0 ? (end - start) / step : (start - end) / (-step);
  if (!std::isfinite(span) || span > static_cast<double>(std::numeric_limits<std::size_t>::max())) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  const std::size_t maximum = static_cast<std::size_t>(std::ceil(span)) + 1;
  if (!array_size_valid(maximum)) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  std::vector<Value> values;
  values.reserve(maximum > 1 ? maximum - 1 : maximum);
  double value = start;
  std::size_t iterations = 0;
  while (step > 0.0 ? value < end : value > end) {
    if (iterations >= maximum) {
      break;
    }
    values.push_back(Value::from_float(value, location));
    const double next = value + step;
    if (next == value) {
      break;
    }
    value = next;
    ++iterations;
  }
  return emit_new_array(vm, values, location, emissions);
}

Result contains_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                         SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "contains expects two arguments", location);
  }
  if (array_argument(args[0])) {
    const Array* array = args[0].array;
    bool found = false;
    for (const Value& element : array->elements()) {
      if (values_equal(element, args[1])) {
        found = true;
        break;
      }
    }
    emissions.push_back(Value::from_bool(found, location));
    return Result::normal();
  }
  if (string_argument(args[0])) {
    if (!args[1].is_char()) {
      return emit_error(vm, emissions, "contains expects a character", location);
    }
    GCRoot input_root(vm.heap, args[0]);
    std::vector<StringUnit> units;
    decode_string_units(args[0].string->view(), units);
    bool found = false;
    for (const StringUnit& unit : units) {
      if (unit.codepoint == args[1].character) {
        found = true;
        break;
      }
    }
    emissions.push_back(Value::from_bool(found, location));
    return Result::normal();
  }
  return emit_error(vm, emissions, "contains expects an array or string", location);
}

Result search_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                       SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "search expects two arguments", location);
  }
  if (array_argument(args[0])) {
    if (!array_argument(args[1])) {
      return emit_error(vm, emissions, "search expects an array slice", location);
    }
    const Array* receiver = args[0].array;
    const Array* needle = args[1].array;
    if (needle->length == 0) {
      emissions.push_back(Value::from_int(0, location));
      emissions.push_back(Value::from_bool(true, location));
      return Result::normal();
    }
    if (needle->length <= receiver->length) {
      const std::size_t limit = receiver->length - needle->length;
      for (std::size_t i = 0; i <= limit; ++i) {
        bool matches = true;
        for (std::size_t j = 0; j < needle->length; ++j) {
          if (!values_equal(receiver->elements()[i + j], needle->elements()[j])) {
            matches = false;
            break;
          }
        }
        if (matches) {
          emissions.push_back(Value::from_int(static_cast<std::int64_t>(i), location));
          emissions.push_back(Value::from_bool(true, location));
          return Result::normal();
        }
      }
    }
    emissions.push_back(Value::nil(location));
    emissions.push_back(Value::from_bool(false, location));
    return Result::normal();
  }
  if (string_argument(args[0])) {
    if (!string_argument(args[1])) {
      return emit_error(vm, emissions, "search expects a string substring", location);
    }
    GCRoot receiver_root(vm.heap, args[0]);
    GCRoot needle_root(vm.heap, args[1]);
    const std::string_view receiver_text = args[0].string->view();
    const std::string_view needle_text = args[1].string->view();
    std::vector<StringUnit> receiver;
    std::vector<StringUnit> needle;
    decode_string_units(receiver_text, receiver);
    decode_string_units(needle_text, needle);
    if (needle.empty()) {
      emissions.push_back(Value::from_int(0, location));
      emissions.push_back(Value::from_bool(true, location));
      return Result::normal();
    }
    if (needle.size() <= receiver.size()) {
      const std::size_t limit = receiver.size() - needle.size();
      for (std::size_t i = 0; i <= limit; ++i) {
        bool matches = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
          if (!unit_bytes_equal(receiver_text, receiver[i + j], needle_text, needle[j])) {
            matches = false;
            break;
          }
        }
        if (matches) {
          emissions.push_back(Value::from_int(static_cast<std::int64_t>(i), location));
          emissions.push_back(Value::from_bool(true, location));
          return Result::normal();
        }
      }
    }
    emissions.push_back(Value::nil(location));
    emissions.push_back(Value::from_bool(false, location));
    return Result::normal();
  }
  return emit_error(vm, emissions, "search expects an array or string", location);
}

template <bool Starts>
Result starts_ends_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                            SourceLocation location) {
  const std::string_view name = Starts ? "starts_with" : "ends_with";
  if (args.size() != 2) {
    std::string message(name);
    message.append(" expects two arguments");
    return emit_error(vm, emissions, message, location);
  }
  if (array_argument(args[0])) {
    if (!array_argument(args[1])) {
      std::string message(name);
      message.append(Starts ? " expects an array prefix" : " expects an array suffix");
      return emit_error(vm, emissions, message, location);
    }
    GCRoot receiver_root(vm.heap, args[0]);
    GCRoot needle_root(vm.heap, args[1]);
    const Array* receiver = args[0].array;
    const Array* needle = args[1].array;
    bool result = false;
    if (needle->length <= receiver->length) {
      result = true;
      for (std::size_t i = 0; i < needle->length; ++i) {
        const std::size_t index = Starts ? i : receiver->length - needle->length + i;
        if (!values_equal(receiver->elements()[index], needle->elements()[i])) {
          result = false;
          break;
        }
      }
    }
    emissions.push_back(Value::from_bool(result, location));
    return Result::normal();
  }
  if (string_argument(args[0])) {
    if (!string_argument(args[1])) {
      std::string message(name);
      message.append(Starts ? " expects a string prefix" : " expects a string suffix");
      return emit_error(vm, emissions, message, location);
    }
    const std::string_view receiver = args[0].string->view();
    const std::string_view needle = args[1].string->view();
    const bool result = Starts ? receiver.starts_with(needle) : receiver.ends_with(needle);
    emissions.push_back(Value::from_bool(result, location));
    return Result::normal();
  }
  std::string message(name);
  message.append(" expects an array or string");
  return emit_error(vm, emissions, message, location);
}

Result repeat_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                       SourceLocation location) {
  if (args.size() != 2) {
    return emit_error(vm, emissions, "repeat expects two arguments", location);
  }
  if (!args[1].is_int() || args[1].integer < 0) {
    return emit_error(vm, emissions, "repeat expects a non-negative integer count", location);
  }
  const std::uint64_t raw_count = static_cast<std::uint64_t>(args[1].integer);
  if (raw_count > std::numeric_limits<std::size_t>::max()) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  const std::size_t count = static_cast<std::size_t>(raw_count);
  if (!array_size_valid(count)) {
    return emit_error(vm, emissions, "array size overflow", location);
  }
  GCRoot item_root(vm.heap, args[0]);
  Array* array = vm.heap.allocate_array(count);
  GCRoot array_root(vm.heap, &array->header);
  std::span<Value> slots = array->slots();
  for (std::size_t i = 0; i < count; ++i) {
    slots[i] = args[0];
  }
  array->length = count;
  emissions.push_back(Value::from_array(array, location));
  return Result::normal();
}

int ascii_digit_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'Z') {
    return c - 'A' + 10;
  }
  return -1;
}

int char_digit_value(char32_t codepoint) {
  if (codepoint > 127) {
    return -1;
  }
  return ascii_digit_value(static_cast<char>(codepoint));
}

bool parse_base_argument(VM& vm, std::span<Value> args, std::size_t index, std::string_view name,
                         int& base, std::vector<Value>& emissions, SourceLocation location) {
  base = 10;
  if (args.size() <= index) {
    return true;
  }
  if (!args[index].is_int() || args[index].integer < 2 || args[index].integer > 36) {
    std::string message(name);
    message.append(" base must be between 2 and 36");
    emit_error(vm, emissions, message, location);
    return false;
  }
  base = static_cast<int>(args[index].integer);
  return true;
}

enum class IntegerParseStatus {
  OK,
  SYNTAX,
  OVERFLOW,
};

IntegerParseStatus parse_integer_text(std::string_view text, int base, std::int64_t& out) {
  if (text.empty()) {
    return IntegerParseStatus::SYNTAX;
  }
  std::size_t index = 0;
  bool negative = false;
  if (text[0] == '+' || text[0] == '-') {
    negative = text[0] == '-';
    index = 1;
  }
  if (index >= text.size()) {
    return IntegerParseStatus::SYNTAX;
  }
  for (std::size_t i = index; i < text.size(); ++i) {
    const int digit = ascii_digit_value(text[i]);
    if (digit < 0 || digit >= base) {
      return IntegerParseStatus::SYNTAX;
    }
  }
  const std::uint64_t limit =
      negative ? (std::uint64_t{1} << 63u) : ((std::uint64_t{1} << 63u) - 1u);
  std::uint64_t magnitude = 0;
  for (std::size_t i = index; i < text.size(); ++i) {
    const std::uint64_t digit = static_cast<std::uint64_t>(ascii_digit_value(text[i]));
    if (magnitude > (limit - digit) / static_cast<std::uint64_t>(base)) {
      return IntegerParseStatus::OVERFLOW;
    }
    magnitude = magnitude * static_cast<std::uint64_t>(base) + digit;
  }
  if (negative) {
    if (magnitude == (std::uint64_t{1} << 63u)) {
      out = std::numeric_limits<std::int64_t>::min();
    } else {
      out = -static_cast<std::int64_t>(magnitude);
    }
  } else {
    out = static_cast<std::int64_t>(magnitude);
  }
  return IntegerParseStatus::OK;
}

Result int_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() < 1 || args.size() > 2) {
    return emit_error(vm, emissions, "int expects one or two arguments", location);
  }
  const Value& input = args[0];
  if (input.is_int()) {
    if (args.size() > 1) {
      return emit_error(vm, emissions, "int base is only valid for char or string", location);
    }
    emissions.push_back(input);
    return Result::normal();
  }
  if (input.is_float()) {
    if (args.size() > 1) {
      return emit_error(vm, emissions, "int base is only valid for char or string", location);
    }
    const double value = input.floating;
    if (!std::isfinite(value)) {
      return emit_error(vm, emissions, "int conversion out of range", location);
    }
    const double truncated = std::trunc(value);
    if (truncated < -9223372036854775808.0 || truncated >= 9223372036854775808.0) {
      return emit_error(vm, emissions, "int conversion out of range", location);
    }
    emissions.push_back(Value::from_int(static_cast<std::int64_t>(truncated), location));
    return Result::normal();
  }
  if (input.is_char()) {
    int base = 10;
    if (!parse_base_argument(vm, args, 1, "int", base, emissions, location)) {
      return Result::interrupt();
    }
    const int digit = char_digit_value(input.character);
    if (digit < 0 || digit >= base) {
      return emit_error(vm, emissions, "int expects a digit character in the given base", location);
    }
    emissions.push_back(Value::from_int(digit, location));
    return Result::normal();
  }
  if (input.is_string()) {
    int base = 10;
    if (!parse_base_argument(vm, args, 1, "int", base, emissions, location)) {
      return Result::interrupt();
    }
    GCRoot input_root(vm.heap, input);
    const std::string_view text =
        input.string == nullptr ? std::string_view() : input.string->view();
    std::int64_t parsed = 0;
    const IntegerParseStatus status = parse_integer_text(text, base, parsed);
    if (status == IntegerParseStatus::SYNTAX) {
      return emit_error(vm, emissions, "int expects a valid integer string", location);
    }
    if (status == IntegerParseStatus::OVERFLOW) {
      return emit_error(vm, emissions, "int conversion out of range", location);
    }
    emissions.push_back(Value::from_int(parsed, location));
    return Result::normal();
  }
  if (input.is_bool()) {
    if (args.size() > 1) {
      return emit_error(vm, emissions, "int base is only valid for char or string", location);
    }
    emissions.push_back(Value::from_int(input.boolean ? 1 : 0, location));
    return Result::normal();
  }
  if (input.is_nil()) {
    if (args.size() > 1) {
      return emit_error(vm, emissions, "int base is only valid for char or string", location);
    }
    emissions.push_back(Value::from_int(0, location));
    return Result::normal();
  }
  if (args.size() > 1) {
    return emit_error(vm, emissions, "int base is only valid for char or string", location);
  }
  return emit_error(vm, emissions, "int expects a number, char, string, bool, or nil", location);
}

bool parse_float_text(std::string_view text, int base, double& out, bool& overflow) {
  overflow = false;
  if (text.empty()) {
    return false;
  }
  std::size_t index = 0;
  bool negative = false;
  if (text[0] == '+' || text[0] == '-') {
    negative = text[0] == '-';
    index = 1;
  }
  if (index >= text.size()) {
    return false;
  }
  const auto digit_in_base = [&](char c) -> int {
    const int digit = ascii_digit_value(c);
    return digit >= 0 && digit < base ? digit : -1;
  };
  const std::size_t digits_start = index;
  std::size_t digit_count = 0;
  while (index < text.size() && digit_in_base(text[index]) >= 0) {
    ++index;
    ++digit_count;
  }
  if (index < text.size() && text[index] == '.') {
    ++index;
    while (index < text.size() && digit_in_base(text[index]) >= 0) {
      ++index;
      ++digit_count;
    }
  }
  if (digit_count == 0) {
    return false;
  }
  if (base == 10 && index < text.size() && (text[index] == 'e' || text[index] == 'E')) {
    ++index;
    if (index < text.size() && (text[index] == '+' || text[index] == '-')) {
      ++index;
    }
    std::size_t exponent_digits = 0;
    while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
      ++index;
      ++exponent_digits;
    }
    if (exponent_digits == 0) {
      return false;
    }
  }
  if (index != text.size()) {
    return false;
  }
  if (base == 10) {
    std::string token(text);
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(token.c_str(), &end);
    if (end != token.c_str() + token.size()) {
      return false;
    }
    if (!std::isfinite(value)) {
      overflow = true;
      return true;
    }
    out = value;
    return true;
  }
  double result = 0.0;
  bool after_dot = false;
  double factor = 1.0;
  for (std::size_t i = digits_start; i < text.size(); ++i) {
    if (text[i] == '.') {
      after_dot = true;
      factor = 1.0 / static_cast<double>(base);
      continue;
    }
    const int digit = digit_in_base(text[i]);
    if (digit < 0) {
      return false;
    }
    if (!after_dot) {
      result = result * static_cast<double>(base) + static_cast<double>(digit);
    } else {
      result += static_cast<double>(digit) * factor;
      factor /= static_cast<double>(base);
    }
  }
  if (negative) {
    result = -result;
  }
  if (!std::isfinite(result)) {
    overflow = true;
    return true;
  }
  out = result;
  return true;
}

Result float_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                      SourceLocation location) {
  if (args.size() < 1 || args.size() > 2) {
    return emit_error(vm, emissions, "float expects one or two arguments", location);
  }
  const Value& input = args[0];
  if (input.is_float()) {
    if (args.size() > 1) {
      return emit_error(vm, emissions, "float base is only valid for string", location);
    }
    emissions.push_back(input);
    return Result::normal();
  }
  if (input.is_int()) {
    if (args.size() > 1) {
      return emit_error(vm, emissions, "float base is only valid for string", location);
    }
    emissions.push_back(Value::from_float(static_cast<double>(input.integer), location));
    return Result::normal();
  }
  if (input.is_nil()) {
    if (args.size() > 1) {
      return emit_error(vm, emissions, "float base is only valid for string", location);
    }
    emissions.push_back(Value::from_float(0.0, location));
    return Result::normal();
  }
  if (input.is_string()) {
    int base = 10;
    if (!parse_base_argument(vm, args, 1, "float", base, emissions, location)) {
      return Result::interrupt();
    }
    GCRoot input_root(vm.heap, input);
    const std::string_view text =
        input.string == nullptr ? std::string_view() : input.string->view();
    double parsed = 0.0;
    bool overflow = false;
    if (!parse_float_text(text, base, parsed, overflow)) {
      return emit_error(vm, emissions, "float expects a valid number string", location);
    }
    if (overflow) {
      return emit_error(vm, emissions, "float conversion out of range", location);
    }
    emissions.push_back(Value::from_float(parsed, location));
    return Result::normal();
  }
  if (args.size() > 1) {
    return emit_error(vm, emissions, "float base is only valid for string", location);
  }
  return emit_error(vm, emissions, "float expects a number, string, or nil", location);
}

Result str_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "str expects one argument", location);
  }
  const Value& input = args[0];
  if (input.is_string()) {
    emissions.push_back(input);
    return Result::normal();
  }
  if (input.is_char()) {
    std::string encoded;
    if (!utf8::encode(input.character, encoded)) {
      return emit_error(vm, emissions, "str expects a valid character", location);
    }
    emissions.push_back(allocate_utf8_string(vm, encoded, location));
    return Result::normal();
  }
  if (array_argument(input)) {
    bool all_chars = true;
    for (const Value& element : input.array->elements()) {
      if (!element.is_char()) {
        all_chars = false;
        break;
      }
    }
    if (all_chars) {
      return emit_from_chars(vm, input.array->elements(), "str", location, emissions);
    }
  }
  GCRoot input_root(vm.heap, input);
  const std::string printed = pretty_value(input, vm.symbols());
  emissions.push_back(allocate_utf8_string(vm, printed, location));
  return Result::normal();
}

Result bool_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "bool expects one argument", location);
  }
  if (args[0].is_bool()) {
    emissions.push_back(args[0]);
    return Result::normal();
  }
  emissions.push_back(Value::from_bool(is_truthy_value(args[0]), location));
  return Result::normal();
}

Result char_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                     SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "char expects one argument", location);
  }
  const Value& input = args[0];
  if (input.is_char()) {
    emissions.push_back(input);
    return Result::normal();
  }
  if (input.is_string()) {
    GCRoot input_root(vm.heap, input);
    const std::string_view text =
        input.string == nullptr ? std::string_view() : input.string->view();
    std::vector<char32_t> codepoints;
    if (!decode_valid_codepoints(text, codepoints)) {
      return emit_error(vm, emissions, "char expects a valid UTF-8 string", location);
    }
    if (codepoints.size() != 1) {
      return emit_error(vm, emissions, "char expects a single-character string", location);
    }
    emissions.push_back(Value::from_char(codepoints.front(), location));
    return Result::normal();
  }
  if (input.is_int()) {
    const std::int64_t value = input.integer;
    if (value < 0 || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
      return emit_error(vm, emissions, "char expects a valid Unicode codepoint", location);
    }
    emissions.push_back(Value::from_char(static_cast<char32_t>(value), location));
    return Result::normal();
  }
  return emit_error(vm, emissions, "char expects a string or integer", location);
}

Result ord_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                    SourceLocation location) {
  if (args.size() != 1) {
    return emit_error(vm, emissions, "ord expects one argument", location);
  }
  if (!args[0].is_char()) {
    return emit_error(vm, emissions, "ord expects a character", location);
  }
  emissions.push_back(Value::from_int(static_cast<std::int64_t>(args[0].character), location));
  return Result::normal();
}

Result closure_conversion_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                   SourceLocation location) {
  if (args.size() != 1 || !args[0].is_closure()) {
    return emit_error(vm, emissions, "closure expects a closure", location);
  }
  emissions.push_back(args[0]);
  return Result::normal();
}

Result object_conversion_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) {
  if (args.size() != 1 || !args[0].is_object() || args[0].object == nullptr) {
    return emit_error(vm, emissions, "object expects an object", location);
  }
  emissions.push_back(args[0]);
  return Result::normal();
}

Result symbol_conversion_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) {
  if (args.size() != 1 || !args[0].is_symbol()) {
    return emit_error(vm, emissions, "symbol expects a symbol", location);
  }
  emissions.push_back(args[0]);
  return Result::normal();
}

Result is_object_function(VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                          SourceLocation location) {
  if (args.size() < 1 || args.size() > 2) {
    return emit_error(vm, emissions, "is_object expects one or two arguments", location);
  }
  if (args.size() == 1) {
    const bool result = args[0].is_object() && args[0].object != nullptr;
    emissions.push_back(Value::from_bool(result, location));
    return Result::normal();
  }
  if (!args[1].is_symbol()) {
    return emit_error(vm, emissions, "is_object expects a symbol constructor", location);
  }
  const SymbolId target = args[1].symbol;
  bool result = false;
  if (vm.array_symbol && target == *vm.array_symbol) {
    result = array_argument(args[0]);
  } else {
    result =
        args[0].is_object() && args[0].object != nullptr && args[0].object->ctor_symbol == target;
  }
  emissions.push_back(Value::from_bool(result, location));
  return Result::normal();
}

template <typename Predicate>
Function make_type_check_function(std::string_view name, Predicate predicate) {
  return make_function(1, 1,
                       [name, predicate](VM& vm, std::span<Value> args,
                                         std::vector<Value>& emissions,
                                         SourceLocation location) -> Result {
                         if (args.size() != 1) {
                           std::string message(name);
                           message.append(" expects one argument");
                           return emit_error(vm, emissions, message, location);
                         }
                         emissions.push_back(Value::from_bool(predicate(args[0]), location));
                         return Result::normal();
                       });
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
  vm.thread_symbol = vm.intern("thread");
  vm.rthread_symbol = vm.intern("rthread");
  vm.it_symbol = vm.intern("it");
  (void)vm.define_function("add", make_arithmetic_function<fixed_string("add")>());
  (void)vm.define_function("sub", make_arithmetic_function<fixed_string("sub")>());
  (void)vm.define_function("mult", make_arithmetic_function<fixed_string("mult")>());
  (void)vm.define_function("div", make_arithmetic_function<fixed_string("div")>());
  (void)vm.define_function("mod", make_function(2, 2, mod_function));
  (void)vm.define_function("abs", make_function(1, 1, abs_function));
  (void)vm.define_function("min", make_function(1, VARIADIC, min_max_function<true>));
  (void)vm.define_function("max", make_function(1, VARIADIC, min_max_function<false>));
  (void)vm.define_function("clamp", make_function(3, 3, clamp_function));
  (void)vm.define_function("floor",
                           make_function(1, 1, round_direction_function<RoundDirection::FLOOR>));
  (void)vm.define_function("ceil",
                           make_function(1, 1, round_direction_function<RoundDirection::CEIL>));
  (void)vm.define_function("trunc",
                           make_function(1, 1, round_direction_function<RoundDirection::TRUNC>));
  (void)vm.define_function("round", make_function(1, 2, round_function));
  (void)vm.define_function("pow", make_function(2, 2, pow_function));
  (void)vm.define_function("sqrt", make_float_unary_function("sqrt", std::sqrt));
  (void)vm.define_function("cbrt", make_float_unary_function("cbrt", std::cbrt));
  (void)vm.define_function("exp", make_float_unary_function("exp", std::exp));
  (void)vm.define_function("log", make_float_unary_function("log", std::log));
  (void)vm.define_function("log10", make_float_unary_function("log10", std::log10));
  (void)vm.define_function("log2", make_float_unary_function("log2", std::log2));
  (void)vm.define_function("sin", make_float_unary_function("sin", std::sin));
  (void)vm.define_function("cos", make_float_unary_function("cos", std::cos));
  (void)vm.define_function("tan", make_float_unary_function("tan", std::tan));
  (void)vm.define_function("atan", make_float_unary_function("atan", std::atan));
  (void)vm.define_function("atan2", make_function(2, 2, atan2_function));
  (void)vm.define_function("sum", make_function(1, 1, sum_prod_function<true>));
  (void)vm.define_function("prod", make_function(1, 1, sum_prod_function<false>));
  const SymbolId when_symbol = vm.intern("when");
  (void)vm.define_function(
      "when",
      make_function(2, 2,
                    [when_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                      return when_function(vm, args, emissions, location, when_symbol);
                    }));
  (void)vm.define_function("truthy", make_function(1, 1, truthy_function));
  (void)vm.define_function("falsy", make_function(1, 1, falsy_function));
  (void)vm.define_function("id", make_function(1, 1, id_function));
  (void)vm.define_function("len", make_function(1, 1, len_function));
  (void)vm.define_function("fn", make_function(1, 1, fn_function));
  (void)vm.define_function(
      "minarg", make_function(1, 1,
                              [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                 SourceLocation location) -> Result {
                                return arity_query_function(vm, args, emissions, location, "minarg",
                                                            0);
                              }));
  (void)vm.define_function(
      "maxarg", make_function(1, 1,
                              [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                 SourceLocation location) -> Result {
                                return arity_query_function(vm, args, emissions, location, "maxarg",
                                                            1);
                              }));
  (void)vm.define_function(
      "arity", make_function(1, 1,
                             [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                SourceLocation location) -> Result {
                               return arity_query_function(vm, args, emissions, location, "arity",
                                                           2);
                             }));
  (void)vm.define_function(
      "flip", make_function(1, 1,
                            [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                               SourceLocation location) -> Result {
                              return make_wrapper_closure(vm, args, emissions, location, "flip",
                                                          ClosureKind::FLIP, 2, 2);
                            }));
  (void)vm.define_function(
      "curry", make_function(1, 1,
                             [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                SourceLocation location) -> Result {
                               return make_wrapper_closure(vm, args, emissions, location, "curry",
                                                           ClosureKind::CURRY, 0, VARIADIC);
                             }));
  (void)vm.define_function(
      "uncurry", make_function(1, 1,
                               [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                                 return make_wrapper_closure(vm, args, emissions, location,
                                                             "uncurry", ClosureKind::UNCURRY, 1, 1);
                               }));
  (void)vm.define_function("trim", make_trim_function("trim", true, true));
  (void)vm.define_function("ltrim", make_trim_function("ltrim", true, false));
  (void)vm.define_function("rtrim", make_trim_function("rtrim", false, true));
  (void)vm.define_function("isspace",
                           make_character_predicate_function("isspace", [](char32_t codepoint) {
                             return unicode::is_white_space(codepoint);
                           }));
  (void)vm.define_function("isupper",
                           make_character_predicate_function("isupper", [](char32_t codepoint) {
                             return unicode::is_upper(codepoint);
                           }));
  (void)vm.define_function("islower",
                           make_character_predicate_function("islower", [](char32_t codepoint) {
                             return unicode::is_lower(codepoint);
                           }));
  (void)vm.define_function("isalpha",
                           make_character_predicate_function("isalpha", [](char32_t codepoint) {
                             return unicode::is_alpha(codepoint);
                           }));
  (void)vm.define_function("isalnum",
                           make_character_predicate_function("isalnum", [](char32_t codepoint) {
                             return unicode::is_alnum(codepoint);
                           }));
  (void)vm.define_function("isascii",
                           make_character_predicate_function(
                               "isascii", [](char32_t codepoint) { return codepoint <= 0x7Fu; }));
  (void)vm.define_function("isdecimal",
                           make_character_predicate_function("isdecimal", [](char32_t codepoint) {
                             return unicode::is_decimal(codepoint);
                           }));
  (void)vm.define_function("isdigit",
                           make_character_predicate_function("isdigit", [](char32_t codepoint) {
                             return unicode::is_digit(codepoint);
                           }));
  (void)vm.define_function("isnumeric",
                           make_character_predicate_function("isnumeric", [](char32_t codepoint) {
                             return unicode::is_numeric(codepoint);
                           }));
  (void)vm.define_function("toupper", make_case_map_function("toupper", [](char32_t codepoint) {
                             return unicode::to_upper(codepoint);
                           }));
  (void)vm.define_function("tolower", make_case_map_function("tolower", [](char32_t codepoint) {
                             return unicode::to_lower(codepoint);
                           }));
  (void)vm.define_function("lines", make_function(1, 1, lines_function));
  (void)vm.define_function("words", make_function(1, 1, words_function));
  (void)vm.define_function("split", make_function(2, 2, split_function));
  const SymbolId split_by_symbol = vm.intern("split_by");
  (void)vm.define_function(
      "split_by",
      make_function(2, 2,
                    [split_by_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                      SourceLocation location) -> Result {
                      return split_by_function(vm, args, emissions, location, split_by_symbol);
                    }));
  (void)vm.define_function("join", make_function(2, 2, join_function));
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
  (void)vm.define_function("chars", make_function(1, 1, chars_function));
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
  (void)vm.define_function("starts_with", make_function(2, 2, starts_ends_function<true>));
  (void)vm.define_function("ends_with", make_function(2, 2, starts_ends_function<false>));
  (void)vm.define_function("repeat", make_function(2, 2, repeat_function));
  (void)vm.define_function("range", make_function(2, 3, range_function));
  (void)vm.define_function("contains", make_function(2, 2, contains_function));
  (void)vm.define_function("search", make_function(2, 2, search_function));
  (void)vm.define_function("int", make_function(1, 2, int_function));
  (void)vm.define_function("float", make_function(1, 2, float_function));
  (void)vm.define_function("str", make_function(1, 1, str_function));
  (void)vm.define_function("bool", make_function(1, 1, bool_function));
  (void)vm.define_function("char", make_function(1, 1, char_function));
  (void)vm.define_function("ord", make_function(1, 1, ord_function));
  (void)vm.define_function("closure", make_function(1, 1, closure_conversion_function));
  (void)vm.define_function("object", make_function(1, 1, object_conversion_function));
  (void)vm.define_function("symbol", make_function(1, 1, symbol_conversion_function));
  (void)vm.define_function("is_nil", make_type_check_function("is_nil", [](const Value& value) {
                             return value.is_nil();
                           }));
  (void)vm.define_function("is_bool", make_type_check_function("is_bool", [](const Value& value) {
                             return value.is_bool();
                           }));
  (void)vm.define_function("is_int", make_type_check_function("is_int", [](const Value& value) {
                             return value.is_int();
                           }));
  (void)vm.define_function("is_float", make_type_check_function("is_float", [](const Value& value) {
                             return value.is_float();
                           }));
  (void)vm.define_function(
      "is_string",
      make_type_check_function("is_string", [](const Value& value) { return value.is_string(); }));
  (void)vm.define_function("is_char", make_type_check_function("is_char", [](const Value& value) {
                             return value.is_char();
                           }));
  (void)vm.define_function(
      "is_symbol",
      make_type_check_function("is_symbol", [](const Value& value) { return value.is_symbol(); }));
  (void)vm.define_function("is_array", make_type_check_function("is_array", [](const Value& value) {
                             return value.is_array() && value.array != nullptr;
                           }));
  (void)vm.define_function("is_closure",
                           make_type_check_function("is_closure", [](const Value& value) {
                             return value.is_closure() && value.closure != nullptr;
                           }));
  (void)vm.define_function("is_object", make_function(1, 2, is_object_function));
  (void)vm.define_function("push", make_function(2, 2, push_function));
  (void)vm.define_function("pop", make_function(1, 1, pop_function));
  (void)vm.define_function("slice", make_function(2, 3, slice_function));
  (void)vm.define_function("concat", make_function(1, VARIADIC, concat_function));
  (void)vm.define_function("append", make_function(1, VARIADIC, append_function));
  (void)vm.define_function(
      "reverse", make_function(1, 1,
                               [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                                 return reverse_function(vm, args, emissions, location, false);
                               }));
  (void)vm.define_function(
      "reversed", make_function(1, 1,
                                [](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                   SourceLocation location) -> Result {
                                  return reverse_function(vm, args, emissions, location, true);
                                }));
  (void)vm.define_function("enumerate", make_function(1, 1, enumerate_function));
  (void)vm.define_function("chunk", make_function(2, 2, chunk_function));
  (void)vm.define_function("flatten", make_function(1, 2, flatten_function));
  (void)vm.define_function("zip", make_function(0, VARIADIC, zip_function));
  const SymbolId each_symbol = vm.intern("each");
  (void)vm.define_function(
      "each",
      make_function(2, 2,
                    [each_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                      return map_function(vm, args, emissions, location, true, each_symbol, "each");
                    }));
  const SymbolId map_symbol = vm.intern("map");
  (void)vm.define_function(
      "map",
      make_function(2, 2,
                    [map_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                 SourceLocation location) -> Result {
                      return map_function(vm, args, emissions, location, false, map_symbol, "map");
                    }));
  const SymbolId filter_symbol = vm.intern("filter");
  (void)vm.define_function(
      "filter",
      make_function(2, 2,
                    [filter_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                    SourceLocation location) -> Result {
                      return filter_function(vm, args, emissions, location, filter_symbol);
                    }));
  const SymbolId fold_symbol = vm.intern("fold");
  (void)vm.define_function(
      "fold",
      make_function(2, 3,
                    [fold_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                      return fold_function(vm, args, emissions, location, fold_symbol);
                    }));
  const SymbolId forall_symbol = vm.intern("forall");
  (void)vm.define_function(
      "forall",
      make_function(2, 2,
                    [forall_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                    SourceLocation location) -> Result {
                      return quantification_function(vm, args, emissions, location, forall_symbol,
                                                     true);
                    }));
  const SymbolId exists_symbol = vm.intern("exists");
  (void)vm.define_function(
      "exists",
      make_function(2, 2,
                    [exists_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                    SourceLocation location) -> Result {
                      return quantification_function(vm, args, emissions, location, exists_symbol,
                                                     false);
                    }));
  const SymbolId find_symbol = vm.intern("find");
  (void)vm.define_function(
      "find",
      make_function(2, 2,
                    [find_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                  SourceLocation location) -> Result {
                      return find_function(vm, args, emissions, location, find_symbol);
                    }));
  const SymbolId sort_symbol = vm.intern("sort");
  (void)vm.define_function(
      "sort", make_function(
                  1, 2,
                  [sort_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                SourceLocation location) -> Result {
                    return sort_function(vm, args, emissions, location, true, sort_symbol, "sort");
                  }));
  const SymbolId sorted_symbol = vm.intern("sorted");
  (void)vm.define_function(
      "sorted",
      make_function(1, 2,
                    [sorted_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                    SourceLocation location) -> Result {
                      return sort_function(vm, args, emissions, location, false, sorted_symbol,
                                           "sorted");
                    }));
  const SymbolId dedup_symbol = vm.intern("dedup");
  (void)vm.define_function(
      "dedup",
      make_function(1, 2,
                    [dedup_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                   SourceLocation location) -> Result {
                      return dedup_function(vm, args, emissions, location, true, dedup_symbol,
                                            "dedup");
                    }));
  const SymbolId uniques_symbol = vm.intern("uniques");
  (void)vm.define_function(
      "uniques",
      make_function(1, 2,
                    [uniques_symbol](VM& vm, std::span<Value> args, std::vector<Value>& emissions,
                                     SourceLocation location) -> Result {
                      return dedup_function(vm, args, emissions, location, false, uniques_symbol,
                                            "uniques");
                    }));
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
