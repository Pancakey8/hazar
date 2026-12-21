#include <hazar/function.hpp>
#include <hazar/value.hpp>
#include <hazar/vm.hpp>
#include <hazar/vm/eval.hpp>

#include <array>
#include <iostream>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

bool run_quote_macro_test() {
  hazar::VM vm{"\\quote(add(1, 2))"};
  hazar::Function quote;
  quote.lower = 1;
  quote.upper = 1;
  quote.is_macro = true;
  quote.implementation = hazar::NativeFunction([](hazar::VM& vm, std::span<hazar::Value> args,
                                                  std::vector<hazar::Value>& emissions,
                                                  hazar::SourceLocation call_site) -> bool {
    if (!vm.warn_symbol || args.empty()) {
      return true;
    }
    const std::array<hazar::Value, 1> fields{args.front()};
    emissions.push_back(vm.make_object(*vm.warn_symbol, fields, call_site));
    return false;
  });
  if (!vm.define_function("quote", std::move(quote))) {
    return false;
  }
  std::vector<hazar::Value> ast;
  vm.reader.read(vm, ast);
  std::vector<hazar::Value> emissions;
  (void)hazar::vm::eval::evaluate(vm, ast, emissions);
  std::ostringstream output;
  hazar::pretty_print(emissions, vm.symbols(), output);
  const std::string expected = "\\warn(\\add(1, 2))\n";
  if (output.str() != expected) {
    std::cerr << "quote macro test mismatch\n"
              << "--- expected ---\n"
              << expected << "--- actual ---\n"
              << output.str() << "----------------\n";
    return false;
  }
  return true;
}

}

int main() {
  if (!run_quote_macro_test()) {
    std::cerr << "1 test(s) failed\n";
    return 1;
  }
  std::cout << "1 test(s) passed\n";
  return 0;
}
