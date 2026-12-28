#include <hazar/backend.hpp>

#include <hazar/utf8.hpp>
#include <hazar/vm.hpp>

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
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

void handle_char(Backend&, VM&, const Value& value, std::ostream& out) {
  if (utf8::is_scalar(value.character)) {
    write_escaped(utf8::encode(value.character), out);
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

void handle_text(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  write_fields(backend, vm, value, out);
}

bool is_list_ctor(VM& vm, const Value& value, const char* name) {
  return value.is_object() && value.object != nullptr &&
         vm.symbol_name(value.object->ctor_symbol) == name;
}

void handle_ulist(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  out << "<ul>";
  bool item_open = false;
  if (value.is_object() && value.object != nullptr) {
    for (const Value& field : value.object->fields()) {
      if (is_list_ctor(vm, field, "ulist") || is_list_ctor(vm, field, "olist")) {
        if (!item_open) {
          out << "<li>";
          item_open = true;
        }
        backend.convert(vm, std::span<const Value>(&field, 1), out);
        continue;
      }
      if (item_open) {
        out << "</li>";
      }
      out << "<li>";
      backend.convert(vm, std::span<const Value>(&field, 1), out);
      item_open = true;
    }
  }
  if (item_open) {
    out << "</li>";
  }
  out << "</ul>";
}

void handle_olist(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  out << "<ol>";
  bool item_open = false;
  if (value.is_object() && value.object != nullptr) {
    const auto fields = value.object->fields();
    std::size_t index = 0;
    while (index < fields.size()) {
      const Value& field = fields[index];
      if (is_list_ctor(vm, field, "ulist") || is_list_ctor(vm, field, "olist")) {
        if (!item_open) {
          out << "<li>";
          item_open = true;
        }
        backend.convert(vm, std::span<const Value>(&field, 1), out);
        ++index;
        continue;
      }
      if (item_open) {
        out << "</li>";
      }
      std::int64_t count = static_cast<std::int64_t>(index / 2 + 1);
      if (field.is_int()) {
        count = field.integer;
        ++index;
        if (index >= fields.size()) {
          break;
        }
      }
      out << "<li value=\"" << count << "\">";
      backend.convert(vm, std::span<const Value>(&fields[index], 1), out);
      item_open = true;
      ++index;
    }
  }
  if (item_open) {
    out << "</li>";
  }
  out << "</ol>";
}

std::string_view align_name(VM& vm, const Value& value) {
  std::string_view name;
  if (value.is_string() && value.string != nullptr) {
    name = value.string->view();
  } else if (value.is_symbol()) {
    name = vm.symbol_name(value.symbol);
  } else {
    return "left";
  }
  if (name == "center" || name == "right" || name == "left") {
    return name;
  }
  return "left";
}

void handle_table(Backend& backend, VM& vm, const Value& value, std::ostream& out) {
  if (!value.is_object() || value.object == nullptr) {
    return;
  }
  const auto fields = value.object->fields();
  if (fields.size() < 3) {
    out << "<span class=\"backend-fallback\">";
    write_escaped(pretty_value(vm, value), out);
    out << "</span>";
    return;
  }
  const Value& header = fields[1];
  const Value& adjustments = fields[2];
  const bool has_header = header.is_array() && header.array != nullptr;
  out << "<table class=\"hz-table\">";
  if (has_header) {
    out << "<thead><tr>";
    const auto header_cells = header.array->elements();
    const auto adjust_cells = (adjustments.is_array() && adjustments.array != nullptr)
                                  ? adjustments.array->elements()
                                  : std::span<const Value>{};
    for (std::size_t i = 0; i < header_cells.size(); ++i) {
      const std::string_view align =
          i < adjust_cells.size() ? align_name(vm, adjust_cells[i]) : "left";
      out << "<th class=\"hz-align-" << align << "\">";
      backend.convert(vm, std::span<const Value>(&header_cells[i], 1), out);
      out << "</th>";
    }
    out << "</tr></thead>";
  }
  out << "<tbody>";
  for (std::size_t row_index = 3; row_index < fields.size(); ++row_index) {
    const Value& row = fields[row_index];
    if (!row.is_array() || row.array == nullptr) {
      continue;
    }
    out << "<tr>";
    const auto row_cells = row.array->elements();
    const auto adjust_cells = (adjustments.is_array() && adjustments.array != nullptr)
                                  ? adjustments.array->elements()
                                  : std::span<const Value>{};
    for (std::size_t i = 0; i < row_cells.size(); ++i) {
      const std::string_view align =
          i < adjust_cells.size() ? align_name(vm, adjust_cells[i]) : "left";
      out << "<td class=\"hz-align-" << align << "\">";
      backend.convert(vm, std::span<const Value>(&row_cells[i], 1), out);
      out << "</td>";
    }
    out << "</tr>";
  }
  out << "</tbody></table>";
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
  backend.set_value_handler(ValueType::CHAR, handle_char);
  backend.set_constructor_handler(vm, "bold", handle_bold);
  backend.set_constructor_handler(vm, "italic", handle_italic);
  backend.set_constructor_handler(vm, "text", handle_text);
  backend.set_constructor_handler(vm, "heading1", handle_heading1);
  backend.set_constructor_handler(vm, "heading2", handle_heading2);
  backend.set_constructor_handler(vm, "heading3", handle_heading3);
  backend.set_constructor_handler(vm, "ulist", handle_ulist);
  backend.set_constructor_handler(vm, "olist", handle_olist);
  backend.set_constructor_handler(vm, "table", handle_table);
  backend.set_constructor_handler(vm, "error", handle_error);
  backend.set_constructor_handler(vm, "warn", handle_warn);
  backend.set_default_handler(handle_pretty);
  return backend;
}

}
