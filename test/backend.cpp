#include <hazar/backend.hpp>
#include <hazar/vm.hpp>

#include <array>
#include <cstddef>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string_view name) {
  if (!condition) {
    std::cerr << name << ": failed\n";
    ++failures;
  }
}

void check_equal(std::string_view actual, std::string_view expected, std::string_view name) {
  if (actual != expected) {
    std::cerr << name << ": expected [" << expected << "] got [" << actual << "]\n";
    ++failures;
  }
}

void check_contains(std::string_view actual, std::string_view needle, std::string_view name) {
  if (actual.find(needle) == std::string_view::npos) {
    std::cerr << name << ": missing [" << needle << "] in [" << actual << "]\n";
    ++failures;
  }
}

std::string render(hazar::Backend& backend, hazar::VM& vm, const hazar::Value& value) {
  std::vector<hazar::Value> values{value};
  std::ostringstream out;
  backend.convert(vm, values, out);
  return out.str();
}

hazar::Value string_value(hazar::VM& vm, std::string_view text) {
  return hazar::Value::from_string(vm.heap.allocate_string(text));
}

hazar::Value make_ctor(hazar::VM& vm, std::string_view name,
                       const std::vector<hazar::Value>& fields) {
  const auto symbol = vm.ctor_symbol(name);
  if (!symbol) {
    return hazar::Value::nil();
  }
  return vm.make_object(*symbol, fields);
}

void override_int_handler(hazar::Backend&, hazar::VM&, const hazar::Value&, std::ostream& out) {
  out << "<int>";
}

void override_object_handler(hazar::Backend&, hazar::VM&, const hazar::Value&, std::ostream& out) {
  out << "<object>";
}

void override_bold_handler(hazar::Backend&, hazar::VM&, const hazar::Value&, std::ostream& out) {
  out << "<b>";
}

void default_handler(hazar::Backend&, hazar::VM&, const hazar::Value&, std::ostream& out) {
  out << "<default>";
}

void test_value_types() {
  hazar::VM vm{""};
  vm.heap.set_gc_threshold(static_cast<std::size_t>(-1));
  hazar::Backend backend = hazar::make_html_backend(vm);

  check_equal(render(backend, vm, hazar::Value::nil()),
              "<span class=\"backend-fallback\">\\nil</span>", "nil fallback");
  check_equal(render(backend, vm, hazar::Value::from_bool(true)),
              "<span class=\"backend-fallback\">\\true</span>", "bool fallback");
  check_equal(render(backend, vm, hazar::Value::from_int(42)),
              "<span class=\"backend-fallback\">42</span>", "int fallback");
  check_equal(render(backend, vm, hazar::Value::from_float(1.5)),
              "<span class=\"backend-fallback\">1.5</span>", "float fallback");
  check_equal(render(backend, vm, string_value(vm, "<&>\"'")), "&lt;&amp;&gt;&quot;&#39;",
              "string escapes html");
  check_equal(render(backend, vm, hazar::Value::from_char(U'a')), "a", "char renders text");
  check_equal(render(backend, vm, hazar::Value::from_char(U'é')), "é",
              "multibyte char renders text");
  check_equal(render(backend, vm, hazar::Value::from_char(U'<')), "&lt;", "char escapes html");
  check_equal(render(backend, vm, hazar::Value::from_symbol(vm.intern("alpha"))),
              "<span class=\"backend-fallback\">\\sym(alpha)</span>", "symbol fallback");
  hazar::Closure* closure = vm.heap.allocate_closure(0, 0, {});
  check_equal(render(backend, vm, hazar::Value::from_closure(closure)),
              "<span class=\"backend-fallback\">\\closure(0)</span>", "closure fallback");

  hazar::Array* array = vm.heap.allocate_array(2);
  array->length = 2;
  array->elements()[0] = hazar::Value::from_int(1);
  array->elements()[1] = string_value(vm, "<x>");
  std::vector<hazar::Value> array_fields{string_value(vm, "<y>")};
  hazar::Value object = vm.make_object(vm.intern("mystery"), array_fields);
  const std::string array_html = render(backend, vm, hazar::Value::from_array(array));
  check_contains(array_html, "backend-fallback", "array fallback span");
  check_contains(array_html, "\\array(1, &quot;&lt;x&gt;&quot;)", "array pretty output");
  check(array_html.find("<x>") == std::string::npos, "array fallback escapes string");
  const std::string object_html = render(backend, vm, object);
  check_contains(object_html, "backend-fallback", "object fallback span");
  check_contains(object_html, "\\mystery(&quot;&lt;y&gt;&quot;)", "object pretty output");
  check(object_html.find("<y>") == std::string::npos, "object fallback escapes string");
}

