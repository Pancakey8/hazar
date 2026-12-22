#include <hazar/value.hpp>

#include <cassert>
#include <charconv>
#include <cstring>
#include <memory>
#include <new>
#include <system_error>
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

Value Value::from_symbol(SymbolId input, SourceLocation location) {
  Value value;
  value.type = ValueType::SYMBOL;
  value.symbol = input;
  value.source = location;
  return value;
}

Value Value::from_prototype(Prototype* input, SourceLocation location) {
  Value value;
  value.type = ValueType::PROTOTYPE;
  value.prototype = input;
  value.source = location;
  return value;
}

Value Value::from_closure(Closure* input, SourceLocation location) {
  Value value;
  value.type = ValueType::CLOSURE;
  value.closure = input;
  value.source = location;
  return value;
}

bool Value::is_nil() const { return type == ValueType::NIL; }
bool Value::is_bool() const { return type == ValueType::BOOL; }
bool Value::is_int() const { return type == ValueType::INT; }
bool Value::is_float() const { return type == ValueType::FLOAT; }
bool Value::is_string() const { return type == ValueType::STRING; }
bool Value::is_object() const { return type == ValueType::OBJECT; }
bool Value::is_symbol() const { return type == ValueType::SYMBOL; }
bool Value::is_prototype() const { return type == ValueType::PROTOTYPE; }
bool Value::is_closure() const { return type == ValueType::CLOSURE; }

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

