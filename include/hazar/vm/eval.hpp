#pragma once

#include <span>
#include <vector>

#include <hazar/value.hpp>

namespace hazar {

struct VM;

namespace vm {
namespace eval {

bool evaluate_value(VM& vm, const Value& value, std::vector<Value>& emissions);
bool evaluate(VM& vm, std::span<const Value> ast, std::vector<Value>& emissions);

}
}
}
