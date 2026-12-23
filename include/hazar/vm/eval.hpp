#pragma once

#include <span>
#include <vector>

#include <hazar/function.hpp>
#include <hazar/value.hpp>

namespace hazar {

struct VM;
struct Closure;

namespace vm {
namespace eval {

Result evaluate_value(VM& vm, const Value& value, std::vector<Value>& emissions);
Result evaluate(VM& vm, std::span<const Value> ast, std::vector<Value>& emissions);
Result invoke_closure(VM& vm, Closure* closure, std::vector<Value>& emissions,
                      SourceLocation location, SymbolId work_symbol);
Value touch_block(VM& vm, const Value& block, std::span<const SymbolId> locals = {});
bool is_diagnostic(const VM& vm, const Value& value);
void split_emissions(const VM& vm, const std::vector<Value>& emissions, std::vector<Value>& values,
                     std::vector<Value>& diagnostics);

}
}
}
