#include <hazar/cst.hpp>
#include <hazar/vm.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#define HAZAR_CST_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define HAZAR_CST_EXPORT
#endif

namespace {

struct Session {
  hazar::cst::Cst cst;
};

std::unique_ptr<Session> session;

const hazar::cst::Cst* current_cst() { return session ? &session->cst : nullptr; }

const hazar::cst::Node* node_at(std::uint32_t index) {
  const hazar::cst::Cst* cst = current_cst();
  if (cst == nullptr || index >= cst->nodes.size()) {
    return nullptr;
  }
  return &cst->nodes[index];
}

const hazar::cst::Diagnostic* diagnostic_at(std::uint32_t index) {
  const hazar::cst::Cst* cst = current_cst();
  if (cst == nullptr || index >= cst->diagnostics.size()) {
    return nullptr;
  }
  return &cst->diagnostics[index];
}

const char* slice_pointer(const std::string& arena, std::uint32_t offset, std::uint32_t length) {
  if (length == 0 || offset > arena.size() || length > arena.size() - offset) {
    return "";
  }
  return arena.data() + offset;
}

}

extern "C" {

HAZAR_CST_EXPORT int hazar_cst_parse(const char* source, std::uint32_t length) {
  if (length != 0 && source == nullptr) {
    session.reset();
    return 0;
  }
  std::string text;
  if (length != 0) {
    text.assign(source, length);
  }
  hazar::VM vm(text);
  hazar::cst::Reader reader(text);
  hazar::cst::Cst result = reader.read(vm);
  session = std::make_unique<Session>(Session{std::move(result)});
  return 1;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_root() {
  const hazar::cst::Cst* cst = current_cst();
  return cst == nullptr ? hazar::cst::no_node : cst->root;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_count() {
  const hazar::cst::Cst* cst = current_cst();
  return cst == nullptr ? 0 : static_cast<std::uint32_t>(cst->nodes.size());
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_kind(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? std::numeric_limits<std::uint32_t>::max()
                          : static_cast<std::uint32_t>(value->kind);
}

HAZAR_CST_EXPORT const char* hazar_cst_node_kind_name(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? "" : hazar::cst::node_kind_name(value->kind);
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_span_start(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? 0 : value->span.start;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_span_end(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? 0 : value->span.end;
}

HAZAR_CST_EXPORT const char* hazar_cst_node_name(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  const hazar::cst::Cst* cst = current_cst();
  if (value == nullptr || cst == nullptr) {
    return "";
  }
  return slice_pointer(cst->strings, value->name_offset, value->name_length);
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_name_length(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? 0 : value->name_length;
}

HAZAR_CST_EXPORT const char* hazar_cst_node_text(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  const hazar::cst::Cst* cst = current_cst();
  if (value == nullptr || cst == nullptr) {
    return "";
  }
  return slice_pointer(cst->strings, value->text_offset, value->text_length);
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_text_length(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? 0 : value->text_length;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_flags(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? 0 : value->flags;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_child_count(std::uint32_t node) {
  const hazar::cst::Node* value = node_at(node);
  return value == nullptr ? 0 : value->child_count;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_node_child(std::uint32_t node, std::uint32_t index) {
  const hazar::cst::Node* value = node_at(node);
  const hazar::cst::Cst* cst = current_cst();
  if (value == nullptr || cst == nullptr || index >= value->child_count) {
    return hazar::cst::no_node;
  }
  const std::size_t child_index = static_cast<std::size_t>(value->first_child) + index;
  if (child_index >= cst->children.size()) {
    return hazar::cst::no_node;
  }
  return cst->children[child_index];
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_diagnostic_count() {
  const hazar::cst::Cst* cst = current_cst();
  return cst == nullptr ? 0 : static_cast<std::uint32_t>(cst->diagnostics.size());
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_diagnostic_span_start(std::uint32_t index) {
  const hazar::cst::Diagnostic* value = diagnostic_at(index);
  return value == nullptr ? 0 : value->span.start;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_diagnostic_span_end(std::uint32_t index) {
  const hazar::cst::Diagnostic* value = diagnostic_at(index);
  return value == nullptr ? 0 : value->span.end;
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_diagnostic_severity(std::uint32_t index) {
  const hazar::cst::Diagnostic* value = diagnostic_at(index);
  if (value == nullptr) {
    return 1;
  }
  return value->severity == hazar::cst::DiagnosticSeverity::ERROR ? 1 : 0;
}

HAZAR_CST_EXPORT const char* hazar_cst_diagnostic_message(std::uint32_t index) {
  const hazar::cst::Diagnostic* value = diagnostic_at(index);
  if (value == nullptr || value->message.empty()) {
    return "";
  }
  return value->message.data();
}

HAZAR_CST_EXPORT std::uint32_t hazar_cst_diagnostic_message_length(std::uint32_t index) {
  const hazar::cst::Diagnostic* value = diagnostic_at(index);
  return value == nullptr ? 0 : static_cast<std::uint32_t>(value->message.size());
}
}
