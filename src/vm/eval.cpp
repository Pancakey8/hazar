#include <hazar/vm/eval.hpp>

#include <hazar/utf8.hpp>
#include <hazar/vm.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <limits>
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
  Result status = Result::normal();
  Value error = Value::nil();
};

struct MacroEvaluationGuard {
  VM& vm;
  explicit MacroEvaluationGuard(VM& vm_ref) : vm(vm_ref) { ++vm.macro_depth; }
  ~MacroEvaluationGuard() { --vm.macro_depth; }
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
  result.status = Result::interrupt();
  result.error = make_diagnostic(vm, vm.error_symbol, message, location);
  return result;
}

bool extract_ast_sequence(const VM& vm, const Value& value, std::span<const Value>& out) {
  if (value.is_array() && value.array != nullptr) {
    out = value.array->elements();
    return true;
  }
  if (value.is_object() && value.object != nullptr && vm.array_symbol &&
      value.object->ctor_symbol == *vm.array_symbol) {
    out = value.object->fields();
    return true;
  }
  return false;
}

bool is_primitive_type_name(std::string_view name) {
  return name == "int" || name == "float" || name == "string" || name == "nil" || name == "bool" ||
         name == "symbol" || name == "object" || name == "closure" || name == "array" ||
         name == "char";
}

bool known_type_hint(const VM& vm, SymbolId hint, SymbolId declaring) {
  return is_primitive_type_name(vm.symbol_name(hint)) || vm.ctors.contains(hint) ||
         hint == declaring;
}

bool value_matches_type(const VM& vm, SymbolId hint, const Value& value) {
  const std::string_view name = vm.symbol_name(hint);
  if (name == "int") {
    return value.is_int();
  }
  if (name == "float") {
    return value.is_float();
  }
  if (name == "string") {
    return value.is_string();
  }
  if (name == "nil") {
    return value.is_nil();
  }
  if (name == "bool") {
    return value.is_bool();
  }
  if (name == "symbol") {
    return value.is_symbol();
  }
  if (name == "object") {
    return value.is_object() && value.object != nullptr;
  }
  if (name == "closure") {
    return value.is_closure() && value.closure != nullptr;
  }
  if (name == "array") {
    return value.is_array() && value.array != nullptr;
  }
  if (name == "char") {
    return value.is_char();
  }
  if (vm.ctors.contains(hint)) {
    return value.is_object() && value.object != nullptr && value.object->ctor_symbol == hint;
  }
  return false;
}

void adjust_constructor_arity(VM& vm, const CtorInfo& info, std::vector<Value>& args,
                              std::vector<Value>& diagnostics, SourceLocation location) {
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  if (args.size() < info.lower) {
    while (args.size() < info.lower) {
      args.push_back(Value::nil(location));
    }
    diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, "not enough arguments", location));
  }
  if (info.upper != VARIADIC && args.size() > info.upper) {
    args.resize(info.upper);
    diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, "too many arguments", location));
  }
}

void adjust_arity(VM& vm, const Function& callee, std::vector<Value>& args,
                  std::vector<Value>& diagnostics, SourceLocation location) {
  GCRoot diagnostics_root(vm.heap, &diagnostics);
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
  std::vector<std::vector<SymbolId>> work_scopes;
  std::vector<SymbolId> captures;
  std::vector<WorkCapture> works;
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

  bool has_work(SymbolId symbol) const {
    for (const WorkCapture& capture : works) {
      if (capture.symbol == symbol) {
        return true;
      }
    }
    return false;
  }

  bool local_label(SymbolId symbol) const {
    for (auto it = work_scopes.rbegin(); it != work_scopes.rend(); ++it) {
      if (contains(*it, symbol)) {
        return true;
      }
    }
    return false;
  }

  static void collect_binders(const VM& vm, const Value& pattern, std::vector<SymbolId>& out) {
    if (pattern.is_symbol()) {
      out.push_back(pattern.symbol);
      return;
    }
    if (!pattern.is_object() || pattern.object == nullptr) {
      return;
    }
    if (vm.any_symbol && pattern.object->ctor_symbol == *vm.any_symbol) {
      const std::span<Value> fields = pattern.object->fields();
      if (fields.size() == 1 && fields[0].is_symbol()) {
        out.push_back(fields[0].symbol);
      }
      return;
    }
    for (const Value& field : pattern.object->fields()) {
      collect_binders(vm, field, out);
    }
  }

  void record_work(WorkCapture capture) {
    if (!has_work(capture.symbol)) {
      works.push_back(capture);
    }
  }

  void note_work(SymbolId symbol) {
    if (has_work(symbol)) {
      return;
    }
    if (local_label(symbol)) {
      record_work(WorkCapture{symbol, 0, WorkCaptureKind::LOCAL});
      return;
    }
    if (const auto inherited = vm.find_work_capture(symbol)) {
      if (inherited->capture.kind == WorkCaptureKind::OUTER) {
        record_work(inherited->capture);
        return;
      }
      if (inherited->capture.kind == WorkCaptureKind::LOCAL) {
        if (const auto work = vm.find_work_newer_than(symbol, inherited->frame_work_id)) {
          record_work(WorkCapture{symbol, work->generation, WorkCaptureKind::OUTER});
        } else {
          record_work(WorkCapture{symbol, 0, WorkCaptureKind::UNRESOLVED});
        }
        return;
      }
      record_work(WorkCapture{symbol, 0, WorkCaptureKind::UNRESOLVED});
      return;
    }
    if (const auto work = vm.find_work(symbol)) {
      record_work(WorkCapture{symbol, work->generation, WorkCaptureKind::OUTER});
      return;
    }
    record_work(WorkCapture{symbol, 0, WorkCaptureKind::UNRESOLVED});
  }

  void scan(const Value& value, std::size_t depth, bool capture_work) {
    if (value.is_symbol()) {
      note_reference(value.symbol, depth);
      return;
    }
    if (!value.is_object() || value.object == nullptr) {
      return;
    }
    const SymbolId symbol = value.object->ctor_symbol;
    const std::span<Value> fields = value.object->fields();
    if (vm.let_symbol && symbol == *vm.let_symbol && fields.size() >= 2) {
      scan(fields.back(), depth, capture_work);
      for (std::size_t i = 0; i + 1 < fields.size(); ++i) {
        if (fields[i].is_symbol()) {
          scopes[depth].push_back(fields[i].symbol);
        }
      }
      return;
    }
    if (vm.block_symbol && symbol == *vm.block_symbol) {
      scopes.emplace_back();
      for (const Value& field : fields) {
        scan(field, depth + 1, capture_work);
      }
      scopes.pop_back();
      return;
    }
    if (vm.argblock_symbol && symbol == *vm.argblock_symbol) {
      if (fields.size() < 4) {
        return;
      }
      std::vector<SymbolId> locals;
      std::function<void(const Value&)> collect = [&](const Value& value) {
        if (value.is_symbol()) {
          locals.push_back(value.symbol);
          return;
        }
        if (value.is_array() && value.array != nullptr) {
          for (const Value& element : value.array->elements()) {
            if (element.is_symbol()) {
              locals.push_back(element.symbol);
            }
          }
          return;
        }
        if (value.is_object() && value.object != nullptr && vm.array_symbol &&
            value.object->ctor_symbol == *vm.array_symbol) {
          for (const Value& field : value.object->fields()) {
            if (field.is_symbol()) {
              locals.push_back(field.symbol);
            }
          }
          return;
        }
        if (value.is_object() && value.object != nullptr) {
          const std::span<const Value> nested = value.object->fields();
          if (nested.size() == 1) {
            collect(nested[0]);
          }
        }
      };
      collect(fields[0]);
      collect(fields[1]);
      collect(fields[2]);
      scopes.emplace_back(std::move(locals));
      scan(fields[3], depth + 1, capture_work);
      scopes.pop_back();
      return;
    }
    if (vm.quote_symbol && symbol == *vm.quote_symbol) {
      for (const Value& field : fields) {
        scan_quoted(field, depth, capture_work);
      }
      return;
    }
    if (vm.unquote_symbol && symbol == *vm.unquote_symbol) {
      for (const Value& field : fields) {
        scan(field, depth, capture_work);
      }
      return;
    }
    if (vm.match_symbol && symbol == *vm.match_symbol) {
      if (fields.empty()) {
        return;
      }
      scan(fields[0], depth, capture_work);
      for (std::size_t i = 1; i + 1 < fields.size(); i += 2) {
        scopes.emplace_back();
        collect_binders(vm, fields[i], scopes.back());
        scan(fields[i + 1], depth + 1, capture_work);
        scopes.pop_back();
      }
      return;
    }
    if (vm.label_symbol && symbol == *vm.label_symbol) {
      if (!fields.empty() && fields[0].is_symbol()) {
        work_scopes.emplace_back();
        work_scopes.back().push_back(fields[0].symbol);
        for (std::size_t i = 1; i < fields.size(); ++i) {
          scan(fields[i], depth, capture_work);
        }
        work_scopes.pop_back();
        return;
      }
    }
    if (vm.thread_symbol && symbol == *vm.thread_symbol) {
      if (fields.empty()) {
        return;
      }
      scan(fields[0], depth, capture_work);
      if (vm.it_symbol) {
        for (std::size_t i = 1; i < fields.size(); ++i) {
          scopes.emplace_back();
          scopes.back().push_back(*vm.it_symbol);
          scan(fields[i], depth + 1, capture_work);
          scopes.pop_back();
        }
      }
      return;
    }
    if (vm.rthread_symbol && symbol == *vm.rthread_symbol) {
      if (fields.empty()) {
        return;
      }
      if (vm.it_symbol && fields.size() > 1) {
        for (std::size_t i = 0; i + 1 < fields.size(); ++i) {
          scopes.emplace_back();
          scopes.back().push_back(*vm.it_symbol);
          scan(fields[i], depth + 1, capture_work);
          scopes.pop_back();
        }
      }
      scan(fields.back(), depth, capture_work);
      return;
    }
    if ((vm.defun_symbol && symbol == *vm.defun_symbol) ||
        (vm.defmacro_symbol && symbol == *vm.defmacro_symbol)) {
      return;
    }
    if (vm.exit_symbol && symbol == *vm.exit_symbol) {
      if (capture_work && fields.size() == 1 && fields[0].is_symbol()) {
        note_work(fields[0].symbol);
      }
      return;
    }
    for (const Value& field : fields) {
      scan(field, depth, capture_work);
    }
  }

  void scan_quoted(const Value& value, std::size_t depth, bool capture_work) {
    if (value.is_symbol()) {
      return;
    }
    if (value.is_array() && value.array != nullptr) {
      for (const Value& element : value.array->elements()) {
        scan_quoted(element, depth, capture_work);
      }
      return;
    }
    if (!value.is_object() || value.object == nullptr) {
      return;
    }
    const SymbolId symbol = value.object->ctor_symbol;
    if (vm.quote_symbol && symbol == *vm.quote_symbol) {
      return;
    }
    if (vm.unquote_symbol && symbol == *vm.unquote_symbol) {
      for (const Value& field : value.object->fields()) {
        scan(field, depth, capture_work);
      }
      return;
    }
    for (const Value& field : value.object->fields()) {
      scan_quoted(field, depth, capture_work);
    }
  }

  Upvalue* resolve(SymbolId symbol) {
    for (std::size_t f = frame_index + 1; f > 0; --f) {
      if (Binding* found = vm.find_binding_in_frame(f - 1, symbol)) {
        if (found->upvalue != nullptr) {
          return found->upvalue;
        }
        return vm.capture_upvalue(&found->value, symbol);
      }
    }
    const auto global = vm.variables.find(symbol);
    if (global != vm.variables.end()) {
      return vm.capture_closed(symbol, global->second);
    }
    return vm.capture_closed(symbol, Value::nil(), false);
  }

  Value touch(const Value& block, std::span<const SymbolId> locals, std::uint32_t lower = 0,
              std::uint32_t upper = 0, std::span<const SymbolId> parameters = {},
              RestKind rest_kind = RestKind::NONE, SymbolId rest_symbol = 0) {
    scopes.emplace_back(locals.begin(), locals.end());
    for (const Value& field : block.object->fields()) {
      scan(field, 0, true);
    }
    scopes.pop_back();
    Closure* closure = vm.heap.allocate_closure(
        static_cast<std::uint32_t>(captures.size()), static_cast<std::uint32_t>(works.size()),
        block.object->fields(), lower, upper, parameters, rest_kind, rest_symbol);
    std::span<Upvalue*> slots = closure->captures();
    for (std::size_t i = 0; i < captures.size(); ++i) {
      slots[i] = resolve(captures[i]);
    }
    std::span<WorkCapture> work_slots = closure->works();
    for (std::size_t i = 0; i < works.size(); ++i) {
      work_slots[i] = works[i];
    }
    return Value::from_closure(closure, block.source);
  }
};

