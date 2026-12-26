#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <hazar/value.hpp>

namespace hazar::pipeline {

inline constexpr std::uint32_t no_parent = 0xffffffffu;

struct ValueRecord {
  std::uint32_t parent = no_parent;
  ValueType type = ValueType::NIL;
  bool has_source = false;
  std::uint32_t source_start = 0;
  std::uint32_t source_end = 0;
  std::string constructor;
  std::string pretty;
  std::string text;
  std::vector<std::uint32_t> children;
};

struct Result {
  std::string html;
  std::vector<ValueRecord> values;
  std::vector<std::uint32_t> roots;
};

Result run(std::string_view source);
std::string to_json(const Result& result);

}
