#include <hazar/backend.hpp>

#include <hazar/vm.hpp>

#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace hazar {
namespace {

void write_escaped(std::string_view value, std::ostream& out) {
  for (const char raw : value) {
    switch (raw) {
    case '&':
      out << "&amp;";
      break;
    case '<':
      out << "&lt;";
      break;
    case '>':
      out << "&gt;";
      break;
    case '"':
      out << "&quot;";
      break;
    case '\'':
      out << "&#39;";
      break;
    default:
      out.put(raw);
      break;
    }
  }
}

std::string pretty_value(VM& vm, const Value& value) {
  std::vector<Value> values{value};
  std::ostringstream out;
  pretty_print(values, vm.symbols(), out);
  std::string text = out.str();
  if (!text.empty() && text.back() == '\n') {
    text.pop_back();
  }
  return text;
}

void write_fields(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  if (!value.is_object() || value.object == nullptr) {
    return;
  }
  backend.convert(vm, value.object->fields(), out);
}

void write_container(Backend& backend, VM& vm, const Value& value, std::ostream& out,
                     std::string_view open, std::string_view close) {
  out << open;
  write_fields(backend, vm, value, out);
  out << close;
}

void write_diagnostic_message(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  if (value.is_object() && value.object != nullptr) {
    const auto fields = value.object->fields();
    if (!fields.empty()) {
      const Value& message = fields.front();
      if (message.is_string() && message.string != nullptr) {
        write_escaped(message.string->view(), out);
      } else {
        backend.convert(vm, fields, out);
      }
      return;
    }
  }
  write_escaped(pretty_value(vm, value), out);
}

void write_diagnostic(Backend& backend, VM& vm, const Value& value, std::ostream& out,
                      std::string_view severity, std::string_view label, std::string_view role) {
  out << "<div class=\"backend-diagnostic backend-diagnostic--" << severity << "\" role=\"" << role
      << "\"><span class=\"backend-diagnostic__label\">" << label
      << "</span><span class=\"backend-diagnostic__message\">";
  write_diagnostic_message(backend, vm, value, out);
  out << "</span></div>";
}

void handle_string(Backend&, VM&, const Value& value, std::ostream& out) {
  if (value.string != nullptr) {
    write_escaped(value.string->view(), out);
  }
}

void handle_pretty(Backend&, VM& vm, const Value& value, std::ostream& out) {
  out << "<span class=\"backend-fallback\">";
  write_escaped(pretty_value(vm, value), out);
  out << "</span>";
}

void handle_bold(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_container(backend, vm, value, out, "<strong>", "</strong>");
}

void handle_italic(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_container(backend, vm, value, out, "<em>", "</em>");
}

void handle_heading1(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_container(backend, vm, value, out, "<h1>", "</h1>");
}

void handle_heading2(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_container(backend, vm, value, out, "<h2>", "</h2>");
}

void handle_heading3(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_container(backend, vm, value, out, "<h3>", "</h3>");
}

void handle_error(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_diagnostic(backend, vm, value, out, "error", "Error", "alert");
}

void handle_warn(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_diagnostic(backend, vm, value, out, "warning", "Warning", "status");
}

}

Backend make_html_backend(VM& vm) {
  Backend backend;
  backend.set_value_handler(ValueType::NIL, handle_pretty);
  backend.set_value_handler(ValueType::BOOL, handle_pretty);
  backend.set_value_handler(ValueType::INT, handle_pretty);
  backend.set_value_handler(ValueType::FLOAT, handle_pretty);
  backend.set_value_handler(ValueType::STRING, handle_string);
  backend.set_value_handler(ValueType::OBJECT, handle_pretty);
  backend.set_value_handler(ValueType::SYMBOL, handle_pretty);
  backend.set_value_handler(ValueType::CLOSURE, handle_pretty);
  backend.set_value_handler(ValueType::ARRAY, handle_pretty);
  backend.set_constructor_handler(vm, "bold", handle_bold);
  backend.set_constructor_handler(vm, "italic", handle_italic);
  backend.set_constructor_handler(vm, "heading1", handle_heading1);
  backend.set_constructor_handler(vm, "heading2", handle_heading2);
  backend.set_constructor_handler(vm, "heading3", handle_heading3);
  backend.set_constructor_handler(vm, "error", handle_error);
  backend.set_constructor_handler(vm, "warn", handle_warn);
  backend.set_default_handler(handle_pretty);
  return backend;
}

}