bool is_splice_node(const VM& vm, const Value& value) {
  return vm.splice_symbol && value.is_object() && value.object != nullptr &&
         value.object->ctor_symbol == *vm.splice_symbol;
}

void append_splice_expansion(const Value& value, std::vector<Value>& out) {
  if (value.is_array() && value.array != nullptr) {
    for (const Value& element : value.array->elements()) {
      out.push_back(element);
    }
    return;
  }
  if (value.is_object() && value.object != nullptr) {
    for (const Value& field : value.object->fields()) {
      out.push_back(field);
    }
    return;
  }
  out.push_back(value);
}

Evaluation evaluate_splice_operand(VM& vm, const Value& node) {
  if (!node.is_object() || node.object == nullptr) {
    return make_error(vm, "splice expects one argument", node.source);
  }
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 1) {
    return make_error(vm, "splice expects one argument", node.source);
  }
  Evaluation child = evaluate_node(vm, fields[0]);
  if (!child.status.is_normal()) {
    return child;
  }
  Evaluation result;
  result.diagnostics = std::move(child.diagnostics);
  if (child.values.size() == 1 &&
      ((child.values[0].is_array() && child.values[0].array != nullptr) ||
       (child.values[0].is_object() && child.values[0].object != nullptr))) {
    append_splice_expansion(child.values[0], result.values);
  } else {
    result.values = std::move(child.values);
  }
  return result;
}

Evaluation evaluate_splice(VM& vm, const Value& node) { return evaluate_splice_operand(vm, node); }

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
  if (fields.size() < 2) {
    return make_error(vm, "let expects at least two arguments", node.source);
  }
  const std::size_t name_count = fields.size() - 1;
  for (std::size_t i = 0; i < name_count; ++i) {
    if (!fields[i].is_symbol()) {
      return make_error(vm, "let expects a symbol name", node.source);
    }
    for (std::size_t j = 0; j < i; ++j) {
      if (fields[j].symbol == fields[i].symbol) {
        return make_error(vm, "duplicate variable name in let", node.source);
      }
    }
    if (!vm.can_declare_binding(fields[i].symbol)) {
      return make_error(vm, "variable already defined", node.source);
    }
  }
  Evaluation rhs = evaluate_node(vm, fields.back());
  if (rhs.status.is_exit()) {
    return rhs;
  }
  Evaluation result;
  result.values.reserve(name_count);
  for (std::size_t i = 0; i < name_count; ++i) {
    Value bound = Value::nil(fields[i].source);
    if (!rhs.status.is_interrupt() && i < rhs.values.size()) {
      bound = rhs.values[i];
    }
    if (!vm.declare_binding(fields[i].symbol, bound)) {
      return make_error(vm, "variable already defined", node.source);
    }
    result.values.push_back(bound);
  }
  result.diagnostics = std::move(rhs.diagnostics);
  if (rhs.status.is_interrupt()) {
    result.diagnostics.push_back(rhs.error);
  }
  return result;
}

