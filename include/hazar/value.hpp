#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hazar {

using SymbolId = std::uint32_t;

enum class GcType : std::uint8_t {
  STRING,
  OBJECT,
  BUFFER,
  CLOSURE,
  ARRAY,
};

struct GCHeader {
  bool mark;
  GcType type;
  GCHeader* next;
};

enum class ValueType : std::uint8_t {
  NIL,
  BOOL,
  INT,
  FLOAT,
  STRING,
  OBJECT,
  SYMBOL,
  CLOSURE,
  ARRAY,
  CHAR,
};

struct SourceLocation {
  std::uint16_t source_id = 0;
  std::uint16_t offset = 0;
  std::uint32_t start = 0;
};

struct String;
struct Object;
struct Closure;
struct Array;
struct Upvalue;

struct Value {
  ValueType type;
  union {
    bool boolean;
    std::int64_t integer;
    double floating;
    String* string;
    Object* object;
    SymbolId symbol;
    Closure* closure;
    Array* array;
    char32_t character;
  };
  SourceLocation source;

  static Value nil(SourceLocation location = {});
  static Value from_bool(bool value, SourceLocation location = {});
  static Value from_int(std::int64_t value, SourceLocation location = {});
  static Value from_float(double value, SourceLocation location = {});
  static Value from_string(String* value, SourceLocation location = {});
  static Value from_object(Object* value, SourceLocation location = {});
  static Value from_symbol(SymbolId value, SourceLocation location = {});
  static Value from_closure(Closure* value, SourceLocation location = {});
  static Value from_array(Array* value, SourceLocation location = {});
  static Value from_char(char32_t value, SourceLocation location = {});

  bool is_nil() const;
  bool is_bool() const;
  bool is_int() const;
  bool is_float() const;
  bool is_string() const;
  bool is_object() const;
  bool is_symbol() const;
  bool is_closure() const;
  bool is_array() const;
  bool is_char() const;
};

static_assert(sizeof(Value) == 24);

struct String {
  GCHeader header;
  std::size_t length;
  std::size_t capacity;

  static String* create(std::string_view value);

  char* data();
  const char* data() const;
  std::string_view view() const;
};

struct alignas(Value) Object {
  GCHeader header;
  SymbolId ctor_symbol;
  std::uint32_t field_count;

  static Object* create(SymbolId symbol, std::uint32_t field_count);

  std::span<Value> fields();
  std::span<const Value> fields() const;
};

struct Buffer {
  GCHeader header;

  void* data();
  const void* data() const;
};

struct Array {
  GCHeader header;
  std::size_t length;
  std::size_t capacity;
  Buffer* values;

  std::span<Value> elements();
  std::span<const Value> elements() const;
  std::span<Value> slots();
};

enum class WorkCaptureKind : std::uint8_t {
  OUTER,
  LOCAL,
  UNRESOLVED,
};

struct WorkCapture {
  SymbolId symbol = 0;
  std::uint64_t generation = 0;
  WorkCaptureKind kind = WorkCaptureKind::UNRESOLVED;
};

struct Binding {
  SymbolId symbol;
  Value value;
  Upvalue* upvalue = nullptr;
};

struct Upvalue {
  SymbolId symbol;
  Value* location;
  Value closed;
  Upvalue* next;
  bool resolved = true;

  bool is_open() const;
  Value& value();
  const Value& value() const;
  void close();
};

enum class RestKind : std::uint8_t {
  NONE,
  NAMED,
  UNNAMED,
};

enum class ClosureKind : std::uint8_t {
  LEXICAL,
  NATIVE_REF,
  FLIP,
  UNCURRY,
  CURRY,
};

struct alignas(Value) Closure {
  GCHeader header;
  std::uint32_t capture_count;
  Buffer* upvalues;
  std::uint32_t work_capture_count;
  Buffer* work_captures;
  std::uint32_t text_count;
  std::uint32_t lower;
  std::uint32_t upper;
  std::uint32_t parameter_count;
  Buffer* param_buffer;
  RestKind rest_kind;
  SymbolId rest_symbol;
  ClosureKind kind;
  SymbolId target_symbol;

