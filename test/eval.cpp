#include <hazar/value.hpp>
#include <hazar/vm.hpp>
#include <hazar/vm/eval.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string read_file(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

bool ends_with(std::string_view value, std::string_view suffix) {
  return value.size() >= suffix.size() && value.substr(value.size() - suffix.size()) == suffix;
}

}

int main(int argc, char** argv) {
  const std::filesystem::path cases_dir =
      argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("test/eval_cases");
  std::vector<std::filesystem::path> cases;
  if (!std::filesystem::exists(cases_dir)) {
    std::cerr << "cases directory not found: " << cases_dir << '\n';
    return 1;
  }
  for (const auto& entry : std::filesystem::directory_iterator(cases_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (ends_with(name, "_expected")) {
      continue;
    }
    cases.push_back(entry.path());
  }
  std::sort(cases.begin(), cases.end());

  std::size_t failures = 0;
  for (const auto& path : cases) {
    const std::string name = path.filename().string();
    const std::filesystem::path expected_path = path.string() + "_expected";
    if (!std::filesystem::exists(expected_path)) {
      std::cerr << name << ": missing expected file\n";
      ++failures;
      continue;
    }
    const std::string input = read_file(path);
    const std::string expected = read_file(expected_path);
    hazar::VM vm{std::string(input)};
    std::vector<hazar::Value> ast;
    vm.reader.read(vm, ast);
    std::vector<hazar::Value> emissions;
    (void)hazar::vm::eval::evaluate(vm, ast, emissions);
    std::ostringstream actual;
    hazar::pretty_print(emissions, vm.symbols(), actual);
    if (actual.str() != expected) {
      std::cerr << name << ": mismatch\n";
      std::cerr << "--- expected ---\n"
                << expected << "--- actual ---\n"
                << actual.str() << "----------------\n";
      ++failures;
    }
  }
  if (failures > 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << cases.size() << " test(s) passed\n";
  return 0;
}
