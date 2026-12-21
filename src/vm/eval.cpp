#include <hazar/vm/eval.hpp>

#include <hazar/vm.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hazar {
namespace vm {
namespace eval {
namespace {

struct Evaluation {
  std::vector<Value> values;
  std::vector<Value> diagnostics;
  bool interrupted = false;
  Value error = Value::nil();
};

bool is_symbol(const Value& value, const std::optional<SymbolId>& symbol) {
  if (!symbol || !value.is_object() || value.object == nullptr) {
    return false;
  }
  return value.object->ctor_symbol == *symbol;
}

bool is_diagnostic(const VM& vm, const Value& value) {
  return is_symbol(value, vm.warn_symbol) || is_symbol(value, vm.error_symbol);
}

Value make_diagnostic(VM& vm, std::optional<SymbolId> symbol, std::string_view message,
                      SourceLocation location) {
  if (!symbol) {
    return Value::nil(location);
  }
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const std::array<Value, 1> fields{message_value};
  return vm.make_object(*symbol, fields, location);
}

void split_emissions(VM& vm, const std::vector<Value>& emissions, std::vector<Value>& values,
                     std::vector<Value>& diagnostics) {
  std::size_t split = emissions.size();
  while (split > 0 && is_diagnostic(vm, emissions[split - 1])) {
    --split;
  }
  values.assign(emissions.begin(), emissions.begin() + static_cast<std::ptrdiff_t>(split));
  diagnostics.assign(emissions.begin() + static_cast<std::ptrdiff_t>(split), emissions.end());
}

Value extract_error(VM& vm, const std::vector<Value>& emissions, SourceLocation location) {
  for (const Value& emission : emissions) {
    if (is_symbol(emission, vm.error_symbol)) {
      return emission;
    }
  }
  if (!emissions.empty()) {
    return emissions.front();
  }
  return make_diagnostic(vm, vm.error_symbol, "evaluation failed", location);
}

Evaluation evaluate_node(VM& vm, const Value& value) {
  if (!value.is_object() || value.object == nullptr) {
    Evaluation result;
    result.values.push_back(value);
    return result;
  }
  const SymbolId symbol = value.object->ctor_symbol;
  std::vector<Value> args;
  std::vector<Value> field_diagnostics;
  std::optional<Value> first_error;
  for (const Value& field : value.object->fields()) {
    Evaluation child = evaluate_node(vm, field);
    if (child.interrupted) {
      if (!first_error) {
        first_error = child.error;
      }
      args.push_back(Value::nil(field.source));
      continue;
    }
    field_diagnostics.insert(field_diagnostics.end(), child.diagnostics.begin(),
                             child.diagnostics.end());
    if (!child.values.empty()) {
      args.push_back(child.values.front());
    } else {
      args.push_back(Value::nil(field.source));
    }
  }
  const bool is_let = vm.let_symbol && symbol == *vm.let_symbol;
  if (first_error && !is_let) {
    Evaluation result;
    result.interrupted = true;
    result.error = *first_error;
    return result;
  }
  if (const auto function = vm.functions.find(symbol); function != vm.functions.end()) {
    const Function& callee = function->second;
    std::vector<Value> adjusted = args;
    std::vector<Value> arity_diagnostics;
    if (adjusted.size() < callee.lower) {
      while (adjusted.size() < callee.lower) {
        adjusted.push_back(Value::nil(value.source));
      }
      arity_diagnostics.push_back(
          make_diagnostic(vm, vm.warn_symbol, "not enough arguments", value.source));
    }
    if (callee.upper != VARIADIC && adjusted.size() > callee.upper) {
      adjusted.resize(callee.upper);
      arity_diagnostics.push_back(
          make_diagnostic(vm, vm.warn_symbol, "too many arguments", value.source));
    }
    std::vector<Value> function_emissions;
    const bool interrupted = callee.invoke(vm, adjusted, function_emissions, value.source);
    if (interrupted) {
      Evaluation result;
      result.interrupted = true;
      result.error = extract_error(vm, function_emissions, value.source);
      return result;
    }
    Evaluation result;
    std::vector<Value> function_values;
    std::vector<Value> function_diagnostics;
    split_emissions(vm, function_emissions, function_values, function_diagnostics);
    result.values = std::move(function_values);
    result.diagnostics = std::move(field_diagnostics);
    result.diagnostics.insert(result.diagnostics.end(), arity_diagnostics.begin(),
                              arity_diagnostics.end());
    result.diagnostics.insert(result.diagnostics.end(), function_diagnostics.begin(),
                              function_diagnostics.end());
    if (is_let && first_error) {
      result.diagnostics.push_back(*first_error);
    }
    return result;
  }
  if (vm.ctors.contains(symbol)) {
    Evaluation result;
    result.values.push_back(vm.make_object(symbol, args, value.source));
    result.diagnostics = std::move(field_diagnostics);
    return result;
  }
  std::string message = "unknown name: ";
  message.append(vm.symbol_name(symbol));
  Evaluation result;
  result.interrupted = true;
  result.error = make_diagnostic(vm, vm.error_symbol, message, value.source);
  return result;
}

}

bool evaluate_value(VM& vm, const Value& value, std::vector<Value>& emissions) {
  Evaluation result = evaluate_node(vm, value);
  if (result.interrupted) {
    emissions.push_back(result.error);
    return true;
  }
  emissions.insert(emissions.end(), result.values.begin(), result.values.end());
  emissions.insert(emissions.end(), result.diagnostics.begin(), result.diagnostics.end());
  return false;
}

bool evaluate(VM& vm, std::span<const Value> ast, std::vector<Value>& emissions) {
  bool interrupted = false;
  for (const Value& value : ast) {
    interrupted = evaluate_value(vm, value, emissions) || interrupted;
  }
  return interrupted;
}

}
}
}