void test_constructors() {
  hazar::VM vm{""};
  vm.heap.set_gc_threshold(static_cast<std::size_t>(-1));
  hazar::Backend backend = hazar::make_html_backend(vm);

  hazar::Value italic = make_ctor(vm, "italic", {string_value(vm, "inner")});
  hazar::Value bold = make_ctor(vm, "bold", {string_value(vm, "<b>"), italic});
  check_equal(render(backend, vm, bold), "<strong>&lt;b&gt;<em>inner</em></strong>",
              "nested bold italic");
  check_equal(render(backend, vm, make_ctor(vm, "heading1", {string_value(vm, "One")})),
              "<h1>One</h1>", "heading1");
  check_equal(render(backend, vm, make_ctor(vm, "heading2", {string_value(vm, "Two")})),
              "<h2>Two</h2>", "heading2");
  check_equal(render(backend, vm, make_ctor(vm, "heading3", {string_value(vm, "Three")})),
              "<h3>Three</h3>", "heading3");
  check_equal(render(backend, vm, make_ctor(vm, "bold", {})), "<strong></strong>", "empty bold");
  check_equal(
      render(backend, vm,
             make_ctor(vm, "text",
                       {string_value(vm, "a"), make_ctor(vm, "bold", {string_value(vm, "b")})})),
      "a<strong>b</strong>", "text renders inline");
  check_equal(render(backend, vm, make_ctor(vm, "text", {})), "", "empty text");
  check_equal(render(backend, vm,
                     make_ctor(vm, "ulist",
                               {make_ctor(vm, "text", {string_value(vm, "a")}),
                                make_ctor(vm, "text", {string_value(vm, "b")})})),
              "<ul><li>a</li><li>b</li></ul>", "ulist renders");
  check_equal(
      render(
          backend, vm,
          make_ctor(vm, "olist",
                    {hazar::Value::from_int(1), make_ctor(vm, "text", {string_value(vm, "a")}),
                     hazar::Value::from_int(2), make_ctor(vm, "text", {string_value(vm, "b")})})),
      "<ol><li value=\"1\">a</li><li value=\"2\">b</li></ol>", "olist renders");
  check_equal(render(backend, vm, make_ctor(vm, "error", {string_value(vm, "bad <thing>")})),
              "<div class=\"backend-diagnostic backend-diagnostic--error\" role=\"alert\">"
              "<span class=\"backend-diagnostic__label\">Error</span>"
              "<span class=\"backend-diagnostic__message\">bad &lt;thing&gt;</span></div>",
              "error diagnostic");
  check_equal(render(backend, vm, make_ctor(vm, "warn", {string_value(vm, "careful & sure")})),
              "<div class=\"backend-diagnostic backend-diagnostic--warning\" role=\"status\">"
              "<span class=\"backend-diagnostic__label\">Warning</span>"
              "<span class=\"backend-diagnostic__message\">careful &amp; sure</span></div>",
              "warn diagnostic");
  const std::string error_html =
      render(backend, vm, make_ctor(vm, "error", {hazar::Value::from_int(7)}));
  check_contains(error_html, "backend-diagnostic--error", "error nonstring diagnostic");
  check_contains(error_html,
                 "<span class=\"backend-diagnostic__message\">"
                 "<span class=\"backend-fallback\">7</span></span>",
                 "error converts nonstring field");
  const std::string empty_error = render(backend, vm, make_ctor(vm, "error", {}));
  check_contains(empty_error, "\\error()", "error empty fallback");
  const std::vector<hazar::Value> unknown_fields{string_value(vm, "x")};
  const std::string unknown =
      render(backend, vm, vm.make_object(vm.intern("mystery"), unknown_fields));
  check_contains(unknown, "\\mystery(&quot;x&quot;)", "unknown constructor pretty fallback");
}

void test_mutable_handlers() {
  hazar::VM vm{""};
  vm.heap.set_gc_threshold(static_cast<std::size_t>(-1));
  hazar::Backend backend = hazar::make_html_backend(vm);
  backend.set_value_handler(hazar::ValueType::INT, override_int_handler);
  backend.set_constructor_handler(vm, "bold", override_bold_handler);
  backend.set_value_handler(hazar::ValueType::OBJECT, override_object_handler);

  check_equal(render(backend, vm, hazar::Value::from_int(3)), "<int>", "override int handler");
  check_equal(render(backend, vm, make_ctor(vm, "bold", {hazar::Value::from_int(3)})), "<b>",
              "override constructor beats value handler");
  check_equal(
      render(backend, vm, vm.make_object(vm.intern("mystery"), std::vector<hazar::Value>{})),
      "<object>", "object handler catches unknown constructor");

  hazar::Backend empty;
  check_equal(render(empty, vm, hazar::Value::from_int(1)), "", "empty backend writes nothing");
  empty.set_default_handler(default_handler);
  check_equal(render(empty, vm, hazar::Value::from_int(1)), "<default>",
              "default handler used when slots empty");
}

}

int main() {
  test_value_types();
  test_constructors();
  test_mutable_handlers();
  if (failures > 0) {
    std::cerr << failures << " failures\n";
    return 1;
  }
  return 0;
}