Evaluation evaluate_type(VM& vm, const Value& node) {
  if (vm.call_stack.size() != 1 || vm.macro_depth != 0) {
    return make_error(vm, "type: definitions must be top level", node.source);
  }
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 4) {
    return make_error(vm, "type expects four arguments", node.source);
  }
  if (!fields[0].is_symbol()) {
    return make_error(vm, "type expects a symbol name", node.source);
  }
  const SymbolId name = fields[0].symbol;
  if (vm.is_special_operator(name)) {
    std::string message = "cannot define constructor over special operator: ";
    message.append(vm.symbol_name(name));
    return make_error(vm, message, node.source);
  }
  if (vm.functions.contains(name) || vm.lookup_function(name) != nullptr) {
    std::string message = "constructor name is already a function: ";
    message.append(vm.symbol_name(name));
    return make_error(vm, message, node.source);
  }
  if (vm.ctors.contains(name)) {
    std::string message = "constructor already defined: ";
    message.append(vm.symbol_name(name));
    return make_error(vm, message, node.source);
  }
  std::span<const Value> required_descriptors;
  std::span<const Value> optional_descriptors;
  if (!extract_ast_sequence(vm, fields[1], required_descriptors)) {
    return make_error(vm, "type expects an array of required fields", node.source);
  }
  if (!extract_ast_sequence(vm, fields[2], optional_descriptors)) {
    return make_error(vm, "type expects an array of optional fields", node.source);
  }
  bool has_rest = false;
  std::optional<SymbolId> rest_name;
  if (fields[3].is_nil()) {
    has_rest = false;
  } else if (fields[3].is_bool() && fields[3].boolean) {
    has_rest = true;
  } else if (fields[3].is_symbol()) {
    has_rest = true;
    rest_name = fields[3].symbol;
  } else {
    return make_error(vm, "type expects a rest field descriptor", node.source);
  }
  std::vector<CtorField> ctor_fields;
  auto append_descriptors = [&](std::span<const Value> descriptors, bool optional) -> bool {
    for (const Value& descriptor : descriptors) {
      std::span<const Value> pair;
      if (!extract_ast_sequence(vm, descriptor, pair) || pair.size() != 2) {
        return false;
      }
      if (!pair[0].is_symbol()) {
        return false;
      }
      if (!pair[1].is_nil() && !pair[1].is_symbol()) {
        return false;
      }
      std::optional<SymbolId> hint;
      if (pair[1].is_symbol()) {
        hint = pair[1].symbol;
        if (!known_type_hint(vm, *hint, name)) {
          return false;
        }
      }
      const SymbolId field_name = pair[0].symbol;
      for (const CtorField& existing : ctor_fields) {
        if (existing.name == field_name) {
          return false;
        }
      }
      ctor_fields.push_back(CtorField{field_name, hint, optional});
    }
    return true;
  };
  if (!append_descriptors(required_descriptors, false) ||
      !append_descriptors(optional_descriptors, true)) {
    return make_error(vm, "invalid type field declaration", node.source);
  }
  if (rest_name) {
    for (const CtorField& existing : ctor_fields) {
      if (existing.name == *rest_name) {
        return make_error(vm, "duplicate type field name", node.source);
      }
    }
  }
  CtorInfo info;
  info.fields = std::move(ctor_fields);
  info.rest_name = rest_name;
  info.lower = static_cast<std::uint32_t>(required_descriptors.size());
  info.upper =
      has_rest
          ? VARIADIC
          : static_cast<std::uint32_t>(required_descriptors.size() + optional_descriptors.size());
  if (!vm.define_constructor(vm.symbol_name(name), std::move(info))) {
    std::string message = "cannot define constructor: ";
    message.append(vm.symbol_name(name));
    return make_error(vm, message, node.source);
  }
  Evaluation result;
  return result;
}

Evaluation evaluate_set(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 2) {
    return make_error(vm, "set expects two arguments", node.source);
  }
  if (!fields[0].is_symbol()) {
    return make_error(vm, "set expects a symbol name", node.source);
  }
  Evaluation rhs = evaluate_node(vm, fields[1]);
  if (rhs.status.is_exit()) {
    return rhs;
  }
  Value assigned = Value::nil(fields[1].source);
  if (!rhs.status.is_interrupt() && !rhs.values.empty()) {
    assigned = rhs.values.front();
  }
  GCRoot assigned_root(vm.heap, assigned);
  std::vector<Value> diagnostics = std::move(rhs.diagnostics);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  if (!vm.assign_binding(fields[0].symbol, assigned)) {
    if (!vm.declare_binding(fields[0].symbol, assigned)) {
      return make_error(vm, "variable already defined", node.source);
    }
    std::string message = "variable not defined: ";
    message.append(vm.symbol_name(fields[0].symbol));
    diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, message, node.source));
  }
  if (rhs.status.is_interrupt()) {
    diagnostics.push_back(rhs.error);
  }
  Evaluation result;
  result.values.push_back(assigned);
  result.diagnostics = std::move(diagnostics);
  return result;
}

Evaluation evaluate_block(VM& vm, const Value& node) {
  TouchScan scan(vm);
  Evaluation result;
  result.values.push_back(scan.touch(node, {}));
  return result;
}

bool scan_quote_node(VM& vm, const Value& input, Value& output, bool& changed,
                     std::vector<Value>& diagnostics, Evaluation& failure) {
  GCRoot input_root(vm.heap, input);
  if (input.is_object() && input.object != nullptr) {
    const SymbolId symbol = input.object->ctor_symbol;
    const std::span<const Value> fields = input.object->fields();
    if (vm.quote_symbol && symbol == *vm.quote_symbol) {
      output = input;
      changed = false;
      return true;
    }
    if (vm.unquote_symbol && symbol == *vm.unquote_symbol) {
      if (fields.size() != 1) {
        failure = make_error(vm, "unquote expects one argument", input.source);
        return false;
      }
      Evaluation evaluated = evaluate_node(vm, fields[0]);
      diagnostics.insert(diagnostics.end(), evaluated.diagnostics.begin(),
                         evaluated.diagnostics.end());
      if (!evaluated.status.is_normal()) {
        failure.status = evaluated.status;
        failure.error = evaluated.error;
        return false;
      }
      output = evaluated.values.empty() ? Value::nil(input.source) : evaluated.values.back();
      changed = true;
      return true;
    }
    std::vector<Value> rebuilt;
    GCRoot rebuilt_root(vm.heap, &rebuilt);
    rebuilt.reserve(fields.size());
    bool any_changed = false;
    for (const Value& field : fields) {
      Value scanned = Value::nil(field.source);
      bool child_changed = false;
      if (!scan_quote_node(vm, field, scanned, child_changed, diagnostics, failure)) {
        return false;
      }
      any_changed = any_changed || child_changed;
      rebuilt.push_back(scanned);
    }
    if (any_changed) {
      output = vm.make_object(symbol, rebuilt, input.source);
      changed = true;
    } else {
      output = input;
      changed = false;
    }
    return true;
  }
  if (input.is_array() && input.array != nullptr) {
    Array* array = input.array;
    GCRoot array_root(vm.heap, &array->header);
    const std::span<const Value> elements = array->elements();
    std::vector<Value> rebuilt;
    GCRoot rebuilt_root(vm.heap, &rebuilt);
    rebuilt.reserve(elements.size());
    bool any_changed = false;
    for (const Value& element : elements) {
      Value scanned = Value::nil(element.source);
      bool child_changed = false;
      if (!scan_quote_node(vm, element, scanned, child_changed, diagnostics, failure)) {
        return false;
      }
      any_changed = any_changed || child_changed;
      rebuilt.push_back(scanned);
    }
    if (!any_changed) {
      output = input;
      changed = false;
      return true;
    }
    Array* created = vm.heap.allocate_array(rebuilt.size());
    GCRoot created_root(vm.heap, &created->header);
    std::span<Value> slots = created->slots();
    for (std::size_t i = 0; i < rebuilt.size(); ++i) {
      slots[i] = rebuilt[i];
    }
    created->length = rebuilt.size();
    output = Value::from_array(created, input.source);
    changed = true;
    return true;
  }
  output = input;
  changed = false;
  return true;
}

Evaluation evaluate_quote(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 1) {
    return make_error(vm, "quote expects one argument", node.source);
  }
  Value result = Value::nil(node.source);
  GCRoot result_root(vm.heap, &result);
  std::vector<Value> diagnostics;
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  Evaluation failure;
  bool changed = false;
  if (!scan_quote_node(vm, fields[0], result, changed, diagnostics, failure)) {
    failure.diagnostics = std::move(diagnostics);
    return failure;
  }
  Evaluation out;
  out.values.push_back(result);
  out.diagnostics = std::move(diagnostics);
  return out;
}

Evaluation evaluate_unquote(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 1) {
    return make_error(vm, "unquote expects one argument", node.source);
  }
  return evaluate_node(vm, fields[0]);
}

Evaluation evaluate_emit(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 1) {
    return make_error(vm, "emit expects one argument", node.source);
  }
  Evaluation child = evaluate_node(vm, fields[0]);
  if (!child.status.is_normal() || vm.emission_sink == nullptr) {
    return child;
  }
  vm.emission_sink->insert(vm.emission_sink->end(), child.values.begin(), child.values.end());
  Evaluation result;
  result.diagnostics = std::move(child.diagnostics);
  return result;
}

