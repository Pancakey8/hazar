#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <hazar/value.hpp>

namespace hazar {

struct VM;

namespace cst {

using NodeId = std::uint32_t;
inline constexpr NodeId no_node = std::numeric_limits<NodeId>::max();

enum class NodeKind : std::uint16_t {
  DOCUMENT,
  PLAIN_TEXT,
  COMMENT,
  LITERAL_BACKSLASH,
  STATEMENT_BLOCK,
  STATEMENT_MARKER,
  STATEMENT_FLAG,
  BLOCK,
  ARG_BLOCK,
  BLOCK_EXPRESSION,
  ERROR,
  LET_STATEMENT,
  LET_BINDING,
  FUNCTION_DECLARATION,
  MACRO_DECLARATION,
  TYPE_DECLARATION,
  ASSIGNMENT_STATEMENT,
  EMIT_STATEMENT,
  THROW_STATEMENT,
  EXIT_STATEMENT,
  LABEL_STATEMENT,
  EXPRESSION_STATEMENT,
  PARAMETER_LIST,
  PARAMETER,
  TYPE_FIELD_LIST,
  TYPE_FIELD,
  EXPRESSION_ESCAPE,
  GROUPED_EXPRESSION,
  QUOTE_EXPRESSION,
  UNQUOTE_EXPRESSION,
  SPLICE_EXPRESSION,
  CALL_EXPRESSION,
  VARIABLE_EXPRESSION,
  MEMBER_EXPRESSION,
  INDEX_EXPRESSION,
  UNARY_EXPRESSION,
  OR_EXPRESSION,
  AND_EXPRESSION,
  EQUALITY_EXPRESSION,
  COMPARISON_EXPRESSION,
  ADDITIVE_EXPRESSION,
  MULTIPLICATIVE_EXPRESSION,
  PIPE_EXPRESSION,
  TRAILING_BODY,
  MATCH_EXPRESSION,
  MATCH_BRANCH,
  BIND_PATTERN,
  LITERAL_PATTERN,
  CONSTRUCTOR_PATTERN,
  REST_PATTERN,
  INT_LITERAL,
  FLOAT_LITERAL,
  STRING_LITERAL,
  WRAPPING_ESCAPE,
  INLINE_READER_ESCAPE,
  BLOCK_READER_ESCAPE,
  NIL_VALUE,
  BOOL_VALUE,
  INT_VALUE,
  FLOAT_VALUE,
  STRING_VALUE,
  SYMBOL_VALUE,
  ARRAY_VALUE,
  CLOSURE_VALUE,
  CHAR_LITERAL,
  CHAR_VALUE,
};

namespace flags {
inline constexpr std::uint32_t OPTIONAL = 1u << 0u;
inline constexpr std::uint32_t REST = 1u << 1u;
inline constexpr std::uint32_t UNNAMED = 1u << 2u;
inline constexpr std::uint32_t DYNAMIC = 1u << 3u;
inline constexpr std::uint32_t DIAGNOSTIC = 1u << 5u;
inline constexpr std::uint32_t QUIET = 1u << 6u;
inline constexpr std::uint32_t ARGUMENT = 1u << 7u;
}

enum class DiagnosticSeverity : std::uint8_t {
  WARNING,
  ERROR,
};

struct Span {
  std::uint32_t start = 0;
  std::uint32_t end = 0;
};

struct Node {
  NodeKind kind = NodeKind::DOCUMENT;
  Span span{};
  std::uint32_t first_child = 0;
  std::uint32_t child_count = 0;
  std::uint32_t name_offset = 0;
  std::uint32_t name_length = 0;
  std::uint32_t text_offset = 0;
  std::uint32_t text_length = 0;
  std::uint32_t flags = 0;
};

struct Diagnostic {
  Span span{};
  DiagnosticSeverity severity = DiagnosticSeverity::ERROR;
  std::string message;
};

struct Cst {
  std::string source;
  std::string strings;
  std::vector<Node> nodes;
  std::vector<NodeId> children;
  std::vector<Diagnostic> diagnostics;
  NodeId root = no_node;

  std::string_view name_of(const Node& node) const;
  std::string_view text_of(const Node& node) const;
  std::string_view source_of(const Node& node) const;
};

class Reader {
public:
  explicit Reader(std::string source);
  Cst read(VM& vm);
  std::string_view source_text() const;

private:
  std::string source;
};

void lower_to_values(const Cst& cst, VM& vm, std::vector<Value>& emissions);

const char* node_kind_name(NodeKind kind);

}
}
