#include <hazar/reader.hpp>
#include <hazar/value.hpp>
#include <hazar/vm.hpp>
#include <hazar/vm/eval.hpp>

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

bool read_file(const char* path, std::string& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return true;
}

std::string read_stdin() {
  const std::string input((std::istreambuf_iterator<char>(std::cin)),
                          std::istreambuf_iterator<char>());
  return input;
}

}

int main(int argc, char** argv) {
  if (argc > 3) {
    std::cerr << "usage: hazarc [file [-l]]\n";
    return 1;
  }
  bool show_locations = false;
  std::string input;
  if (argc >= 2) {
    if (argc == 3) {
      if (std::string_view(argv[2]) != "-l") {
        std::cerr << "usage: hazarc [file [-l]]\n";
        return 1;
      }
      show_locations = true;
    }
    if (!read_file(argv[1], input)) {
      std::cerr << "failed to read file: " << argv[1] << '\n';
      return 1;
    }
  } else {
    input = read_stdin();
  }
  hazar::VM vm(std::move(input));
  std::vector<hazar::Value> ast;
  vm.reader.read(vm, ast);
  std::vector<hazar::Value> emissions;
  (void)hazar::vm::eval::evaluate(vm, ast, emissions);
  hazar::pretty_print(emissions, vm.symbols(), std::cout, show_locations, vm.reader.source_text());
  return 0;
}