Evaluation evaluate_throw(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 1) {
    return make_error(vm, "throw expects one argument", node.source);
  }
  Evaluation child = evaluate_node(vm, fields[0]);
  if (!child.status.is_normal()) {
    return child;
  }
  Evaluation result;
  for (const Value& thrown : child.values) {
    if (is_ctor(thrown, vm.warn_symbol)) {
      result.diagnostics.push_back(thrown);
    } else if (is_ctor(thrown, vm.error_symbol)) {
      result.status = Result::interrupt();
      result.error = thrown;
      result.diagnostics.push_back(thrown);
      return result;
    } else {
      return make_error(vm, "throw expects a warning or error", node.source);
    }
  }
  result.diagnostics.insert(result.diagnostics.end(), child.diagnostics.begin(),
                            child.diagnostics.end());
  return result;
}

Evaluation evaluate_exit(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() > 2) {
    return make_error(vm, "exit expects at most one argument", node.source);
  }
  std::string unknown;
  std::uint64_t target = NO_WORK;
  std::vector<Value> diagnostics;
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  if (fields.empty()) {
    target = vm.call_stack.empty() ? NO_WORK : vm.call_stack.back().work_id;
  } else {
    if (!fields[0].is_symbol()) {
      return make_error(vm, "exit expects a label symbol", node.source);
    }
    if (fields.size() == 2 && !fields[1].is_bool()) {
      return make_error(vm, "exit expects an optional dynamic flag", node.source);
    }
    const SymbolId name = fields[0].symbol;
    const bool dynamic = fields.size() == 2 && fields[1].boolean;
    if (dynamic) {
      const auto work = vm.find_work(name);
      if (!work) {
        unknown = "unknown label: ";
        unknown.append(vm.symbol_name(name));
        return make_error(vm, unknown, node.source);
      }
      target = work->id;
    } else {
      const auto capture = vm.find_work_capture(name);
      if (!capture) {
        const auto work = vm.find_work(name);
        if (!work) {
          unknown = "unknown label: ";
          unknown.append(vm.symbol_name(name));
          return make_error(vm, unknown, node.source);
        }
        target = work->id;
      } else if (capture->capture.kind == WorkCaptureKind::UNRESOLVED) {
        const auto work = vm.find_work(name);
        if (!work) {
          unknown = "unknown label: ";
          unknown.append(vm.symbol_name(name));
          return make_error(vm, unknown, node.source);
        }
        target = work->id;
        std::string message = "unresolved exit capture: ";
        message.append(vm.symbol_name(name));
        diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, message, node.source));
      } else if (capture->capture.kind == WorkCaptureKind::LOCAL) {
        const auto work = vm.find_work_newer_than(name, capture->frame_work_id);
        if (!work) {
          std::string message = "exit references stale work: ";
          message.append(vm.symbol_name(name));
          return make_error(vm, message, node.source);
        }
        target = work->id;
      } else {
        const auto work = vm.find_work_generation(name, capture->capture.generation);
        if (!work) {
          std::string message = "exit references stale work: ";
          message.append(vm.symbol_name(name));
          return make_error(vm, message, node.source);
        }
        target = work->id;
      }
    }
  }
  Evaluation result;
  result.status = Result::exit(target);
  result.diagnostics = std::move(diagnostics);
  return result;
}

Evaluation evaluate_label(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 2 || !fields[0].is_symbol()) {
    return make_error(vm, "label expects a symbol and a body", node.source);
  }
  const SymbolId name = fields[0].symbol;
  const std::uint64_t work_id = vm.push_work(name);
  Evaluation body;
  if (is_ctor(fields[1], vm.block_symbol)) {
    body = evaluate_block(vm, fields[1]);
    if (body.status.is_normal() && body.values.size() == 1 && body.values[0].is_closure()) {
      std::vector<Value> emitted;
      GCRoot emitted_root(vm.heap, &emitted);
      const Result status = invoke_closure(vm, body.values[0].closure, emitted, node.source, name);
      std::vector<Value> values;
      std::vector<Value> diagnostics;
      GCRoot values_root(vm.heap, &values);
      GCRoot diagnostics_root(vm.heap, &diagnostics);
      split_emissions(vm, emitted, values, diagnostics);
      Evaluation invoked;
      invoked.status = status;
      invoked.values = std::move(values);
      invoked.diagnostics = std::move(body.diagnostics);
      invoked.diagnostics.insert(invoked.diagnostics.end(), diagnostics.begin(), diagnostics.end());
      if (status.is_interrupt()) {
        invoked.error = extract_error(vm, emitted, node.source);
      }
      body = std::move(invoked);
    }
  } else {
    body = evaluate_node(vm, fields[1]);
  }
  if (body.status.is_exit() && body.status.discriminant == work_id) {
    body.status = Result::normal();
  }
  vm.pop_top_work();
  return body;
}

bool is_any_pattern(const VM& vm, const Value& value) {
  return vm.any_symbol && value.is_object() && value.object != nullptr &&
         value.object->ctor_symbol == *vm.any_symbol;
}

bool match_pattern(VM& vm, const Value& pattern, const Value& value, std::vector<Binding>& bindings,
                   std::vector<Value>& binding_roots);

template <typename Accessor>
bool match_sequence(VM& vm, std::span<const Value> patterns, std::size_t count, Accessor accessor,
                    std::vector<Binding>& bindings, std::vector<Value>& binding_roots) {
  const bool rest = !patterns.empty() && is_any_pattern(vm, patterns.back());
  const std::size_t fixed = rest ? patterns.size() - 1 : patterns.size();
  if (rest ? count < fixed : count != fixed) {
    return false;
  }
  for (std::size_t i = 0; i < fixed; ++i) {
    if (!match_pattern(vm, patterns[i], accessor(i), bindings, binding_roots)) {
      return false;
    }
  }
  if (rest) {
    const std::span<const Value> fields = patterns.back().object->fields();
    if (fields.size() == 1 && fields[0].is_symbol()) {
      const std::size_t remaining = count - fixed;
      Array* array = vm.heap.allocate_array(remaining);
      GCRoot array_root(vm.heap, &array->header);
      std::span<Value> slots = array->slots();
      for (std::size_t i = 0; i < remaining; ++i) {
        slots[i] = accessor(fixed + i);
      }
      array->length = remaining;
      const Value rest_value = Value::from_array(array);
      bindings.push_back(Binding{fields[0].symbol, rest_value});
      binding_roots.push_back(rest_value);
    }
  }
  return true;
}

bool match_pattern(VM& vm, const Value& pattern, const Value& value, std::vector<Binding>& bindings,
                   std::vector<Value>& binding_roots) {
  if (pattern.is_symbol()) {
    bindings.push_back(Binding{pattern.symbol, value});
    binding_roots.push_back(value);
    return true;
  }
  if (!pattern.is_object() || pattern.object == nullptr) {
    return values_equal(pattern, value);
  }
  const SymbolId symbol = pattern.object->ctor_symbol;
  const std::span<Value> fields = pattern.object->fields();
  if (vm.any_symbol && symbol == *vm.any_symbol) {
    return true;
  }
  if (vm.array_symbol && symbol == *vm.array_symbol) {
    if (!value.is_array() || value.array == nullptr) {
      return false;
    }
    const std::span<Value> elements = value.array->elements();
    return match_sequence(
        vm, fields, elements.size(), [&](std::size_t index) { return elements[index]; }, bindings,
        binding_roots);
  }
  if (!value.is_object() || value.object == nullptr || value.object->ctor_symbol != symbol) {
    return false;
  }
  const std::span<Value> object_fields = value.object->fields();
  return match_sequence(
      vm, fields, object_fields.size(), [&](std::size_t index) { return object_fields[index]; },
      bindings, binding_roots);
}

Evaluation evaluate_match_body(VM& vm, const Value& body, SourceLocation location) {
  if (!is_ctor(body, vm.block_symbol)) {
    return evaluate_node(vm, body);
  }
  Evaluation touched = evaluate_block(vm, body);
  if (!touched.status.is_normal() || touched.values.size() != 1 ||
      !touched.values[0].is_closure() || touched.values[0].closure == nullptr) {
    return touched;
  }
  std::vector<Value> touched_diagnostics = std::move(touched.diagnostics);
  GCRoot touched_diagnostics_root(vm.heap, &touched_diagnostics);
  std::vector<Value> emitted;
  GCRoot emitted_root(vm.heap, &emitted);
  const Result status =
      invoke_closure(vm, touched.values[0].closure, emitted, location, *vm.match_symbol);
  std::vector<Value> values;
  std::vector<Value> diagnostics;
  GCRoot values_root(vm.heap, &values);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  split_emissions(vm, emitted, values, diagnostics);
  Evaluation result;
  result.status = status;
  result.values = std::move(values);
  result.diagnostics = std::move(touched_diagnostics);
  result.diagnostics.insert(result.diagnostics.end(), diagnostics.begin(), diagnostics.end());
  if (status.is_interrupt()) {
    result.error = extract_error(vm, emitted, location);
  }
  return result;
}

