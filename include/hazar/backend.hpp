#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <ostream>
#include <span>
#include <string_view>
#include <unordered_map>

#include <hazar/value.hpp>

namespace hazar {

struct VM;
struct Backend;

using BackendHandler = std::function<void(Backend&, VM&, const Value&, std::ostream&)>;

struct Backend {
  static constexpr std::size_t value_type_count = static_cast<std::size_t>(ValueType::ARRAY) + 1;

  std::array<std::optional<BackendHandler>, value_type_count> value_handlers;
  std::unordered_map<SymbolId, BackendHandler> constructor_handlers;
  BackendHandler default_handler;

  void set_value_handler(ValueType type, BackendHandler handler);
  void set_constructor_handler(SymbolId constructor, BackendHandler handler);
  void set_constructor_handler(VM& vm, std::string_view name, BackendHandler handler);
  void set_default_handler(BackendHandler handler);

  void convert(VM& vm, std::span<const Value> values, std::ostream& out);
  void convert_value(VM& vm, const Value& value, std::ostream& out);
};

Backend make_html_backend(VM& vm);

}