Object* Object::create(SymbolId symbol, std::uint32_t field_count) {
  void* storage =
      ::operator new(sizeof(Object) + sizeof(Value) * static_cast<std::size_t>(field_count));
  auto* result =
      new (storage) Object{GCHeader{false, GcType::OBJECT, nullptr}, symbol, field_count};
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

void* Buffer::data() { return this + 1; }

const void* Buffer::data() const { return this + 1; }

std::span<Value> Prototype::text() {
  auto* base = reinterpret_cast<Value*>(this + 1);
  return std::span<Value>(base, static_cast<std::size_t>(text_count));
}

std::span<const Value> Prototype::text() const {
  const auto* base = reinterpret_cast<const Value*>(this + 1);
  return std::span<const Value>(base, static_cast<std::size_t>(text_count));
}

std::span<Capture> Prototype::capture_list() {
  auto* base = static_cast<Capture*>(captures->data());
  return std::span<Capture>(base, static_cast<std::size_t>(capture_count));
}

std::span<const Capture> Prototype::capture_list() const {
  const auto* base = static_cast<const Capture*>(captures->data());
  return std::span<const Capture>(base, static_cast<std::size_t>(capture_count));
}

bool Upvalue::is_open() const { return location != &closed; }

Value& Upvalue::value() { return *location; }

const Value& Upvalue::value() const { return *location; }

void Upvalue::close() {
  if (is_open()) {
    closed = *location;
    location = &closed;
  }
}

std::span<Value> Closure::text() {
  auto* base = reinterpret_cast<Value*>(this + 1);
  return std::span<Value>(base, static_cast<std::size_t>(text_count));
}

std::span<const Value> Closure::text() const {
  const auto* base = reinterpret_cast<const Value*>(this + 1);
  return std::span<const Value>(base, static_cast<std::size_t>(text_count));
}

std::span<Upvalue*> Closure::captures() {
  auto* base = static_cast<Upvalue**>(upvalues->data());
  return std::span<Upvalue*>(base, static_cast<std::size_t>(capture_count));
}

std::span<Upvalue* const> Closure::captures() const {
  const auto* base = static_cast<Upvalue* const*>(upvalues->data());
  return std::span<Upvalue* const>(base, static_cast<std::size_t>(capture_count));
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

Object* Heap::allocate_object(SymbolId symbol, std::uint32_t field_count) {
  Object* result = Object::create(symbol, field_count);
  register_header(&result->header);
  return result;
}

Buffer* Heap::allocate_buffer(std::size_t size) {
  void* storage = ::operator new(sizeof(Buffer) + size);
  auto* result = new (storage) Buffer{GCHeader{false, GcType::BUFFER, nullptr}};
  register_header(&result->header);
  return result;
}

Prototype* Heap::allocate_prototype(std::uint32_t capture_count, std::span<const Value> text) {
  void* storage =
      ::operator new(sizeof(Prototype) + sizeof(Value) * static_cast<std::size_t>(text.size()));
  auto* result = new (storage) Prototype{GCHeader{false, GcType::PROTOTYPE, nullptr}, capture_count,
                                         nullptr, static_cast<std::uint32_t>(text.size())};
  for (std::size_t i = 0; i < text.size(); ++i) {
    std::construct_at(&result->text()[i], text[i]);
  }
  result->captures = allocate_buffer(sizeof(Capture) * static_cast<std::size_t>(capture_count));
  register_header(&result->header);
  return result;
}

Closure* Heap::allocate_closure(std::uint32_t capture_count, std::span<const Value> text) {
  void* storage =
      ::operator new(sizeof(Closure) + sizeof(Value) * static_cast<std::size_t>(text.size()));
  auto* result = new (storage) Closure{GCHeader{false, GcType::CLOSURE, nullptr}, capture_count,
                                       nullptr, static_cast<std::uint32_t>(text.size())};
  for (std::size_t i = 0; i < text.size(); ++i) {
    std::construct_at(&result->text()[i], text[i]);
  }
  result->upvalues = allocate_buffer(sizeof(Upvalue*) * static_cast<std::size_t>(capture_count));
  register_header(&result->header);
  return result;
}

namespace {

void write_escaped_string(std::string_view value, std::ostream& out) {
  out.put('"');
  for (const char raw : value) {
    const auto c = static_cast<unsigned char>(raw);
    switch (c) {
    case '\\':
      out << "\\\\";
      break;
    case '"':
      out << "\\\"";
      break;
    case '\n':
      out << "\\n";
      break;
    case '\r':
      out << "\\r";
      break;
    case '\t':
      out << "\\t";
      break;
    default:
      if (c < 0x20 || c == 0x7F) {
        char buffer[8];
        const auto result =
            std::to_chars(buffer, buffer + sizeof(buffer), static_cast<std::uint32_t>(c), 16);
        out << "\\u(";
        out.write(buffer, static_cast<std::streamsize>(result.ptr - buffer));
        out.put(')');
      } else {
        out.put(static_cast<char>(c));
      }
      break;
    }
  }
  out.put('"');
}

void write_float(double value, std::ostream& out) {
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  if (result.ec != std::errc()) {
    out << value;
    return;
  }
  const std::string_view text(buffer, static_cast<std::size_t>(result.ptr - buffer));
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  if (text.find_first_of(".eEnNiI") == std::string_view::npos) {
    out << ".0";
  }
}

void write_location(SourceLocation location, std::string_view source, std::ostream& out) {
  std::size_t start = location.start;
  if (start > source.size()) {
    start = source.size();
  }
  std::size_t length = location.offset;
  if (length > source.size() - start) {
    length = source.size() - start;
  }
  const std::uint64_t end = static_cast<std::uint64_t>(location.start) + location.offset;
  out << " \x1b[2m[" << location.source_id << ':' << location.start << ".." << end << ' ';
  write_escaped_string(std::string_view(source).substr(start, length), out);
  out << "]\x1b[0m";
}

void write_value(const Value& value, std::span<const std::string> symbol_names, std::ostream& out,
                 bool show_locations, std::string_view source) {
  switch (value.type) {
  case ValueType::NIL:
    out << "\\nil";
    break;
  case ValueType::BOOL:
    out << (value.boolean ? "\\true" : "\\false");
    break;
  case ValueType::INT:
    out << value.integer;
    break;
  case ValueType::FLOAT:
    write_float(value.floating, out);
    break;
  case ValueType::STRING:
    if (value.string == nullptr) {
      out << "\"\"";
    } else {
      write_escaped_string(value.string->view(), out);
    }
    break;
  case ValueType::SYMBOL:
    out << "\\sym(";
    if (value.symbol < symbol_names.size()) {
      out << symbol_names[value.symbol];
    } else {
      out << "<unknown:" << value.symbol << '>';
    }
    out << ')';
    break;
  case ValueType::PROTOTYPE:
    out << "\\prototype(" << (value.prototype == nullptr ? 0 : value.prototype->capture_count)
        << ")";
    break;
  case ValueType::CLOSURE:
    out << "\\closure(" << (value.closure == nullptr ? 0 : value.closure->capture_count) << ')';
    break;
  case ValueType::OBJECT:
    if (value.object == nullptr) {
      out << "\\<null>";
      break;
    }
    out.put('\\');
    if (value.object->ctor_symbol < symbol_names.size()) {
      out << symbol_names[value.object->ctor_symbol];
    } else {
      out << "<unknown:" << value.object->ctor_symbol << '>';
    }
    out.put('(');
    {
      bool first = true;
      for (const Value& field : value.object->fields()) {
        if (!first) {
          out << ", ";
        }
        first = false;
        write_value(field, symbol_names, out, show_locations, source);
      }
    }
    out.put(')');
    break;
  }
  if (show_locations) {
    write_location(value.source, source, out);
  }
}

}

void pretty_print(const std::vector<Value>& values, std::span<const std::string> symbol_names,
                  std::ostream& out, bool show_locations, std::string_view source) {
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      out.put('\n');
    }
    write_value(values[i], symbol_names, out, show_locations, source);
  }
  if (!values.empty()) {
    out.put('\n');
  }
}

}