Evaluation evaluate_match(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.empty()) {
    return make_error(vm, "match expects a value", node.source);
  }
  if ((fields.size() - 1) % 2 != 0) {
    return make_error(vm, "match expects pattern and body pairs", node.source);
  }
  Evaluation subject = evaluate_node(vm, fields[0]);
  if (!subject.status.is_normal()) {
    return subject;
  }
  Value value = subject.values.empty() ? Value::nil(fields[0].source) : subject.values.back();
  GCRoot value_root(vm.heap, value);
  std::vector<Value> subject_diagnostics = std::move(subject.diagnostics);
  GCRoot subject_diagnostics_root(vm.heap, &subject_diagnostics);
  for (std::size_t i = 1; i + 1 < fields.size(); i += 2) {
    std::vector<Binding> branch_bindings;
    std::vector<Value> branch_roots;
    GCRoot branch_roots_root(vm.heap, &branch_roots);
    if (!match_pattern(vm, fields[i], value, branch_bindings, branch_roots)) {
      continue;
    }
    const std::size_t top = vm.bindings.size();
    for (const Binding& binding : branch_bindings) {
      vm.push_binding(binding.symbol, binding.value);
    }
    Evaluation branch = evaluate_match_body(vm, fields[i + 1], node.source);
    vm.close_upvalues(top);
    vm.bindings.resize(top);
    branch.diagnostics.insert(branch.diagnostics.begin(), subject_diagnostics.begin(),
                              subject_diagnostics.end());
    return branch;
  }
  Evaluation result;
  result.values.push_back(Value::nil(node.source));
  result.diagnostics = std::move(subject_diagnostics);
  result.diagnostics.push_back(
      make_diagnostic(vm, vm.warn_symbol, "no matching match branch", node.source));
  return result;
}

bool resolve_negative_index(std::int64_t& index, std::size_t count) {
  if (index < 0) {
    const std::uint64_t distance = static_cast<std::uint64_t>(-(index + 1)) + 1;
    if (distance > count) {
      return false;
    }
    index = static_cast<std::int64_t>(count - distance);
  }
  return static_cast<std::uint64_t>(index) < count;
}

bool parse_arg_field_name(std::string_view name, std::size_t& index) {
  if (name.size() <= 3 || name.substr(0, 3) != "arg") {
    return false;
  }
  if (name.size() > 4 && name[3] == '0') {
    return false;
  }
  std::size_t value = 0;
  for (std::size_t i = 3; i < name.size(); ++i) {
    const char c = name[i];
    if (c < '0' || c > '9') {
      return false;
    }
    const std::size_t digit = static_cast<std::size_t>(c - '0');
    if (value > (std::numeric_limits<std::size_t>::max() - digit) / 10) {
      return false;
    }
    value = value * 10 + digit;
  }
  index = value;
  return true;
}

bool object_field_index(const VM& vm, const Object& object, SymbolId field_symbol,
                        std::size_t& index, bool& rest_field) {
  rest_field = false;
  if (const CtorInfo* info = vm.ctor_info(object.ctor_symbol)) {
    for (std::size_t i = 0; i < info->fields.size(); ++i) {
      if (info->fields[i].name == field_symbol) {
        index = i;
        return true;
      }
    }
    if (info->rest_name && *info->rest_name == field_symbol) {
      rest_field = true;
      return true;
    }
    return false;
  }
  if (vm.lookup_function(object.ctor_symbol) == nullptr) {
    return false;
  }
  return parse_arg_field_name(vm.symbol_name(field_symbol), index);
}

Evaluation finish_at(std::vector<Value> diagnostics, Value value) {
  Evaluation result;
  result.values.push_back(value);
  result.diagnostics = std::move(diagnostics);
  return result;
}

Evaluation finish_at_warning(VM& vm, std::vector<Value> diagnostics, std::string_view message,
                             SourceLocation location) {
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, message, location));
  return finish_at(std::move(diagnostics), Value::nil(location));
}

Evaluation evaluate_at(VM& vm, const Value& node) {
  const std::span<Value> fields = node.object->fields();
  if (fields.size() != 2) {
    return make_error(vm, "at expects two arguments", node.source);
  }
  Evaluation receiver_result = evaluate_node(vm, fields[0]);
  if (!receiver_result.status.is_normal()) {
    return receiver_result;
  }
  Value receiver =
      receiver_result.values.empty() ? Value::nil(fields[0].source) : receiver_result.values.back();
  GCRoot receiver_root(vm.heap, receiver);
  std::vector<Value> diagnostics = std::move(receiver_result.diagnostics);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  Value key = Value::nil(fields[1].source);
  if (receiver.is_object() && receiver.object != nullptr && fields[1].is_symbol()) {
    key = fields[1];
  } else {
    Evaluation key_result = evaluate_node(vm, fields[1]);
    if (!key_result.status.is_normal()) {
      return key_result;
    }
    if (!key_result.values.empty()) {
      key = key_result.values.back();
    }
    diagnostics.insert(diagnostics.end(), key_result.diagnostics.begin(),
                       key_result.diagnostics.end());
  }
  GCRoot key_root(vm.heap, key);
  if (receiver.is_nil()) {
    return finish_at_warning(vm, std::move(diagnostics), "at expects an array, object, or string",
                             node.source);
  }
  if (receiver.is_array() && receiver.array != nullptr) {
    if (!key.is_int()) {
      return make_error(vm, "at expects an integer index", node.source);
    }
    Array* array = receiver.array;
    std::int64_t index = key.integer;
    if (!resolve_negative_index(index, array->length)) {
      return finish_at_warning(vm, std::move(diagnostics), "array index out of bounds",
                               node.source);
    }
    return finish_at(std::move(diagnostics), array->elements()[static_cast<std::size_t>(index)]);
  }
  if (receiver.is_string() && receiver.string != nullptr) {
    if (!key.is_int()) {
      return make_error(vm, "at expects an integer index", node.source);
    }
    const std::string_view text = receiver.string->view();
    std::int64_t index = key.integer;
    const std::size_t count = utf8::codepoint_count(text);
    if (!resolve_negative_index(index, count)) {
      return finish_at_warning(vm, std::move(diagnostics), "string index out of bounds",
                               node.source);
    }
    std::size_t offset = 0;
    std::size_t current_index = 0;
    const std::size_t target_index = static_cast<std::size_t>(index);
    while (current_index < target_index) {
      offset += utf8::decode(text, offset).length;
      ++current_index;
    }
    const utf8::Decoded decoded = utf8::decode(text, offset);
    if (!decoded.valid) {
      return make_error(vm, "at expects a valid UTF-8 string", node.source);
    }
    return finish_at(std::move(diagnostics), Value::from_char(decoded.codepoint, node.source));
  }
  if (receiver.is_object() && receiver.object != nullptr) {
    Object* object = receiver.object;
    if (key.is_int()) {
      std::int64_t index = key.integer;
      if (!resolve_negative_index(index, object->field_count)) {
        return finish_at_warning(vm, std::move(diagnostics), "object index out of bounds",
                                 node.source);
      }
      return finish_at(std::move(diagnostics), object->fields()[static_cast<std::size_t>(index)]);
    }
    if (!key.is_symbol()) {
      return make_error(vm, "at expects an integer index or symbol field", node.source);
    }
    std::size_t index = 0;
    bool rest_field = false;
    if (!object_field_index(vm, *object, key.symbol, index, rest_field)) {
      return finish_at_warning(vm, std::move(diagnostics), "unknown object field", node.source);
    }
    if (rest_field) {
      const CtorInfo* info = vm.ctor_info(object->ctor_symbol);
      const std::size_t start =
          std::min(info->fields.size(), static_cast<std::size_t>(object->field_count));
      const std::size_t count =
          object->field_count > start ? static_cast<std::size_t>(object->field_count) - start : 0;
      Array* array = vm.heap.allocate_array(count);
      GCRoot array_root(vm.heap, &array->header);
      std::span<Value> slots = array->slots();
      for (std::size_t i = 0; i < count; ++i) {
        slots[i] = object->fields()[start + i];
      }
      array->length = count;
      return finish_at(std::move(diagnostics), Value::from_array(array, node.source));
    }
    if (index >= object->field_count) {
      return finish_at_warning(vm, std::move(diagnostics), "object field not present", node.source);
    }
    return finish_at(std::move(diagnostics), object->fields()[index]);
  }
  return make_error(vm, "at expects an array, object, or string", node.source);
}

