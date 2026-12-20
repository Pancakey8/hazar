#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <hazar/function.hpp>
#include <hazar/radix.hpp>
#include <hazar/reader.hpp>
#include <hazar/value.hpp>

namespace hazar {

struct ReadingHandler {
  bool allow_inline = false;
  Function handler;
};

struct VM {
  Heap heap;
  std::vector<Value> stack;
  std::unordered_map<std::string, Value> variables;
  std::unordered_map<std::string, Function> functions;
  std::unordered_map<std::string, std::uint32_t> ctors;
  RadixTree<Function> wrap_escapes;
  RadixTree<ReadingHandler> read_escapes;
  Reader reader;

  explicit VM(std::string source);

  bool define_function(std::string_view name, Function function);
  std::optional<std::uint32_t> define_ctor(std::string_view name);
  std::optional<std::uint32_t> ctor_kind(std::string_view name) const;

private:
  std::uint32_t next_ctor_kind = 0;
};

}
