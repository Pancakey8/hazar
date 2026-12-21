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
};

struct SourceLocation {
  std::uint16_t source_id = 0;
  std::uint16_t offset = 0;
  std::uint32_t start = 0;
};

struct String;
struct Object;

struct Value {
  ValueType type;
  union {
    bool boolean;
    std::int64_t integer;
    double floating;
    String* string;
    Object* object;
  };
  SourceLocation source;

  static Value nil(SourceLocation location = {});
  static Value from_bool(bool value, SourceLocation location = {});
  static Value from_int(std::int64_t value, SourceLocation location = {});
  static Value from_float(double value, SourceLocation location = {});
  static Value from_string(String* value, SourceLocation location = {});
  static Value from_object(Object* value, SourceLocation location = {});

  bool is_nil() const;
  bool is_bool() const;
  bool is_int() const;
  bool is_float() const;
  bool is_string() const;
  bool is_object() const;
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

private:
  GCHeader* head = nullptr;
};

void pretty_print(const std::vector<Value>& values, std::span<const std::string> symbol_names,
                  std::ostream& out, bool show_locations = false, std::string_view source = {});

}
