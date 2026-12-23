#include <hazar/value.hpp>
#include <hazar/vm.hpp>
#include <hazar/vm/eval.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string_view name) {
  if (!condition) {
    std::cerr << name << ": failed\n";
    ++failures;
  }
}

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

void test_unreachable_swept() {
  hazar::Heap heap;
  heap.set_gc_threshold(static_cast<std::size_t>(-1));
  (void)heap.allocate_string("temporary");
  check(heap.live_allocations() == 1, "allocation counted");
  heap.collect();
  check(heap.live_allocations() == 0, "unreachable allocation swept");
  check(heap.collection_count() == 1, "collection counted");
}

void test_root_keeps_value() {
  hazar::Heap heap;
  heap.set_gc_threshold(static_cast<std::size_t>(-1));
  {
    hazar::GCRoot root(heap);
    hazar::String* kept = heap.allocate_string("kept");
    root.set(hazar::Value::from_string(kept));
    for (int i = 0; i < 8; ++i) {
      (void)heap.allocate_string("garbage");
    }
    heap.collect();
    check(heap.live_allocations() == 1, "rooted value kept");
    check(root.value().string == kept, "rooted value unchanged");
  }
  heap.collect();
  check(heap.live_allocations() == 0, "released root swept");
}

void test_cycle_and_fields() {
  hazar::Heap heap;
  heap.set_gc_threshold(static_cast<std::size_t>(-1));
  hazar::GCRoot root(heap);
  hazar::Object* first = heap.allocate_object(0, 1);
  root.set(hazar::Value::from_object(first));
  hazar::Object* second = heap.allocate_object(1, 1);
  first->fields()[0] = hazar::Value::from_object(second);
  second->fields()[0] = hazar::Value::from_object(first);
  heap.collect();
  check(heap.live_allocations() == 2, "reachable cycle kept");
  root.set(hazar::Value::nil());
  heap.collect();
  check(heap.live_allocations() == 0, "unreachable cycle swept");
}

void test_automatic_collection() {
  hazar::Heap heap;
  heap.set_gc_threshold(4);
  hazar::GCRoot root(heap);
  hazar::String* kept = heap.allocate_string("kept");
  root.set(hazar::Value::from_string(kept));
  for (int i = 0; i < 32; ++i) {
    (void)heap.allocate_string("garbage");
  }
  check(heap.collection_count() > 0, "automatic collection triggered");
  check(heap.live_allocations() <= 5, "automatic collection bounded heap");
  root.set(hazar::Value::nil());
  heap.collect();
  check(heap.live_allocations() == 0, "automatic collection leaves nothing");
}

void test_span_root() {
  hazar::Heap heap;
  heap.set_gc_threshold(static_cast<std::size_t>(-1));
  std::vector<hazar::Value> values;
  {
    hazar::GCRoot root(heap, &values);
    values.push_back(hazar::Value::from_string(heap.allocate_string("first")));
    values.push_back(hazar::Value::from_string(heap.allocate_string("second")));
    heap.collect();
    check(heap.live_allocations() == 2, "vector root keeps values");
  }
  heap.collect();
  check(heap.live_allocations() == 0, "vector root release swept");
}

void test_array_gc() {
  hazar::Heap heap;
  heap.set_gc_threshold(static_cast<std::size_t>(-1));
  hazar::GCRoot root(heap);
  hazar::Array* array = heap.allocate_array(0);
  root.set(hazar::Value::from_array(array));
  heap.array_reserve(*array, 4);
  array->slots()[0] = hazar::Value::from_string(heap.allocate_string("kept"));
  array->length = 1;
  heap.collect();
  check(heap.live_allocations() >= 3, "array elements kept");
  check(array->elements()[0].is_string(), "array element readable");
  root.set(hazar::Value::nil());
  heap.collect();
  check(heap.live_allocations() == 0, "array swept");
}

void test_stress_eval(const std::filesystem::path& cases_dir) {
  if (!std::filesystem::exists(cases_dir)) {
    check(false, "eval cases directory exists");
    return;
  }
  std::vector<std::filesystem::path> cases;
  for (const auto& entry : std::filesystem::directory_iterator(cases_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (!ends_with(name, "_expected")) {
      cases.push_back(entry.path());
    }
  }
  std::sort(cases.begin(), cases.end());
  for (const auto& path : cases) {
    const std::filesystem::path expected_path = path.string() + "_expected";
    if (!std::filesystem::exists(expected_path)) {
      continue;
    }
    const std::string input = read_file(path);
    const std::string expected = read_file(expected_path);
    hazar::VM vm{std::string(input)};
    vm.heap.set_gc_threshold(1);
    std::vector<hazar::Value> ast;
    vm.reader.read(vm, ast);
    std::vector<hazar::Value> emissions;
    (void)hazar::vm::eval::evaluate(vm, ast, emissions);
    std::ostringstream actual;
    hazar::pretty_print(emissions, vm.symbols(), actual);
    if (actual.str() != expected) {
      std::cerr << path.filename().string() << ": mismatch under GC stress\n";
      std::cerr << "--- expected ---\n"
                << expected << "--- actual ---\n"
                << actual.str() << "----------------\n";
      ++failures;
    }
  }
}

void test_stress_reader(const std::filesystem::path& cases_dir) {
  if (!std::filesystem::exists(cases_dir)) {
    check(false, "reader cases directory exists");
    return;
  }
  std::vector<std::filesystem::path> cases;
  for (const auto& entry : std::filesystem::directory_iterator(cases_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (!ends_with(name, "_expected")) {
      cases.push_back(entry.path());
    }
  }
  std::sort(cases.begin(), cases.end());
  for (const auto& path : cases) {
    const std::filesystem::path expected_path = path.string() + "_expected";
    if (!std::filesystem::exists(expected_path)) {
      continue;
    }
    const std::string input = read_file(path);
    const std::string expected = read_file(expected_path);
    hazar::VM vm{std::string(input)};
    vm.heap.set_gc_threshold(1);
    std::vector<hazar::Value> emissions;
    vm.reader.read(vm, emissions);
    std::ostringstream actual;
    hazar::pretty_print(emissions, vm.symbols(), actual);
    if (actual.str() != expected) {
      std::cerr << path.filename().string() << ": mismatch under GC stress\n";
      std::cerr << "--- expected ---\n"
                << expected << "--- actual ---\n"
                << actual.str() << "----------------\n";
      ++failures;
    }
  }
}

}

int main(int argc, char** argv) {
  test_unreachable_swept();
  test_root_keeps_value();
  test_cycle_and_fields();
  test_automatic_collection();
  test_span_root();
  test_array_gc();
  const std::filesystem::path eval_dir =
      argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("test/eval_cases");
  const std::filesystem::path reader_dir =
      argc > 2 ? std::filesystem::path(argv[2]) : std::filesystem::path("test/reader_cases");
  test_stress_eval(eval_dir);
  test_stress_reader(reader_dir);
  if (failures > 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "gc tests passed\n";
  return 0;
}
