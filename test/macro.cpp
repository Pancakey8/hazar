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

std::string run(hazar::VM& vm) {
  std::vector<hazar::Value> ast;
  vm.reader.read(vm, ast);
  std::vector<hazar::Value> emissions;
  (void)hazar::vm::eval::evaluate(vm, ast, emissions);
  std::ostringstream output;
  hazar::pretty_print(emissions, vm.symbols(), output);
  return output.str();
}

void report(const std::string& name, const std::string& expected, const std::string& actual) {
  std::cerr << name << " mismatch\n"
            << "--- expected ---\n"
            << expected << "--- actual ---\n"
            << actual << "----------------\n";
}

bool run_quote_macro_test() {
  hazar::VM vm{"\\quote(add(1, 2))"};
  hazar::Function quote;
  quote.lower = 1;
  quote.upper = 1;
  quote.is_macro = true;
  quote.implementation = hazar::NativeFunction(
      [](hazar::VM& vm, std::span<hazar::Value> args, std::vector<hazar::Value>& emissions,
         hazar::SourceLocation call_site) -> hazar::Result {
        if (!vm.warn_symbol || args.empty()) {
          return hazar::Result::interrupt();
        }
        const std::array<hazar::Value, 1> fields{args.front()};
        emissions.push_back(vm.make_object(*vm.warn_symbol, fields, call_site));
        return hazar::Result::normal();
      });
  if (!vm.define_function("quote", std::move(quote))) {
    return false;
  }
  const std::string expected = "\\warn(\\add(1, 2))\n";
  const std::string actual = run(vm);
  if (actual != expected) {
    report("quote macro", expected, actual);
    return false;
  }
  return true;
}

bool run_function_capture_test() {
  hazar::VM vm{"::\nfun foo(x, y?) {\n  add(x, y)\n}\n::\n"};
  (void)run(vm);
  const hazar::SymbolId foo = vm.intern("foo");
  const auto it = vm.functions.find(foo);
  if (it == vm.functions.end()) {
    return false;
  }
  const auto* user = std::get_if<hazar::UserFunction>(&it->second.implementation);
  if (user == nullptr || user->body == nullptr) {
    return false;
  }
  if (user->parameters.size() != 2) {
    return false;
  }
  if (user->body->capture_count != 0 || user->body->work_capture_count != 0) {
    return false;
  }
  return true;
}

bool run_declare_over_test() {
  hazar::VM vm{"::\nlet x = 5\n::\n\\call {\n  foo()\n  add(x, 3)\n}\n"};
  const hazar::SymbolId x = vm.intern("x");
  const hazar::SymbolId let_symbol = vm.intern("let");
  hazar::Function foo;
  foo.lower = 0;
  foo.upper = 0;
  foo.is_macro = true;
  foo.implementation = hazar::NativeFunction(
      [x, let_symbol](hazar::VM& vm, std::span<hazar::Value>, std::vector<hazar::Value>& emissions,
                      hazar::SourceLocation call_site) -> hazar::Result {
        const std::array<hazar::Value, 2> fields{hazar::Value::from_symbol(x),
                                                 hazar::Value::from_int(7)};
        emissions.push_back(vm.make_object(let_symbol, fields, call_site));
        return hazar::Result::normal();
      });
  if (!vm.define_function("foo", std::move(foo))) {
    return false;
  }
  const std::string expected = "5\n10\n\"\\n\"\n";
  const std::string actual = run(vm);
  if (actual != expected) {
    report("declare-over macro", expected, actual);
    return false;
  }
  return true;
}

bool run_runtime_type_macro_test() {
  hazar::VM vm{"\\make_type()"};
  hazar::Function make_type;
  make_type.lower = 0;
  make_type.upper = 0;
  make_type.is_macro = true;
  make_type.implementation = hazar::NativeFunction(
      [](hazar::VM& vm, std::span<hazar::Value>, std::vector<hazar::Value>& emissions,
         hazar::SourceLocation call_site) -> hazar::Result {
        const hazar::SymbolId type_symbol = vm.type_symbol ? *vm.type_symbol : vm.intern("type");
        const hazar::SymbolId array_symbol =
            vm.array_symbol ? *vm.array_symbol : vm.intern("array");
        const hazar::SymbolId constructor = vm.intern("T");
        const hazar::SymbolId field = vm.intern("a");
        const hazar::SymbolId hint = vm.intern("int");
        const std::array<hazar::Value, 2> descriptor_fields{hazar::Value::from_symbol(field),
                                                            hazar::Value::from_symbol(hint)};
        const hazar::Value descriptor = vm.make_object(array_symbol, descriptor_fields, call_site);
        hazar::GCRoot descriptor_root(vm.heap, descriptor);
        const std::array<hazar::Value, 1> required_fields{descriptor};
        const hazar::Value required = vm.make_object(array_symbol, required_fields, call_site);
        hazar::GCRoot required_root(vm.heap, required);
        const hazar::Value optional = vm.make_object(array_symbol, {}, call_site);
        hazar::GCRoot optional_root(vm.heap, optional);
        const std::array<hazar::Value, 4> type_fields{hazar::Value::from_symbol(constructor),
                                                      required, optional, hazar::Value::nil()};
        emissions.push_back(vm.make_object(type_symbol, type_fields, call_site));
        return hazar::Result::normal();
      });
  if (!vm.define_function("make_type", std::move(make_type))) {
    return false;
  }
  const std::string expected = "\\error(\"type: definitions must be top level\")\n";
  const std::string actual = run(vm);
  if (actual != expected) {
    report("runtime type macro", expected, actual);
    return false;
  }
  if (vm.ctor_symbol("T").has_value()) {
    return false;
  }
  return true;
}

bool run_any_gensym_test() {
  hazar::VM vm{"\\any()\\any()"};
  std::vector<hazar::Value> ast;
  vm.reader.read(vm, ast);
  std::vector<hazar::Value> emissions;
  (void)hazar::vm::eval::evaluate(vm, ast, emissions);
  if (emissions.size() != 2 || !emissions[0].is_symbol() || !emissions[1].is_symbol()) {
    return false;
  }
  const std::string first(vm.symbol_name(emissions[0].symbol));
  const std::string second(vm.symbol_name(emissions[1].symbol));
  if (first.rfind("any", 0) != 0 || second.rfind("any", 0) != 0) {
    return false;
  }
  return std::stoull(second.substr(3)) == std::stoull(first.substr(3)) + 1;
}

}

int main() {
  std::size_t passed = 0;
  std::size_t failed = 0;
  for (const auto& test : {run_quote_macro_test, run_function_capture_test, run_declare_over_test,
                           run_runtime_type_macro_test, run_any_gensym_test}) {
    if (test()) {
      ++passed;
    } else {
      ++failed;
    }
  }
  if (failed > 0) {
    std::cerr << failed << " test(s) failed\n";
    return 1;
  }
  std::cout << passed << " test(s) passed\n";
  return 0;
}
