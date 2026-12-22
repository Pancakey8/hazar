#pragma once

#include <span>
#include <vector>

#include <hazar/value.hpp>

namespace hazar {

struct VM;
struct Closure;

namespace vm {
namespace eval {

bool evaluate_value(VM& vm, const Value& value, std::vector<Value>& emissions);
bool evaluate(VM& vm, std::span<const Value> ast, std::vector<Value>& emissions);
bool invoke_closure(VM& vm, Closure* closure, std::vector<Value>& emissions,
                    SourceLocation location);
bool is_diagnostic(const VM& vm, const Value& value);
void split_emissions(const VM& vm, const std::vector<Value>& emissions, std::vector<Value>& values,
                     std::vector<Value>& diagnostics);

}
}
}
