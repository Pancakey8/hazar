#include <hazar/pipeline.hpp>

#include <hazar/backend.hpp>
#include <hazar/utf8.hpp>
#include <hazar/vm.hpp>
#include <hazar/vm/eval.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace hazar::pipeline {
namespace {

constexpr std::size_t max_depth = 32;

const char* type_name(ValueType type) {
  switch (type) {
  case ValueType::NIL:
    return "nil";
  case ValueType::BOOL:
    return "bool";
  case ValueType::INT:
    return "int";
  case ValueType::FLOAT:
    return "float";
  case ValueType::STRING:
    return "string";
  case ValueType::OBJECT:
    return "object";
  case ValueType::SYMBOL:
    return "symbol";
  case ValueType::CLOSURE:
    return "closure";
  case ValueType::ARRAY:
    return "array";
  case ValueType::CHAR:
    return "char";
  }
  return "unknown";
}

std::string pretty_value(const VM& vm, const Value& value) {
  std::vector<Value> values{value};
  std::ostringstream out;
  pretty_print(values, vm.symbols(), out);
  std::string text = out.str();
  if (!text.empty() && text.back() == '\n') {
    text.pop_back();
  }
  return text;
}

void apply_source(const Value& value, std::string_view source, ValueRecord& record) {
  if (value.source.source_id != 0 || value.source.offset == 0) {
    return;
  }
  const std::uint64_t raw_start = value.source.start;
  const std::uint64_t raw_end = raw_start + value.source.offset;
  const std::uint64_t limit = source.size();
  const auto start = static_cast<std::uint32_t>(std::min(raw_start, limit));
  const auto end = static_cast<std::uint32_t>(std::min(raw_end, limit));
  if (end <= start) {
    return;
  }
  record.has_source = true;
  record.source_start = start;
  record.source_end = end;
}

struct Identity {
  ValueType type = ValueType::NIL;
  const void* pointer = nullptr;

  bool operator==(const Identity& other) const {
    return type == other.type && pointer == other.pointer;
  }
};

struct IdentityHash {
  std::size_t operator()(const Identity& identity) const {
    const auto pointer = reinterpret_cast<std::uintptr_t>(identity.pointer);
    return std::hash<std::uintptr_t>{}(pointer) ^
           (std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(identity.type)) << 1u);
  }
};

bool identity_of(const Value& value, Identity& out) {
  if (value.is_object() && value.object != nullptr) {
    out = Identity{ValueType::OBJECT, value.object};
    return true;
  }
  if (value.is_array() && value.array != nullptr) {
    out = Identity{ValueType::ARRAY, value.array};
    return true;
  }
  return false;
}

class Serializer {
public:
  Serializer(const VM& vm_ref, std::string_view source_ref, Result& result_ref)
      : vm(vm_ref), source(source_ref), result(result_ref) {}

  void append_root(const Value& value) {
    const std::uint32_t index = append(value, no_parent, 0);
    result.roots.push_back(index);
  }

private:
  const VM& vm;
  std::string_view source;
  Result& result;
  std::unordered_set<Identity, IdentityHash> path;

  std::uint32_t append(const Value& value, std::uint32_t parent, std::size_t depth) {
    const std::uint32_t index = static_cast<std::uint32_t>(result.values.size());
    result.values.emplace_back();
    ValueRecord& record = result.values.back();
    record.parent = parent;
    record.type = value.type;
    apply_source(value, source, record);
    if (value.is_string() && value.string != nullptr) {
      record.text = std::string(value.string->view());
    }
    if (value.is_char() && utf8::is_scalar(value.character)) {
      record.text = utf8::encode(value.character);
    }
    if (value.is_object() && value.object != nullptr) {
      record.constructor = std::string(vm.symbol_name(value.object->ctor_symbol));
    }
    record.pretty = pretty_value(vm, value);

    Identity identity;
    const bool tracked = identity_of(value, identity);
    if (tracked) {
      path.insert(identity);
    }
    if (depth < max_depth) {
      append_children(value, index, depth);
    }
    if (tracked) {
      path.erase(identity);
    }
    return index;
  }

  void append_children(const Value& value, std::uint32_t parent, std::size_t depth) {
    if (value.is_object() && value.object != nullptr) {
      for (const Value& field : value.object->fields()) {
        append_child(field, parent, depth);
      }
      return;
    }
    if (value.is_array() && value.array != nullptr) {
      for (const Value& element : value.array->elements()) {
        append_child(element, parent, depth);
      }
    }
  }

  void append_child(const Value& value, std::uint32_t parent, std::size_t depth) {
    Identity identity;
    if (identity_of(value, identity) && path.contains(identity)) {
      return;
    }
    const std::uint32_t index = append(value, parent, depth + 1);
    result.values[parent].children.push_back(index);
  }
};

void write_escaped_json(std::string_view text, std::string& out) {
  static constexpr std::array<char, 16> hex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                               '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  for (const char raw : text) {
    const auto byte = static_cast<unsigned char>(raw);
    switch (byte) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    default:
      if (byte < 0x20) {
        out += "\\u00";
        out.push_back(hex[byte >> 4u]);
        out.push_back(hex[byte & 0x0fu]);
      } else {
        out.push_back(raw);
      }
      break;
    }
  }
}

void write_string(std::string_view text, std::string& out) {
  out.push_back('"');
  write_escaped_json(text, out);
  out.push_back('"');
}

void write_children(const std::vector<std::uint32_t>& children, std::string& out) {
  out.push_back('[');
  for (std::size_t index = 0; index < children.size(); ++index) {
    if (index > 0) {
      out.push_back(',');
    }
    out += std::to_string(children[index]);
  }
  out.push_back(']');
}

void write_record(const ValueRecord& record, std::string& out) {
  out += "{\"parent\":";
  out += std::to_string(record.parent);
  out += ",\"type\":";
  write_string(type_name(record.type), out);
  out += ",\"has_source\":";
  out += record.has_source ? "true" : "false";
  out += ",\"source_start\":";
  out += std::to_string(record.source_start);
  out += ",\"source_end\":";
  out += std::to_string(record.source_end);
  out += ",\"constructor\":";
  write_string(record.constructor, out);
  out += ",\"pretty\":";
  write_string(record.pretty, out);
  out += ",\"text\":";
  write_string(record.text, out);
  out += ",\"children\":";
  write_children(record.children, out);
  out.push_back('}');
}

}

Result run(std::string_view source) {
  VM vm{std::string(source)};
  std::vector<Value> ast;
  GCRoot ast_root(vm.heap, &ast);
  vm.read(ast);
  std::vector<Value> emissions;
  GCRoot emissions_root(vm.heap, &emissions);
  (void)vm::eval::evaluate(vm, ast, emissions);

  Result result;
  Backend backend = make_html_backend(vm);
  std::ostringstream html;
  backend.convert(vm, emissions, html);
  result.html = html.str();

  Serializer serializer(vm, source, result);
  for (const Value& emission : emissions) {
    serializer.append_root(emission);
  }
  return result;
}

std::string to_json(const Result& result) {
  std::string out;
  out += "{\"html\":";
  write_string(result.html, out);
  out += ",\"values\":[";
  for (std::size_t index = 0; index < result.values.size(); ++index) {
    if (index > 0) {
      out.push_back(',');
    }
    write_record(result.values[index], out);
  }
  out += "],\"roots\":";
  write_children(result.roots, out);
  out.push_back('}');
  return out;
}

}
