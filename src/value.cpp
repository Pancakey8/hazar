#include <hazar/value.hpp>

#include <cassert>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

namespace hazar {

static_assert(std::is_trivially_copyable_v<Value>);
static_assert(std::is_standard_layout_v<GCHeader>);
static_assert(std::is_standard_layout_v<String>);
static_assert(std::is_standard_layout_v<Object>);
static_assert(alignof(Object) >= alignof(Value));

Value Value::nil(SourceLocation location) {
  Value value;
  value.type = ValueType::NIL;
  value.integer = 0;
  value.source = location;
  return value;
}

Value Value::from_bool(bool input, SourceLocation location) {
  Value value;
  value.type = ValueType::BOOL;
  value.boolean = input;
  value.source = location;
  return value;
}

Value Value::from_int(std::int64_t input, SourceLocation location) {
  Value value;
  value.type = ValueType::INT;
  value.integer = input;
  value.source = location;
  return value;
}

Value Value::from_float(double input, SourceLocation location) {
  Value value;
  value.type = ValueType::FLOAT;
  value.floating = input;
  value.source = location;
  return value;
}

Value Value::from_string(String* input, SourceLocation location) {
  Value value;
  value.type = ValueType::STRING;
  value.string = input;
  value.source = location;
  return value;
}

Value Value::from_object(Object* input, SourceLocation location) {
  Value value;
  value.type = ValueType::OBJECT;
  value.object = input;
  value.source = location;
  return value;
}

bool Value::is_nil() const { return type == ValueType::NIL; }
bool Value::is_bool() const { return type == ValueType::BOOL; }
bool Value::is_int() const { return type == ValueType::INT; }
bool Value::is_float() const { return type == ValueType::FLOAT; }
bool Value::is_string() const { return type == ValueType::STRING; }
bool Value::is_object() const { return type == ValueType::OBJECT; }

String* String::create(std::string_view value) {
  void* storage = ::operator new(sizeof(String) + value.size());
  auto* result = new (storage) String{
      GCHeader{false, GcType::STRING, nullptr},
      value.size(),
      value.size(),
  };
  if (!value.empty()) {
    std::memcpy(result->data(), value.data(), value.size());
  }
  return result;
}

char* String::data() { return reinterpret_cast<char*>(this + 1); }

const char* String::data() const { return reinterpret_cast<const char*>(this + 1); }

std::string_view String::view() const { return std::string_view(data(), length); }

Object* Object::create(std::uint32_t ctor_type, std::uint32_t field_count) {
  void* storage =
      ::operator new(sizeof(Object) + sizeof(Value) * static_cast<std::size_t>(field_count));
  auto* result =
      new (storage) Object{GCHeader{false, GcType::OBJECT, nullptr}, ctor_type, field_count};
  for (Value& field : result->fields()) {
    std::construct_at(&field, Value::nil());
  }
  return result;
}

std::span<Value> Object::fields() {
  auto* base = reinterpret_cast<Value*>(this + 1);
  return std::span<Value>(base, static_cast<std::size_t>(field_count));
}

std::span<const Value> Object::fields() const {
  const auto* base = reinterpret_cast<const Value*>(this + 1);
  return std::span<const Value>(base, static_cast<std::size_t>(field_count));
}

Heap::~Heap() {
  GCHeader* current = head;
  while (current != nullptr) {
    GCHeader* next = current->next;
    ::operator delete(current);
    current = next;
  }
}

void Heap::register_header(GCHeader* header) {
  assert(header != nullptr);
  assert(header->next == nullptr);
  header->next = head;
  head = header;
}

String* Heap::allocate_string(std::string_view value) {
  String* result = String::create(value);
  register_header(&result->header);
  return result;
}

Object* Heap::allocate_object(std::uint32_t ctor_type, std::uint32_t field_count) {
  Object* result = Object::create(ctor_type, field_count);
  register_header(&result->header);
  return result;
}

}
