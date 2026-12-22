#pragma once

#include <cstddef>
#include <cstdint>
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
  PROTOTYPE,
  CLOSURE,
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
  PROTOTYPE,
  CLOSURE,
};

struct SourceLocation {
  std::uint16_t source_id = 0;
  std::uint16_t offset = 0;
  std::uint32_t start = 0;
};

struct String;
struct Object;
struct Prototype;
struct Closure;

struct Value {
  ValueType type;
  union {
    bool boolean;
    std::int64_t integer;
    double floating;
    String* string;
    Object* object;
    SymbolId symbol;
    Prototype* prototype;
    Closure* closure;
  };
  SourceLocation source;

  static Value nil(SourceLocation location = {});
  static Value from_bool(bool value, SourceLocation location = {});
  static Value from_int(std::int64_t value, SourceLocation location = {});
  static Value from_float(double value, SourceLocation location = {});
  static Value from_string(String* value, SourceLocation location = {});
  static Value from_object(Object* value, SourceLocation location = {});
  static Value from_symbol(SymbolId value, SourceLocation location = {});
  static Value from_prototype(Prototype* value, SourceLocation location = {});
  static Value from_closure(Closure* value, SourceLocation location = {});

  bool is_nil() const;
  bool is_bool() const;
  bool is_int() const;
  bool is_float() const;
  bool is_string() const;
  bool is_object() const;
  bool is_symbol() const;
  bool is_prototype() const;
  bool is_closure() const;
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

struct Object {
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

struct Binding {
  SymbolId symbol;
  Value value;
};

struct Capture {
  SymbolId symbol;
  std::uint32_t scopes_up;
};

struct Prototype {
  GCHeader header;
  std::uint32_t capture_count;
  Buffer* captures;
  std::uint32_t text_count;

  std::span<Value> text();
  std::span<const Value> text() const;
  std::span<Capture> capture_list();
  std::span<const Capture> capture_list() const;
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

struct Closure {
  GCHeader header;
  std::uint32_t capture_count;
  Buffer* upvalues;
  std::uint32_t text_count;

  std::span<Value> text();
  std::span<const Value> text() const;
  std::span<Upvalue*> captures();
  std::span<Upvalue* const> captures() const;
};

class Heap {
public:
  Heap() = default;
  ~Heap();
  Heap(const Heap&) = delete;
  Heap& operator=(const Heap&) = delete;
  Heap(Heap&&) = delete;
  Heap& operator=(Heap&&) = delete;

  void register_header(GCHeader* header);
  String* allocate_string(std::string_view value);
  Object* allocate_object(SymbolId symbol, std::uint32_t field_count);
  Buffer* allocate_buffer(std::size_t size);
  Prototype* allocate_prototype(std::uint32_t capture_count, std::span<const Value> text);
  Closure* allocate_closure(std::uint32_t capture_count, std::span<const Value> text);

private:
  GCHeader* head = nullptr;
};

void pretty_print(const std::vector<Value>& values, std::span<const std::string> symbol_names,
                  std::ostream& out, bool show_locations = false, std::string_view source = {});

}