  std::span<Value> text();
  std::span<const Value> text() const;
  std::span<Upvalue*> captures();
  std::span<Upvalue* const> captures() const;
  std::span<WorkCapture> works();
  std::span<const WorkCapture> works() const;
  std::span<SymbolId> parameter_ids();
  std::span<const SymbolId> parameter_ids() const;
};

class Heap;
struct GCRoot;

class Heap {
public:
  Heap() = default;
  ~Heap();
  Heap(const Heap&) = delete;
  Heap& operator=(const Heap&) = delete;
  Heap(Heap&&) = delete;
  Heap& operator=(Heap&&) = delete;

  void set_root_marker(std::function<void(Heap&)> marker);
  void collect();
  void mark_value(const Value& value);
  void mark_header(GCHeader* header);
  void register_header(GCHeader* header);
  String* allocate_string(std::string_view value);
  Object* allocate_object(SymbolId symbol, std::uint32_t field_count);
  Buffer* allocate_buffer(std::size_t size);
  Closure* allocate_closure(std::uint32_t capture_count, std::uint32_t work_capture_count,
                            std::span<const Value> text, std::uint32_t lower = 0,
                            std::uint32_t upper = 0, std::span<const SymbolId> parameter_ids = {},
                            RestKind rest_kind = RestKind::NONE, SymbolId rest_symbol = 0,
                            ClosureKind kind = ClosureKind::LEXICAL, SymbolId target_symbol = 0);
  Array* allocate_array(std::size_t capacity = 0);
  void array_reserve(Array& array, std::size_t minimum_capacity);
  std::size_t live_allocations() const;
  std::size_t collection_count() const;
  void set_gc_threshold(std::size_t threshold);
  std::size_t gc_threshold() const;

private:
  friend struct GCRoot;

  GCHeader* head = nullptr;
  GCRoot* roots = nullptr;
  std::function<void(Heap&)> root_marker;
  std::size_t live_count = 0;
  std::size_t collections = 0;
  std::size_t threshold = 64;
  std::size_t allocations_since_collection = 0;
  bool collecting = false;

  void add_root(GCRoot* root);
  void remove_root(GCRoot* root);
  void maybe_collect();
  void sweep();
};

struct GCRoot {
  enum class RootKind : std::uint8_t {
    VALUE,
    SLOT,
    HEADER,
    VECTOR,
    SPAN,
  };

  GCRoot(Heap& heap, Value value = Value::nil());
  GCRoot(Heap& heap, Value* slot);
  GCRoot(Heap& heap, GCHeader* header);
  GCRoot(Heap& heap, std::vector<Value>* vector);
  GCRoot(Heap& heap, std::span<const Value> span);
  ~GCRoot();
  GCRoot(const GCRoot&) = delete;
  GCRoot& operator=(const GCRoot&) = delete;
  GCRoot(GCRoot&& other) noexcept;
  GCRoot& operator=(GCRoot&& other) noexcept;

  Value& value();
  const Value& value() const;
  void set(Value value);

private:
  friend class Heap;

  Heap* heap = nullptr;
  RootKind kind = RootKind::VALUE;
  Value value_storage = Value::nil();
  Value* slot = nullptr;
  GCHeader* header = nullptr;
  std::vector<Value>* vector = nullptr;
  const Value* span_data = nullptr;
  std::size_t span_size = 0;
  GCRoot* prev = nullptr;
  GCRoot* next = nullptr;

  GCRoot() = default;
  void mark() const;
  void link(GCRoot*& head);
};

enum class ValueOrder : std::uint8_t {
  LESS,
  EQUAL,
  GREATER,
  INCOMPARABLE,
};

bool values_equal(const Value& left, const Value& right);
ValueOrder compare_values(const Value& left, const Value& right);

void pretty_print(const std::vector<Value>& values, std::span<const std::string> symbol_names,
                  std::ostream& out, bool show_locations = false, std::string_view source = {});
std::string pretty_value(const Value& value, std::span<const std::string> symbol_names);

}