Evaluation evaluate_thread(VM& vm, const Value& node, bool reverse) {
  const std::string_view name = reverse ? "rthread" : "thread";
  const std::span<Value> fields = node.object->fields();
  if (fields.empty()) {
    std::string message(name);
    message.append(" expects an argument");
    return make_error(vm, message, node.source);
  }
  if (fields.size() == 1) {
    return evaluate_node(vm, fields[0]);
  }
  if (!vm.block_symbol || !vm.it_symbol) {
    return make_error(vm, "thread is unavailable", node.source);
  }
  const Value& initial_node = reverse ? fields.back() : fields[0];
  Evaluation initial = evaluate_node(vm, initial_node);
  if (!initial.status.is_normal()) {
    return initial;
  }
  Value current = initial.values.empty() ? Value::nil(initial_node.source) : initial.values.back();
  GCRoot current_root(vm.heap, &current);
  std::vector<Value> last_values = std::move(initial.values);
  std::vector<Value> accumulated = std::move(initial.diagnostics);
  GCRoot last_values_root(vm.heap, &last_values);
  GCRoot accumulated_root(vm.heap, &accumulated);
  const SymbolId call_symbol = vm.intern("call");
  const std::array<SymbolId, 1> stage_locals{*vm.it_symbol};
  auto run_stage = [&](const Value& stage) -> std::optional<Evaluation> {
    const std::array<Value, 1> block_fields{stage};
    Value block = vm.make_object(*vm.block_symbol, block_fields, stage.source);
    GCRoot block_root(vm.heap, block);
    Value closure_value =
        touch_block(vm, block, stage_locals, 1, 1, stage_locals, RestKind::NONE, 0);
    GCRoot closure_root(vm.heap, closure_value);
    if (!closure_value.is_closure() || closure_value.closure == nullptr) {
      return make_error(vm, "thread could not form a closure", node.source);
    }
    std::vector<Value> raw;
    GCRoot raw_root(vm.heap, &raw);
    std::array<Value, 1> call_args{current};
    const Result status = invoke_closure_with_args(vm, closure_value.closure, call_args, raw,
                                                   node.source, call_symbol);
    std::vector<Value> stage_values;
    std::vector<Value> stage_diagnostics;
    GCRoot stage_values_root(vm.heap, &stage_values);
    GCRoot stage_diagnostics_root(vm.heap, &stage_diagnostics);
    split_emissions(vm, raw, stage_values, stage_diagnostics);
    if (status.is_interrupt()) {
      Evaluation result;
      result.status = status;
      result.error = extract_error(vm, raw, node.source);
      return result;
    }
    if (status.is_exit()) {
      Evaluation result;
      result.status = status;
      result.values = std::move(stage_values);
      result.diagnostics = std::move(accumulated);
      result.diagnostics.insert(result.diagnostics.end(), stage_diagnostics.begin(),
                                stage_diagnostics.end());
      return result;
    }
    accumulated.insert(accumulated.end(), stage_diagnostics.begin(), stage_diagnostics.end());
    last_values = std::move(stage_values);
    current = last_values.empty() ? Value::nil(stage.source) : last_values.back();
    return std::nullopt;
  };
  if (reverse) {
    for (std::size_t i = fields.size() - 1; i > 0; --i) {
      if (auto early = run_stage(fields[i - 1])) {
        return *early;
      }
    }
  } else {
    for (std::size_t i = 1; i < fields.size(); ++i) {
      if (auto early = run_stage(fields[i])) {
        return *early;
      }
    }
  }
  Evaluation result;
  result.values = std::move(last_values);
  result.diagnostics = std::move(accumulated);
  return result;
}

