#include <hazar/vm/eval.hpp>

#include <hazar/vm.hpp>

#include <algorithm>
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

Evaluation evaluate_node(VM& vm, const Value& value);

bool is_ctor(const Value& value, const std::optional<SymbolId>& symbol) {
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
    if (is_ctor(emission, vm.error_symbol)) {
      return emission;
    }
  }
  if (!emissions.empty()) {
    return emissions.front();
  }
  return make_diagnostic(vm, vm.error_symbol, "evaluation failed", location);
}

Evaluation make_error(VM& vm, std::string_view message, SourceLocation location) {
  Evaluation result;
  result.interrupted = true;
  result.error = make_diagnostic(vm, vm.error_symbol, message, location);
  return result;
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

struct TouchScan {
  VM& vm;
  std::vector<std::vector<SymbolId>> scopes;
  std::vector<SymbolId> captures;
  std::size_t frame_index = 0;

  explicit TouchScan(VM& vm)
      : vm(vm), frame_index(vm.call_stack.empty() ? 0 : vm.call_stack.size() - 1) {}

  static bool contains(const std::vector<SymbolId>& scope, SymbolId symbol) {
    return std::find(scope.begin(), scope.end(), symbol) != scope.end();
  }

  void note_reference(SymbolId symbol, std::size_t depth) {
    for (std::size_t scope = 0; scope <= depth && scope < scopes.size(); ++scope) {
      if (contains(scopes[scope], symbol)) {
        return;
      }
    }
    if (std::find(captures.begin(), captures.end(), symbol) == captures.end()) {
      captures.push_back(symbol);
    }
  }

  void scan(const Value& value, std::size_t depth) {
    if (value.is_symbol()) {
      note_reference(value.symbol, depth);
      return;
    }
    if (!value.is_object() || value.object == nullptr) {
      return;
    }
    const SymbolId symbol = value.object->ctor_symbol;
    const std::span<Value> fields = value.object->fields();
    if (vm.let_symbol && symbol == *vm.let_symbol && fields.size() == 2) {
      scan(fields[1], depth);
      if (fields[0].is_symbol()) {
        scopes[depth].push_back(fields[0].symbol);
      }
      return;
    }
    if (vm.block_symbol && symbol == *vm.block_symbol) {
      scopes.emplace_back();
      for (const Value& field : fields) {
        scan(field, depth + 1);
      }
      scopes.pop_back();
      return;
    }
    for (const Value& field : fields) {
      scan(field, depth);
    }
  }

  Upvalue* resolve(SymbolId symbol) {
    for (std::size_t f = frame_index + 1; f > 0; --f) {
      if (Value* found = vm.find_binding_in_frame(f - 1, symbol)) {
        return vm.capture_upvalue(found, symbol);
      }
    }
    const auto global = vm.variables.find(symbol);
    if (global != vm.variables.end()) {
      return vm.capture_closed(symbol, global->second);
    }
    return vm.capture_closed(symbol, Value::nil(), false);
  }

  Value touch(const Value& block) {
    scopes.emplace_back();
    for (const Value& field : block.object->fields()) {
      scan(field, 0);
    }
    scopes.pop_back();
    Closure* closure = vm.heap.allocate_closure(static_cast<std::uint32_t>(captures.size()),
                                                block.object->fields());
    std::span<Upvalue*> slots = closure->captures();
    for (std::size_t i = 0; i < captures.size(); ++i) {
      slots[i] = resolve(captures[i]);
    }
    return Value::from_closure(closure, block.source);
  }
};

Evaluation evaluate_symbol(VM& vm, const Value& value) {
  Evaluation result;
  if (const auto bound = vm.lookup_binding(value.symbol)) {
    result.values.push_back(*bound);
    return result;
  }
  result.values.push_back(Value::nil(value.source));
  result.diagnostics.push_back(
      make_diagnostic(vm, vm.warn_symbol, "unresolved variable", value.source));
  return result;
}

Evaluation evaluate_let(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 2) {
    return make_error(vm, "let expects two arguments", node.source);
  }
  if (!fields[0].is_symbol()) {
    return make_error(vm, "let expects a symbol name", node.source);
  }
  Evaluation rhs = evaluate_node(vm, fields[1]);
  Value bound = Value::nil(fields[1].source);
  if (!rhs.interrupted && !rhs.values.empty()) {
    bound = rhs.values.front();
  }
  if (!vm.declare_binding(fields[0].symbol, bound)) {
    return make_error(vm, "variable already defined", node.source);
  }
  Evaluation result;
  result.values.push_back(bound);
  result.diagnostics = std::move(rhs.diagnostics);
  if (rhs.interrupted) {
    result.diagnostics.push_back(rhs.error);
  }
  return result;
}

Evaluation evaluate_block(VM& vm, const Value& node) {
  TouchScan scan(vm);
  Evaluation result;
  result.values.push_back(scan.touch(node));
  return result;
}

Evaluation evaluate_node(VM& vm, const Value& value) {
  if (value.is_symbol()) {
    return evaluate_symbol(vm, value);
  }
  if (value.is_closure() || !value.is_object() || value.object == nullptr) {
    Evaluation result;
    result.values.push_back(value);
    return result;
  }
  const SymbolId symbol = value.object->ctor_symbol;
  if (vm.let_symbol && symbol == *vm.let_symbol) {
    return evaluate_let(vm, value);
  }
  if (vm.block_symbol && symbol == *vm.block_symbol) {
    return evaluate_block(vm, value);
  }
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
      args.push_back(child.values.back());
    } else {
      args.push_back(Value::nil(field.source));
    }
  }
  if (first_error) {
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
  return make_error(vm, message, value.source);
}

}

bool is_diagnostic(const VM& vm, const Value& value) {
  return is_ctor(value, vm.warn_symbol) || is_ctor(value, vm.error_symbol);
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

bool invoke_closure(VM& vm, Closure* closure, std::vector<Value>& emissions,
                    SourceLocation location) {
  (void)location;
  vm.push_frame(closure->capture_count);
  for (Upvalue* upvalue : closure->captures()) {
    if (upvalue->resolved) {
      vm.push_binding(upvalue->symbol, upvalue->value());
    }
  }
  std::vector<Value> last_values;
  std::vector<Value> diagnostics;
  for (const Value& text_value : closure->text()) {
    std::vector<Value> result;
    if (evaluate_value(vm, text_value, result)) {
      vm.pop_frame();
      emissions = std::move(result);
      return true;
    }
    std::vector<Value> text_values;
    std::vector<Value> text_diagnostics;
    split_emissions(vm, result, text_values, text_diagnostics);
    last_values = std::move(text_values);
    diagnostics.insert(diagnostics.end(), text_diagnostics.begin(), text_diagnostics.end());
  }
  vm.pop_frame();
  emissions.insert(emissions.end(), last_values.begin(), last_values.end());
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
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
