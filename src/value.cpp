#include <hazar/value.hpp>

#include <hazar/utf8.hpp>

#include <cassert>
#include <charconv>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <sstream>
#include <system_error>
#include <type_traits>
#include <unordered_set>
#include <utility>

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

Value Value::from_closure(Closure* input, SourceLocation location) {
  Value value;
  value.type = ValueType::CLOSURE;
  value.closure = input;
  value.source = location;
  return value;
}

Value Value::from_array(Array* input, SourceLocation location) {
  Value value;
  value.type = ValueType::ARRAY;
  value.array = input;
  value.source = location;
  return value;
}

Value Value::from_char(char32_t input, SourceLocation location) {
  assert(utf8::is_scalar(input));
  Value value;
  value.type = ValueType::CHAR;
  value.character = input;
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
bool Value::is_closure() const { return type == ValueType::CLOSURE; }
bool Value::is_array() const { return type == ValueType::ARRAY; }
bool Value::is_char() const { return type == ValueType::CHAR; }

namespace {

bool is_number(const Value& value) { return value.is_int() || value.is_float(); }

double as_double(const Value& value) {
  return value.is_float() ? value.floating : static_cast<double>(value.integer);
}

}

bool values_equal(const Value& left, const Value& right) {
  if (is_number(left) || is_number(right)) {
    if (!is_number(left) || !is_number(right)) {
      return false;
    }
    if (left.is_float() || right.is_float()) {
      return as_double(left) == as_double(right);
    }
    return left.integer == right.integer;
  }
  if (left.type != right.type) {
    return false;
  }
  switch (left.type) {
  case ValueType::NIL:
    return true;
  case ValueType::BOOL:
    return left.boolean == right.boolean;
  case ValueType::STRING:
    if (left.string == nullptr || right.string == nullptr) {
      return left.string == right.string;
    }
    return left.string->view() == right.string->view();
  case ValueType::SYMBOL:
    return left.symbol == right.symbol;
  case ValueType::OBJECT:
    return left.object == right.object;
  case ValueType::CLOSURE:
    return left.closure == right.closure;
  case ValueType::ARRAY:
    return left.array == right.array;
  case ValueType::CHAR:
    return left.character == right.character;
  case ValueType::INT:
  case ValueType::FLOAT:
    return false;
  }
  return false;
}

ValueOrder compare_values(const Value& left, const Value& right) {
  if (is_number(left) && is_number(right)) {
    if (left.is_float() || right.is_float()) {
      const double a = as_double(left);
      const double b = as_double(right);
      if (a < b) {
        return ValueOrder::LESS;
      }
      if (a > b) {
        return ValueOrder::GREATER;
      }
      if (a == b) {
        return ValueOrder::EQUAL;
      }
      return ValueOrder::INCOMPARABLE;
    }
    if (left.integer < right.integer) {
      return ValueOrder::LESS;
    }
    if (left.integer > right.integer) {
      return ValueOrder::GREATER;
    }
    return ValueOrder::EQUAL;
  }
  if (left.is_char() && right.is_char()) {
    if (left.character < right.character) {
      return ValueOrder::LESS;
    }
    if (left.character > right.character) {
      return ValueOrder::GREATER;
    }
    return ValueOrder::EQUAL;
  }
  if (left.is_string() && right.is_string() && left.string != nullptr && right.string != nullptr) {
    const int comparison = left.string->view().compare(right.string->view());
    if (comparison < 0) {
      return ValueOrder::LESS;
    }
    if (comparison > 0) {
      return ValueOrder::GREATER;
    }
    return ValueOrder::EQUAL;
  }
  return ValueOrder::INCOMPARABLE;
}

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

std::span<Value> Array::elements() {
  if (values == nullptr) {
    return {};
  }
  return std::span<Value>(static_cast<Value*>(values->data()), length);
}

std::span<const Value> Array::elements() const {
  if (values == nullptr) {
    return {};
  }
  return std::span<const Value>(static_cast<const Value*>(values->data()), length);
}

std::span<Value> Array::slots() {
  if (values == nullptr) {
    return {};
  }
  return std::span<Value>(static_cast<Value*>(values->data()), capacity);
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

std::span<WorkCapture> Closure::works() {
  if (work_captures == nullptr) {
    return {};
  }
  auto* base = static_cast<WorkCapture*>(work_captures->data());
  return std::span<WorkCapture>(base, static_cast<std::size_t>(work_capture_count));
}

std::span<const WorkCapture> Closure::works() const {
  if (work_captures == nullptr) {
    return {};
  }
  const auto* base = static_cast<const WorkCapture*>(work_captures->data());
  return std::span<const WorkCapture>(base, static_cast<std::size_t>(work_capture_count));
}

std::span<SymbolId> Closure::parameter_ids() {
  if (param_buffer == nullptr) {
    return {};
  }
  auto* base = static_cast<SymbolId*>(param_buffer->data());
  return std::span<SymbolId>(base, static_cast<std::size_t>(parameter_count));
}

std::span<const SymbolId> Closure::parameter_ids() const {
  if (param_buffer == nullptr) {
    return {};
  }
  const auto* base = static_cast<const SymbolId*>(param_buffer->data());
  return std::span<const SymbolId>(base, static_cast<std::size_t>(parameter_count));
}

Heap::~Heap() {
  GCHeader* current = head;
  while (current != nullptr) {
    GCHeader* next = current->next;
    ::operator delete(current);
    current = next;
  }
  head = nullptr;
  live_count = 0;
}

void Heap::set_root_marker(std::function<void(Heap&)> marker) { root_marker = std::move(marker); }

void Heap::add_root(GCRoot* root) {
  root->prev = nullptr;
  root->next = roots;
  if (roots != nullptr) {
    roots->prev = root;
  }
  roots = root;
}

void Heap::remove_root(GCRoot* root) {
  if (root->prev != nullptr) {
    root->prev->next = root->next;
  } else {
    roots = root->next;
  }
  if (root->next != nullptr) {
    root->next->prev = root->prev;
  }
  root->prev = nullptr;
  root->next = nullptr;
}

void Heap::maybe_collect() {
  if (collecting) {
    return;
  }
  if (threshold == 0 || allocations_since_collection >= threshold) {
    collect();
  }
}

void Heap::mark_value(const Value& value) {
  switch (value.type) {
  case ValueType::STRING:
    if (value.string != nullptr) {
      mark_header(&value.string->header);
    }
    break;
  case ValueType::OBJECT:
    if (value.object != nullptr) {
      mark_header(&value.object->header);
    }
    break;
  case ValueType::CLOSURE:
    if (value.closure != nullptr) {
      mark_header(&value.closure->header);
    }
    break;
  case ValueType::ARRAY:
    if (value.array != nullptr) {
      mark_header(&value.array->header);
    }
    break;
  case ValueType::CHAR:
    break;
  default:
    break;
  }
}

void Heap::mark_header(GCHeader* header_to_mark) {
  if (header_to_mark == nullptr || header_to_mark->mark) {
    return;
  }
  header_to_mark->mark = true;
  switch (header_to_mark->type) {
  case GcType::STRING:
    break;
  case GcType::OBJECT: {
    auto* object = reinterpret_cast<Object*>(header_to_mark);
    for (const Value& field : object->fields()) {
      mark_value(field);
    }
    break;
  }
  case GcType::BUFFER:
    break;
  case GcType::CLOSURE: {
    auto* closure = reinterpret_cast<Closure*>(header_to_mark);
    if (closure->upvalues != nullptr) {
      mark_header(&closure->upvalues->header);
      for (Upvalue* upvalue : closure->captures()) {
        if (upvalue != nullptr) {
          mark_value(upvalue->value());
        }
      }
    }
    if (closure->work_captures != nullptr) {
      mark_header(&closure->work_captures->header);
    }
    if (closure->param_buffer != nullptr) {
      mark_header(&closure->param_buffer->header);
    }
    for (const Value& text_value : closure->text()) {
      mark_value(text_value);
    }
    break;
  }
  case GcType::ARRAY: {
    auto* array = reinterpret_cast<Array*>(header_to_mark);
    if (array->values != nullptr) {
      mark_header(&array->values->header);
    }
    for (const Value& element : array->elements()) {
      mark_value(element);
    }
    break;
  }
  }
}

void Heap::collect() {
  if (collecting) {
    return;
  }
  collecting = true;
  for (GCHeader* current = head; current != nullptr; current = current->next) {
    current->mark = false;
  }
  for (GCRoot* root = roots; root != nullptr; root = root->next) {
    root->mark();
  }
  if (root_marker) {
    root_marker(*this);
  }
  sweep();
  ++collections;
  allocations_since_collection = 0;
  collecting = false;
}

void Heap::sweep() {
  GCHeader** link = &head;
  while (*link != nullptr) {
    GCHeader* current = *link;
    if (current->mark) {
      link = &current->next;
    } else {
      *link = current->next;
      ::operator delete(current);
      if (live_count > 0) {
        --live_count;
      }
    }
  }
}

void Heap::register_header(GCHeader* header) {
  assert(header != nullptr);
  assert(header->next == nullptr);
  header->next = head;
  head = header;
  ++live_count;
  ++allocations_since_collection;
}

String* Heap::allocate_string(std::string_view value) {
  maybe_collect();
  String* result = String::create(value);
  register_header(&result->header);
  return result;
}

Object* Heap::allocate_object(SymbolId symbol, std::uint32_t field_count) {
  maybe_collect();
  Object* result = Object::create(symbol, field_count);
  register_header(&result->header);
  return result;
}

Buffer* Heap::allocate_buffer(std::size_t size) {
  maybe_collect();
  void* storage = ::operator new(sizeof(Buffer) + size);
  auto* result = new (storage) Buffer{GCHeader{false, GcType::BUFFER, nullptr}};
  register_header(&result->header);
  return result;
}

Closure* Heap::allocate_closure(std::uint32_t capture_count, std::uint32_t work_capture_count,
                                std::span<const Value> text, std::uint32_t lower,
                                std::uint32_t upper, std::span<const SymbolId> parameter_ids,
                                RestKind rest_kind, SymbolId rest_symbol, ClosureKind kind,
                                SymbolId target_symbol) {
  maybe_collect();
  void* storage =
      ::operator new(sizeof(Closure) + sizeof(Value) * static_cast<std::size_t>(text.size()));
  auto* result = new (storage) Closure{GCHeader{false, GcType::CLOSURE, nullptr},
                                       capture_count,
                                       nullptr,
                                       work_capture_count,
                                       nullptr,
                                       static_cast<std::uint32_t>(text.size()),
                                       lower,
                                       upper,
                                       static_cast<std::uint32_t>(parameter_ids.size()),
                                       nullptr,
                                       rest_kind,
                                       rest_symbol,
                                       kind,
                                       target_symbol};
  for (std::size_t i = 0; i < text.size(); ++i) {
    std::construct_at(&result->text()[i], text[i]);
  }
  register_header(&result->header);
  GCRoot root(*this, &result->header);
  result->upvalues = allocate_buffer(sizeof(Upvalue*) * static_cast<std::size_t>(capture_count));
  for (Upvalue*& slot : result->captures()) {
    slot = nullptr;
  }
  result->work_captures =
      allocate_buffer(sizeof(WorkCapture) * static_cast<std::size_t>(work_capture_count));
  auto* works = static_cast<WorkCapture*>(result->work_captures->data());
  for (std::size_t i = 0; i < work_capture_count; ++i) {
    std::construct_at(&works[i], WorkCapture{});
  }
  if (!parameter_ids.empty()) {
    result->param_buffer = allocate_buffer(sizeof(SymbolId) * parameter_ids.size());
    auto* slots = static_cast<SymbolId*>(result->param_buffer->data());
    for (std::size_t i = 0; i < parameter_ids.size(); ++i) {
      std::construct_at(&slots[i], parameter_ids[i]);
    }
  }
  return result;
}

Array* Heap::allocate_array(std::size_t capacity) {
  maybe_collect();
  Buffer* values = nullptr;
  if (capacity > 0) {
    values = allocate_buffer(sizeof(Value) * capacity);
  }
  void* storage = ::operator new(sizeof(Array));
  auto* result = new (storage) Array{GCHeader{false, GcType::ARRAY, nullptr}, 0, capacity, values};
  register_header(&result->header);
  if (values != nullptr) {
    auto* elements = static_cast<Value*>(values->data());
    for (std::size_t i = 0; i < capacity; ++i) {
      std::construct_at(&elements[i], Value::nil());
    }
  }
  return result;
}

void Heap::array_reserve(Array& array, std::size_t minimum_capacity) {
  if (array.capacity >= minimum_capacity) {
    return;
  }
  const std::size_t max_capacity =
      (std::numeric_limits<std::size_t>::max() - sizeof(Buffer)) / sizeof(Value);
  std::size_t capacity = array.capacity == 0 ? 4 : array.capacity;
  while (capacity < minimum_capacity) {
    if (capacity > max_capacity / 2) {
      capacity = minimum_capacity;
      break;
    }
    capacity *= 2;
  }
  if (capacity > max_capacity) {
    capacity = max_capacity;
  }
  GCRoot root(*this, &array.header);
  Buffer* values = allocate_buffer(sizeof(Value) * capacity);
  auto* elements = static_cast<Value*>(values->data());
  for (std::size_t i = 0; i < capacity; ++i) {
    std::construct_at(&elements[i], i < array.length ? array.elements()[i] : Value::nil());
  }
  array.values = values;
  array.capacity = capacity;
}

std::size_t Heap::live_allocations() const { return live_count; }

std::size_t Heap::collection_count() const { return collections; }

void Heap::set_gc_threshold(std::size_t new_threshold) { threshold = new_threshold; }

std::size_t Heap::gc_threshold() const { return threshold; }

GCRoot::GCRoot(Heap& heap_ref, Value input) : heap(&heap_ref), kind(RootKind::VALUE) {
  value_storage = input;
  link(heap->roots);
}

GCRoot::GCRoot(Heap& heap_ref, Value* slot_ref)
    : heap(&heap_ref), kind(RootKind::SLOT), slot(slot_ref) {
  link(heap->roots);
}

GCRoot::GCRoot(Heap& heap_ref, GCHeader* header_ref)
    : heap(&heap_ref), kind(RootKind::HEADER), header(header_ref) {
  link(heap->roots);
}

GCRoot::GCRoot(Heap& heap_ref, std::vector<Value>* vector_ref)
    : heap(&heap_ref), kind(RootKind::VECTOR), vector(vector_ref) {
  link(heap->roots);
}

GCRoot::GCRoot(Heap& heap_ref, std::span<const Value> span_ref)
    : heap(&heap_ref), kind(RootKind::SPAN), span_data(span_ref.data()),
      span_size(span_ref.size()) {
  link(heap->roots);
}

GCRoot::~GCRoot() {
  if (heap != nullptr) {
    heap->remove_root(this);
    heap = nullptr;
  }
}

void GCRoot::link(GCRoot*& head) {
  prev = nullptr;
  next = head;
  if (head != nullptr) {
    head->prev = this;
  }
  head = this;
}

GCRoot::GCRoot(GCRoot&& other) noexcept {
  heap = other.heap;
  kind = other.kind;
  value_storage = other.value_storage;
  slot = other.slot;
  header = other.header;
  vector = other.vector;
  span_data = other.span_data;
  span_size = other.span_size;
  prev = other.prev;
  next = other.next;
  if (heap != nullptr) {
    if (prev != nullptr) {
      prev->next = this;
    } else if (heap->roots == &other) {
      heap->roots = this;
    }
    if (next != nullptr) {
      next->prev = this;
    }
  }
  other.heap = nullptr;
  other.prev = nullptr;
  other.next = nullptr;
}

GCRoot& GCRoot::operator=(GCRoot&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  if (heap != nullptr) {
    heap->remove_root(this);
  }
  heap = other.heap;
  kind = other.kind;
  value_storage = other.value_storage;
  slot = other.slot;
  header = other.header;
  vector = other.vector;
  span_data = other.span_data;
  span_size = other.span_size;
  prev = other.prev;
  next = other.next;
  if (heap != nullptr) {
    if (prev != nullptr) {
      prev->next = this;
    } else if (heap->roots == &other) {
      heap->roots = this;
    }
    if (next != nullptr) {
      next->prev = this;
    }
  }
  other.heap = nullptr;
  other.prev = nullptr;
  other.next = nullptr;
  return *this;
}

Value& GCRoot::value() {
  if (kind == RootKind::SLOT && slot != nullptr) {
    return *slot;
  }
  return value_storage;
}

const Value& GCRoot::value() const {
  if (kind == RootKind::SLOT && slot != nullptr) {
    return *slot;
  }
  return value_storage;
}

void GCRoot::set(Value input) {
  if (kind == RootKind::SLOT && slot != nullptr) {
    *slot = input;
  } else if (kind == RootKind::VALUE) {
    value_storage = input;
  } else if (kind == RootKind::HEADER) {
    switch (input.type) {
    case ValueType::STRING:
      header = input.string != nullptr ? &input.string->header : nullptr;
      break;
    case ValueType::OBJECT:
      header = input.object != nullptr ? &input.object->header : nullptr;
      break;
    case ValueType::CLOSURE:
      header = input.closure != nullptr ? &input.closure->header : nullptr;
      break;
    case ValueType::ARRAY:
      header = input.array != nullptr ? &input.array->header : nullptr;
      break;
    case ValueType::CHAR:
      header = nullptr;
      break;
    default:
      header = nullptr;
      break;
    }
  }
}

void GCRoot::mark() const {
  if (heap == nullptr) {
    return;
  }
  switch (kind) {
  case RootKind::VALUE:
    heap->mark_value(value_storage);
    break;
  case RootKind::SLOT:
    if (slot != nullptr) {
      heap->mark_value(*slot);
    }
    break;
  case RootKind::HEADER:
    heap->mark_header(header);
    break;
  case RootKind::VECTOR:
    if (vector != nullptr) {
      for (const Value& entry : *vector) {
        heap->mark_value(entry);
      }
    }
    break;
  case RootKind::SPAN:
    for (std::size_t i = 0; i < span_size; ++i) {
      heap->mark_value(span_data[i]);
    }
    break;
  }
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

void write_char(char32_t codepoint, std::ostream& out) {
  out.put('\'');
  switch (codepoint) {
  case '\\':
    out << "\\\\";
    break;
  case '\'':
    out << "\\'";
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
    if (codepoint < 0x20u || codepoint == 0x7Fu || !utf8::is_scalar(codepoint)) {
      char buffer[16];
      const auto result =
          std::to_chars(buffer, buffer + sizeof(buffer), static_cast<std::uint32_t>(codepoint), 16);
      out << "\\u(";
      out.write(buffer, static_cast<std::streamsize>(result.ptr - buffer));
      out.put(')');
    } else {
      out << utf8::encode(codepoint);
    }
    break;
  }
  out.put('\'');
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

constexpr std::size_t max_pretty_depth = 64;

void write_value(const Value& value, std::span<const std::string> symbol_names, std::ostream& out,
                 bool show_locations, std::string_view source,
                 std::unordered_set<const void*>& path, std::size_t depth) {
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
  case ValueType::CLOSURE:
    out << "\\closure(" << (value.closure == nullptr ? 0 : value.closure->capture_count) << ')';
    break;
  case ValueType::ARRAY:
    out << "\\array(";
    if (value.array != nullptr) {
      if (depth >= max_pretty_depth || !path.insert(value.array).second) {
        out << "...";
      } else {
        bool first = true;
        for (const Value& element : value.array->elements()) {
          if (!first) {
            out << ", ";
          }
          first = false;
          write_value(element, symbol_names, out, show_locations, source, path, depth + 1);
        }
        path.erase(value.array);
      }
    }
    out.put(')');
    break;
  case ValueType::CHAR:
    write_char(value.character, out);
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
    if (depth >= max_pretty_depth || !path.insert(value.object).second) {
      out << "...";
    } else {
      bool first = true;
      for (const Value& field : value.object->fields()) {
        if (!first) {
          out << ", ";
        }
        first = false;
        write_value(field, symbol_names, out, show_locations, source, path, depth + 1);
      }
      path.erase(value.object);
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
  std::unordered_set<const void*> path;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      out.put('\n');
    }
    write_value(values[i], symbol_names, out, show_locations, source, path, 0);
  }
  if (!values.empty()) {
    out.put('\n');
  }
}

std::string pretty_value(const Value& value, std::span<const std::string> symbol_names) {
  std::ostringstream out;
  std::unordered_set<const void*> path;
  write_value(value, symbol_names, out, false, {}, path, 0);
  return out.str();
}

}
