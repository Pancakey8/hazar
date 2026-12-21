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

Value make_diagnostic(VM& vm, std::optional<SymbolId> symbol, std::string_view message,
                      SourceLocation location) {
  if (!symbol) {
    return Value::nil(location);
  }
  const Value message_value = Value::from_string(vm.heap.allocate_string(message), location);
  const std::array<Value, 1> fields{message_value};
  return vm.make_object(*symbol, fields, location);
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

void adjust_arity(VM& vm, const Function& callee, std::vector<Value>& args,
                  std::vector<Value>& diagnostics, SourceLocation location) {
  if (args.size() < callee.lower) {
    while (args.size() < callee.lower) {
      args.push_back(Value::nil(location));
    }
    diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, "not enough arguments", location));
  }
  if (callee.upper != VARIADIC && args.size() > callee.upper) {
    args.resize(callee.upper);
    diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, "too many arguments", location));
  }
}

Evaluation evaluate_node(VM& vm, const Value& value) {
  if (!value.is_object() || value.object == nullptr) {
    Evaluation result;
    result.values.push_back(value);
    return result;
  }
  const SymbolId symbol = value.object->ctor_symbol;
  const auto macro = vm.functions.find(symbol);
  if (macro != vm.functions.end() && macro->second.is_macro) {
    const Function& callee = macro->second;
    const std::span<Value> fields = value.object->fields();
    std::vector<Value> adjusted(fields.begin(), fields.end());
    std::vector<Value> arity_diagnostics;
    adjust_arity(vm, callee, adjusted, arity_diagnostics, value.source);
    std::vector<Value> macro_emissions;
    if (callee.invoke(vm, adjusted, macro_emissions, value.source)) {
      Evaluation result;
      result.interrupted = true;
      result.error = extract_error(vm, macro_emissions, value.source);
      return result;
    }
    std::vector<Value> macro_values;
    std::vector<Value> macro_diagnostics;
    split_emissions(vm, macro_emissions, macro_values, macro_diagnostics);
    Evaluation result;
    result.diagnostics = std::move(arity_diagnostics);
    for (const Value& macro_value : macro_values) {
      Evaluation expanded = evaluate_node(vm, macro_value);
      if (expanded.interrupted) {
        return expanded;
      }
      result.values.insert(result.values.end(), expanded.values.begin(), expanded.values.end());
      result.diagnostics.insert(result.diagnostics.end(), expanded.diagnostics.begin(),
                                expanded.diagnostics.end());
    }
    result.diagnostics.insert(result.diagnostics.end(), macro_diagnostics.begin(),
                              macro_diagnostics.end());
    return result;
  }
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
  const auto function = vm.functions.find(symbol);
  if (function != vm.functions.end()) {
    const Function& callee = function->second;
    std::vector<Value> adjusted = args;
    std::vector<Value> arity_diagnostics;
    adjust_arity(vm, callee, adjusted, arity_diagnostics, value.source);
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

bool is_diagnostic(const VM& vm, const Value& value) {
  return is_symbol(value, vm.warn_symbol) || is_symbol(value, vm.error_symbol);
}

void split_emissions(const VM& vm, const std::vector<Value>& emissions, std::vector<Value>& values,
                     std::vector<Value>& diagnostics) {
  std::size_t split = emissions.size();
  while (split > 0 && is_diagnostic(vm, emissions[split - 1])) {
    --split;
  }
  values.assign(emissions.begin(), emissions.begin() + static_cast<std::ptrdiff_t>(split));
  diagnostics.assign(emissions.begin() + static_cast<std::ptrdiff_t>(split), emissions.end());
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