Evaluation evaluate_node(VM& vm, const Value& value) {
  if (value.is_symbol()) {
    return evaluate_symbol(vm, value);
  }
  if (value.is_array() && value.array != nullptr) {
    std::vector<Value> elements;
    std::vector<Value> diagnostics;
    Value first_error = Value::nil();
    bool has_error = false;
    GCRoot elements_root(vm.heap, &elements);
    GCRoot diagnostics_root(vm.heap, &diagnostics);
    GCRoot first_error_root(vm.heap, &first_error);
    Array* array = value.array;
    GCRoot array_root(vm.heap, &array->header);
    const std::size_t count = array->length;
    elements.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const Value element = array->elements()[i];
      Evaluation child = evaluate_node(vm, element);
      if (child.status.is_exit()) {
        return child;
      }
      if (child.status.is_interrupt()) {
        if (!has_error) {
          first_error = child.error;
          has_error = true;
        }
        elements.push_back(Value::nil(element.source));
        continue;
      }
      diagnostics.insert(diagnostics.end(), child.diagnostics.begin(), child.diagnostics.end());
      if (!child.values.empty()) {
        elements.push_back(child.values.back());
      } else {
        elements.push_back(Value::nil(element.source));
      }
    }
    if (has_error) {
      Evaluation result;
      result.status = Result::interrupt();
      result.error = first_error;
      return result;
    }
    std::span<Value> slots = array->slots();
    for (std::size_t i = 0; i < elements.size() && i < array->length; ++i) {
      slots[i] = elements[i];
    }
    Evaluation result;
    result.values.push_back(Value::from_array(array, value.source));
    result.diagnostics = std::move(diagnostics);
    return result;
  }
  if (value.is_closure() || !value.is_object() || value.object == nullptr) {
    Evaluation result;
    result.values.push_back(value);
    return result;
  }
  const SymbolId symbol = value.object->ctor_symbol;
  if (vm.splice_symbol && symbol == *vm.splice_symbol) {
    return evaluate_splice(vm, value);
  }
  if (vm.splice_symbol && vm.is_special_operator(symbol)) {
    const std::span<Value> fields = value.object->fields();
    bool has_splice = false;
    for (const Value& field : fields) {
      if (is_splice_node(vm, field)) {
        has_splice = true;
        break;
      }
    }
    if (has_splice) {
      std::vector<Value> expanded;
      std::vector<Value> diagnostics;
      GCRoot expanded_root(vm.heap, &expanded);
      GCRoot diagnostics_root(vm.heap, &diagnostics);
      bool has_error = false;
      Value first_error = Value::nil();
      GCRoot first_error_root(vm.heap, &first_error);
      for (const Value& field : fields) {
        if (!is_splice_node(vm, field)) {
          expanded.push_back(field);
          continue;
        }
        Evaluation spliced = evaluate_splice_operand(vm, field);
        if (spliced.status.is_exit()) {
          return spliced;
        }
        diagnostics.insert(diagnostics.end(), spliced.diagnostics.begin(),
                           spliced.diagnostics.end());
        if (spliced.status.is_interrupt()) {
          if (!has_error) {
            first_error = spliced.error;
            has_error = true;
          }
          continue;
        }
        expanded.insert(expanded.end(), spliced.values.begin(), spliced.values.end());
      }
      if (has_error) {
        Evaluation result;
        result.status = Result::interrupt();
        result.error = first_error;
        return result;
      }
      Value expanded_node = vm.make_object(symbol, expanded, value.source);
      GCRoot expanded_node_root(vm.heap, expanded_node);
      Evaluation result = evaluate_node(vm, expanded_node);
      result.diagnostics.insert(result.diagnostics.begin(), diagnostics.begin(), diagnostics.end());
      return result;
    }
  }
  if (vm.set_symbol && symbol == *vm.set_symbol) {
    return evaluate_set(vm, value);
  }
  if (vm.match_symbol && symbol == *vm.match_symbol) {
    return evaluate_match(vm, value);
  }
  if (vm.at_symbol && symbol == *vm.at_symbol) {
    return evaluate_at(vm, value);
  }
  if (vm.let_symbol && symbol == *vm.let_symbol) {
    return evaluate_let(vm, value);
  }
  if (vm.block_symbol && symbol == *vm.block_symbol) {
    return evaluate_block(vm, value);
  }
  if (vm.quote_symbol && symbol == *vm.quote_symbol) {
    return evaluate_quote(vm, value);
  }
  if (vm.unquote_symbol && symbol == *vm.unquote_symbol) {
    return evaluate_unquote(vm, value);
  }
  if (vm.type_symbol && symbol == *vm.type_symbol) {
    return evaluate_type(vm, value);
  }
  if (vm.emit_symbol && symbol == *vm.emit_symbol) {
    return evaluate_emit(vm, value);
  }
  if (vm.throw_symbol && symbol == *vm.throw_symbol) {
    return evaluate_throw(vm, value);
  }
  if (vm.exit_symbol && symbol == *vm.exit_symbol) {
    return evaluate_exit(vm, value);
  }
  if (vm.label_symbol && symbol == *vm.label_symbol) {
    return evaluate_label(vm, value);
  }
  if (vm.thread_symbol && symbol == *vm.thread_symbol) {
    return evaluate_thread(vm, value, false);
  }
  if (vm.rthread_symbol && symbol == *vm.rthread_symbol) {
    return evaluate_thread(vm, value, true);
  }
  const Function* macro = vm.lookup_function(symbol);
  if (macro != nullptr && macro->is_macro) {
    const Function& callee = *macro;
    const std::span<Value> fields = value.object->fields();
    std::vector<Value> adjusted;
    GCRoot adjusted_root(vm.heap, &adjusted);
    std::vector<Value> splice_diagnostics;
    GCRoot splice_diagnostics_root(vm.heap, &splice_diagnostics);
    Value splice_error = Value::nil();
    bool has_splice_error = false;
    GCRoot splice_error_root(vm.heap, &splice_error);
    adjusted.reserve(fields.size());
    for (const Value& field : fields) {
      if (!is_splice_node(vm, field)) {
        adjusted.push_back(field);
        continue;
      }
      Evaluation spliced = evaluate_splice_operand(vm, field);
      if (spliced.status.is_exit()) {
        return spliced;
      }
      splice_diagnostics.insert(splice_diagnostics.end(), spliced.diagnostics.begin(),
                                spliced.diagnostics.end());
      if (spliced.status.is_interrupt()) {
        if (!has_splice_error) {
          splice_error = spliced.error;
          has_splice_error = true;
        }
        continue;
      }
      adjusted.insert(adjusted.end(), spliced.values.begin(), spliced.values.end());
    }
    if (has_splice_error) {
      Evaluation result;
      result.status = Result::interrupt();
      result.error = splice_error;
      return result;
    }
    std::vector<Value> arity_diagnostics;
    GCRoot arity_root(vm.heap, &arity_diagnostics);
    adjust_arity(vm, callee, adjusted, arity_diagnostics, value.source);
    std::vector<Value> macro_emissions;
    GCRoot macro_root(vm.heap, &macro_emissions);
    const Result status = callee.invoke(vm, adjusted, macro_emissions, value.source);
    if (status.is_interrupt()) {
      Evaluation result;
      result.status = status;
      result.error = extract_error(vm, macro_emissions, value.source);
      return result;
    }
    if (status.is_exit()) {
      Evaluation result;
      result.status = status;
      split_emissions(vm, macro_emissions, result.values, result.diagnostics);
      return result;
    }
    std::vector<Value> macro_values;
    std::vector<Value> macro_diagnostics;
    GCRoot macro_values_root(vm.heap, &macro_values);
    GCRoot macro_diagnostics_root(vm.heap, &macro_diagnostics);
    split_emissions(vm, macro_emissions, macro_values, macro_diagnostics);
    Evaluation result;
    result.diagnostics = std::move(splice_diagnostics);
    result.diagnostics.insert(result.diagnostics.end(), arity_diagnostics.begin(),
                              arity_diagnostics.end());
    if (callee.expand_emissions) {
      MacroEvaluationGuard macro_guard(vm);
      for (const Value& macro_value : macro_values) {
        Evaluation expanded = evaluate_node(vm, macro_value);
        if (!expanded.status.is_normal()) {
          return expanded;
        }
        result.values.insert(result.values.end(), expanded.values.begin(), expanded.values.end());
        result.diagnostics.insert(result.diagnostics.end(), expanded.diagnostics.begin(),
                                  expanded.diagnostics.end());
      }
    } else {
      result.values = std::move(macro_values);
    }
    result.diagnostics.insert(result.diagnostics.end(), macro_diagnostics.begin(),
                              macro_diagnostics.end());
    return result;
  }
  std::vector<Value> args;
  std::vector<Value> field_diagnostics;
  Value first_error = Value::nil();
  bool has_error = false;
  GCRoot args_root(vm.heap, &args);
  GCRoot field_diagnostics_root(vm.heap, &field_diagnostics);
  GCRoot first_error_root(vm.heap, &first_error);
  const std::span<Value> call_fields = value.object->fields();
  for (std::size_t field_index = 0; field_index < call_fields.size(); ++field_index) {
    const Value& field = call_fields[field_index];
    if (is_splice_node(vm, field)) {
      Evaluation spliced = evaluate_splice_operand(vm, field);
      if (spliced.status.is_exit()) {
        return spliced;
      }
      if (spliced.status.is_interrupt()) {
        if (!has_error) {
          first_error = spliced.error;
          has_error = true;
        }
        continue;
      }
      field_diagnostics.insert(field_diagnostics.end(), spliced.diagnostics.begin(),
                               spliced.diagnostics.end());
      args.insert(args.end(), spliced.values.begin(), spliced.values.end());
      continue;
    }
    Evaluation child = evaluate_node(vm, field);
    if (child.status.is_exit()) {
      return child;
    }
    if (child.status.is_interrupt()) {
      if (!has_error) {
        first_error = child.error;
        has_error = true;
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
  if (has_error) {
    Evaluation result;
    result.status = Result::interrupt();
    result.error = first_error;
    return result;
  }
  const Function* function = vm.lookup_function(symbol);
  if (function != nullptr) {
    const Function& callee = *function;
    std::vector<Value> adjusted = args;
    GCRoot adjusted_root(vm.heap, &adjusted);
    std::vector<Value> arity_diagnostics;
    GCRoot arity_root(vm.heap, &arity_diagnostics);
    adjust_arity(vm, callee, adjusted, arity_diagnostics, value.source);
    std::vector<Value> function_emissions;
    GCRoot function_root(vm.heap, &function_emissions);
    const Result status = callee.invoke(vm, adjusted, function_emissions, value.source);
    if (status.is_interrupt()) {
      Evaluation result;
      result.status = status;
      result.error = extract_error(vm, function_emissions, value.source);
      return result;
    }
    if (status.is_exit()) {
      Evaluation result;
      result.status = status;
      split_emissions(vm, function_emissions, result.values, result.diagnostics);
      return result;
    }
    Evaluation result;
    std::vector<Value> function_values;
    std::vector<Value> function_diagnostics;
    GCRoot function_values_root(vm.heap, &function_values);
    GCRoot function_diagnostics_root(vm.heap, &function_diagnostics);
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
    std::vector<Value> arity_diagnostics;
    GCRoot arity_root(vm.heap, &arity_diagnostics);
    if (const CtorInfo* info = vm.ctor_info(symbol)) {
      adjust_constructor_arity(vm, *info, args, arity_diagnostics, value.source);
      for (std::size_t i = 0; i < info->fields.size(); ++i) {
        const CtorField& field = info->fields[i];
        if (!field.type_hint || i >= args.size()) {
          continue;
        }
        if (!value_matches_type(vm, *field.type_hint, args[i])) {
          std::string message = "type mismatch for field ";
          message.append(vm.symbol_name(field.name));
          message.append(": expected ");
          message.append(vm.symbol_name(*field.type_hint));
          return make_error(vm, message, value.source);
        }
      }
    }
    Evaluation result;
    result.values.push_back(vm.make_object(symbol, args, value.source));
    result.diagnostics = std::move(field_diagnostics);
    result.diagnostics.insert(result.diagnostics.end(), arity_diagnostics.begin(),
                              arity_diagnostics.end());
    return result;
  }
  std::string message = "unknown name: ";
  message.append(vm.symbol_name(symbol));
  return make_error(vm, message, value.source);
}

}

Value touch_block(VM& vm, const Value& block, std::span<const SymbolId> locals, std::uint32_t lower,
                  std::uint32_t upper, std::span<const SymbolId> parameters, RestKind rest_kind,
                  SymbolId rest_symbol) {
  if (!block.is_object() || block.object == nullptr) {
    return Value::nil(block.source);
  }
  TouchScan scan(vm);
  return scan.touch(block, locals, lower, upper, parameters, rest_kind, rest_symbol);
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

Result evaluate_value(VM& vm, const Value& value, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  GCRoot value_root(vm.heap, value);
  Evaluation result = evaluate_node(vm, value);
  if (result.status.is_interrupt()) {
    emissions.push_back(result.error);
    return result.status;
  }
  emissions.insert(emissions.end(), result.values.begin(), result.values.end());
  emissions.insert(emissions.end(), result.diagnostics.begin(), result.diagnostics.end());
  return result.status;
}

Result invoke_closure_text(VM& vm, Closure* closure, std::vector<Value>& emissions,
                           std::optional<SymbolId> work_symbol,
                           std::span<const SymbolId> parameters, std::span<Value> args,
                           std::optional<SymbolId> rest = std::nullopt) {
  GCRoot emissions_root(vm.heap, &emissions);
  GCRoot closure_root(vm.heap, &closure->header);
  EmissionScope emission_scope(vm, emissions);
  vm.push_frame(work_symbol, closure->capture_count);
  vm.call_stack.back().closure = closure;
  const std::uint64_t work_id = vm.call_stack.back().work_id;
  for (Upvalue* upvalue : closure->captures()) {
    if (upvalue->resolved) {
      vm.push_binding(upvalue->symbol, upvalue->value(), upvalue);
    }
  }
  for (std::size_t i = 0; i < parameters.size(); ++i) {
    vm.push_binding(parameters[i], i < args.size() ? args[i] : Value::nil());
  }
  if (rest) {
    const std::size_t start = parameters.size();
    const std::size_t count = args.size() > start ? args.size() - start : 0;
    Array* array = vm.heap.allocate_array(count);
    GCRoot array_root(vm.heap, &array->header);
    std::span<Value> slots = array->slots();
    for (std::size_t i = 0; i < count; ++i) {
      slots[i] = args[start + i];
    }
    array->length = count;
    const Value rest_value = Value::from_array(array);
    vm.push_binding(*rest, rest_value);
  }
  std::vector<Value> last_values;
  std::vector<Value> diagnostics;
  GCRoot last_values_root(vm.heap, &last_values);
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  for (const Value& text_value : closure->text()) {
    std::vector<Value> result;
    GCRoot result_root(vm.heap, &result);
    const Result status = evaluate_value(vm, text_value, result);
    if (status.is_interrupt()) {
      vm.pop_frame();
      emissions = std::move(result);
      return status;
    }
    if (status.is_exit()) {
      vm.pop_frame();
      emissions.insert(emissions.end(), result.begin(), result.end());
      emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
      if (status.discriminant == work_id) {
        return Result::normal();
      }
      return status;
    }
    std::vector<Value> text_values;
    std::vector<Value> text_diagnostics;
    GCRoot text_values_root(vm.heap, &text_values);
    GCRoot text_diagnostics_root(vm.heap, &text_diagnostics);
    split_emissions(vm, result, text_values, text_diagnostics);
    last_values = std::move(text_values);
    diagnostics.insert(diagnostics.end(), text_diagnostics.begin(), text_diagnostics.end());
  }
  vm.pop_frame();
  emissions.insert(emissions.end(), last_values.begin(), last_values.end());
  emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  return Result::normal();
}

namespace {

Result closure_error(VM& vm, std::vector<Value>& emissions, std::string_view message,
                     SourceLocation location) {
  emissions.clear();
  emissions.push_back(make_diagnostic(vm, vm.error_symbol, message, location));
  return Result::interrupt();
}

Result invoke_closure_dispatch(VM& vm, Closure* closure, std::span<Value> args,
                               std::vector<Value>& emissions, SourceLocation location,
                               SymbolId work_symbol) {
  switch (closure->kind) {
  case ClosureKind::LEXICAL: {
    std::optional<SymbolId> rest;
    if (closure->rest_kind == RestKind::NAMED) {
      rest = closure->rest_symbol;
    }
    return invoke_closure_text(vm, closure, emissions, work_symbol, closure->parameter_ids(), args,
                               rest);
  }
  case ClosureKind::NATIVE_REF: {
    const auto found = vm.functions.find(closure->target_symbol);
    if (found == vm.functions.end()) {
      std::string message = "unknown function: ";
      message.append(vm.symbol_name(closure->target_symbol));
      return closure_error(vm, emissions, message, location);
    }
    return found->second.invoke(vm, args, emissions, location);
  }
  case ClosureKind::FLIP: {
    const std::span<Value> text = closure->text();
    if (text.empty() || !text[0].is_closure() || text[0].closure == nullptr) {
      return closure_error(vm, emissions, "flip target is not a closure", location);
    }
    const Value first = args.size() > 0 ? args[0] : Value::nil(location);
    const Value second = args.size() > 1 ? args[1] : Value::nil(location);
    std::array<Value, 2> swapped{second, first};
    return invoke_closure_with_args(vm, text[0].closure, swapped, emissions, location, work_symbol);
  }
  case ClosureKind::UNCURRY: {
    const std::span<Value> text = closure->text();
    if (text.empty() || !text[0].is_closure() || text[0].closure == nullptr) {
      return closure_error(vm, emissions, "uncurry target is not a closure", location);
    }
    if (args.empty() || !args[0].is_array() || args[0].array == nullptr) {
      return closure_error(vm, emissions, "uncurry closure expects an array", location);
    }
    Array* array = args[0].array;
    GCRoot array_root(vm.heap, &array->header);
    std::vector<Value> splat(array->elements().begin(), array->elements().end());
    GCRoot splat_root(vm.heap, &splat);
    return invoke_closure_with_args(vm, text[0].closure, splat, emissions, location, work_symbol);
  }
  case ClosureKind::CURRY: {
    const std::span<Value> text = closure->text();
    if (text.empty() || !text[0].is_closure() || text[0].closure == nullptr) {
      return closure_error(vm, emissions, "curry target is not a closure", location);
    }
    const std::size_t max_count =
        (std::numeric_limits<std::size_t>::max() - sizeof(Buffer)) / sizeof(Value);
    if (args.size() > max_count) {
      return closure_error(vm, emissions, "array size overflow", location);
    }
    Array* array = vm.heap.allocate_array(args.size());
    GCRoot array_root(vm.heap, &array->header);
    std::span<Value> slots = array->slots();
    for (std::size_t i = 0; i < args.size(); ++i) {
      slots[i] = args[i];
    }
    array->length = args.size();
    std::array<Value, 1> packed{Value::from_array(array, location)};
    return invoke_closure_with_args(vm, text[0].closure, packed, emissions, location, work_symbol);
  }
  }
  return Result::normal();
}

}

Result invoke_closure(VM& vm, Closure* closure, std::vector<Value>& emissions,
                      SourceLocation location, SymbolId work_symbol) {
  if (closure->kind != ClosureKind::LEXICAL) {
    return invoke_closure_with_args(vm, closure, {}, emissions, location, work_symbol);
  }
  return invoke_closure_text(vm, closure, emissions, work_symbol, {}, {});
}

Result invoke_closure_with_args(VM& vm, Closure* closure, std::span<Value> args,
                                std::vector<Value>& emissions, SourceLocation location,
                                SymbolId work_symbol) {
  GCRoot closure_root(vm.heap, &closure->header);
  std::vector<Value> adjusted(args.begin(), args.end());
  GCRoot adjusted_root(vm.heap, &adjusted);
  std::vector<Value> diagnostics;
  GCRoot diagnostics_root(vm.heap, &diagnostics);
  if (adjusted.size() < closure->lower) {
    while (adjusted.size() < closure->lower) {
      adjusted.push_back(Value::nil(location));
    }
    diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, "not enough arguments", location));
  }
  if (closure->upper != VARIADIC && adjusted.size() > closure->upper) {
    adjusted.resize(closure->upper);
    diagnostics.push_back(make_diagnostic(vm, vm.warn_symbol, "too many arguments", location));
  }
  const Result status =
      invoke_closure_dispatch(vm, closure, adjusted, emissions, location, work_symbol);
  if (status.is_normal()) {
    emissions.insert(emissions.end(), diagnostics.begin(), diagnostics.end());
  }
  return status;
}

Result invoke_user_function(VM& vm, const UserFunction& function, std::span<Value> args,
                            std::vector<Value>& emissions, SourceLocation call_site,
                            std::optional<SymbolId> name) {
  (void)call_site;
  if (function.body == nullptr) {
    Evaluation error = make_error(vm, "user function has no body", call_site);
    emissions.push_back(error.error);
    return error.status;
  }
  return invoke_closure_text(vm, function.body, emissions, name, function.parameters, args,
                             function.rest);
}

Result evaluate(VM& vm, std::span<const Value> ast, std::vector<Value>& emissions) {
  GCRoot emissions_root(vm.heap, &emissions);
  GCRoot ast_root(vm.heap, ast);
  EmissionScope emission_scope(vm, emissions);
  for (const Value& value : ast) {
    std::vector<Value> result;
    GCRoot result_root(vm.heap, &result);
    const Result status = evaluate_value(vm, value, result);
    emissions.insert(emissions.end(), result.begin(), result.end());
    if (status.is_exit()) {
      return Result::normal();
    }
  }
  return Result::normal();
}

}
}
}
