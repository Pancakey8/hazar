#include <hazar/cst.hpp>
#include <hazar/vm.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string read_file(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

bool ends_with(std::string_view value, std::string_view suffix) {
  return value.size() >= suffix.size() && value.substr(value.size() - suffix.size()) == suffix;
}

std::string escape_text(std::string_view value) {
  std::ostringstream out;
  for (const char raw : value) {
    const auto c = static_cast<unsigned char>(raw);
    switch (c) {
    case '\\':
      out << "\\\\";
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
    case '"':
      out << "\\\"";
      break;
    default:
      if (c < 0x20 || c >= 0x7F) {
        out << "\\x" << std::hex << static_cast<int>(c) << std::dec;
      } else {
        out << static_cast<char>(c);
      }
      break;
    }
  }
  return out.str();
}

void append_flags(std::ostringstream& out, std::uint32_t flags) {
  bool first = true;
  auto append = [&](std::string_view name) {
    if (!first) {
      out << ',';
    }
    first = false;
    out << name;
  };
  if ((flags & hazar::cst::flags::OPTIONAL) != 0) {
    append("OPTIONAL");
  }
  if ((flags & hazar::cst::flags::REST) != 0) {
    append("REST");
  }
  if ((flags & hazar::cst::flags::UNNAMED) != 0) {
    append("UNNAMED");
  }
  if ((flags & hazar::cst::flags::DYNAMIC) != 0) {
    append("DYNAMIC");
  }
  if ((flags & hazar::cst::flags::ARGUMENT) != 0) {
    append("ARGUMENT");
  }
  if ((flags & hazar::cst::flags::DIAGNOSTIC) != 0) {
    append("DIAGNOSTIC");
  }
  if ((flags & hazar::cst::flags::QUIET) != 0) {
    append("QUIET");
  }
}

void dump_node(const hazar::cst::Cst& cst, hazar::cst::NodeId id, int depth,
               std::ostringstream& out) {
  const hazar::cst::Node& node = cst.nodes.at(id);
  for (int i = 0; i < depth; ++i) {
    out << "  ";
  }
  out << hazar::cst::node_kind_name(node.kind) << ' ' << node.span.start << ".." << node.span.end;
  if ((node.flags & ~(hazar::cst::flags::UNNAMED)) != 0 || node.flags != 0) {
    out << " flags=";
    append_flags(out, node.flags);
  }
  if (node.name_length != 0) {
    out << " name=\"" << escape_text(cst.name_of(node)) << '"';
  }
  if (node.text_length != 0) {
    out << " text=\"" << escape_text(cst.text_of(node)) << '"';
  }
  out << '\n';
  for (std::uint32_t i = 0; i < node.child_count; ++i) {
    dump_node(cst, cst.children.at(node.first_child + i), depth + 1, out);
  }
}

std::string dump_cst(const hazar::cst::Cst& cst) {
  std::ostringstream out;
  if (cst.root != hazar::cst::no_node) {
    dump_node(cst, cst.root, 0, out);
  }
  for (const hazar::cst::Diagnostic& diagnostic : cst.diagnostics) {
    out << "DIAGNOSTIC "
        << (diagnostic.severity == hazar::cst::DiagnosticSeverity::ERROR ? "ERROR" : "WARNING")
        << ' ' << diagnostic.span.start << ".." << diagnostic.span.end << " \""
        << escape_text(diagnostic.message) << "\"\n";
  }
  return out.str();
}

void append_slice(std::string_view source, std::size_t start, std::size_t end, std::string& out) {
  start = std::min(start, source.size());
  end = std::min(end, source.size());
  if (end > start) {
    out.append(source.substr(start, end - start));
  }
}

bool reconstruct_node(const hazar::cst::Cst& cst, hazar::cst::NodeId id, std::string& out,
                      std::string& error) {
  if (id >= cst.nodes.size()) {
    error = "node index out of range";
    return false;
  }
  const hazar::cst::Node& node = cst.nodes[id];
  if (node.span.start > node.span.end || node.span.end > cst.source.size()) {
    error = "node span out of range";
    return false;
  }
  if (node.first_child > cst.children.size() ||
      node.child_count > cst.children.size() - node.first_child) {
    error = "child range out of range";
    return false;
  }
  if (node.child_count == 0) {
    append_slice(cst.source, node.span.start, node.span.end, out);
    return true;
  }
  std::size_t cursor = node.span.start;
  for (std::uint32_t i = 0; i < node.child_count; ++i) {
    const hazar::cst::NodeId child_id = cst.children[node.first_child + i];
    if (child_id >= cst.nodes.size()) {
      error = "child index out of range";
      return false;
    }
    const hazar::cst::Node& child = cst.nodes[child_id];
    if (child.span.start < node.span.start || child.span.end > node.span.end) {
      error = "child span outside parent";
      return false;
    }
    if (child.span.start < cursor) {
      error = "child spans overlap or are unordered";
      return false;
    }
    append_slice(cst.source, cursor, child.span.start, out);
    if (!reconstruct_node(cst, child_id, out, error)) {
      return false;
    }
    cursor = child.span.end;
  }
  append_slice(cst.source, cursor, node.span.end, out);
  return true;
}

bool reconstruct(const hazar::cst::Cst& cst, std::string& out, std::string& error) {
  out.clear();
  if (cst.root == hazar::cst::no_node) {
    error = "missing root";
    return false;
  }
  return reconstruct_node(cst, cst.root, out, error);
}

bool validate_cst(const hazar::cst::Cst& cst, const std::string& source, std::string& error) {
  if (cst.source != source) {
    error = "cst source mismatch";
    return false;
  }
  if (cst.root == hazar::cst::no_node || cst.root >= cst.nodes.size()) {
    error = "invalid root";
    return false;
  }
  for (const hazar::cst::Node& node : cst.nodes) {
    if (node.span.start > node.span.end || node.span.end > cst.source.size()) {
      error = "invalid span";
      return false;
    }
    if (node.first_child > cst.children.size() ||
        node.child_count > cst.children.size() - node.first_child) {
      error = "invalid child range";
      return false;
    }
    if (node.name_offset > cst.strings.size() ||
        node.name_length > cst.strings.size() - node.name_offset ||
        node.text_offset > cst.strings.size() ||
        node.text_length > cst.strings.size() - node.text_offset) {
      error = "invalid string range";
      return false;
    }
  }
  for (const hazar::cst::Diagnostic& diagnostic : cst.diagnostics) {
    if (diagnostic.span.start > diagnostic.span.end || diagnostic.span.end > cst.source.size()) {
      error = "invalid diagnostic span";
      return false;
    }
  }
  std::string reconstructed;
  if (!reconstruct(cst, reconstructed, error)) {
    return false;
  }
  if (reconstructed != source) {
    error = "source reconstruction mismatch";
    return false;
  }
  return true;
}

hazar::cst::Cst parse(hazar::VM& vm, const std::string& source) {
  hazar::cst::Reader reader(source);
  return reader.read(vm);
}

hazar::Function make_function(std::uint32_t lower, std::uint32_t upper,
                              hazar::NativeFunction implementation) {
  hazar::Function function;
  function.lower = lower;
  function.upper = upper;
  function.implementation = std::move(implementation);
  return function;
}

const hazar::cst::Node& child_node(const hazar::cst::Cst& cst, const hazar::cst::Node& node,
                                   std::uint32_t index) {
  return cst.nodes.at(cst.children.at(node.first_child + index));
}

std::vector<std::string> child_kinds(const hazar::cst::Cst& cst, const hazar::cst::Node& node) {
  std::vector<std::string> kinds;
  for (std::uint32_t i = 0; i < node.child_count; ++i) {
    kinds.emplace_back(hazar::cst::node_kind_name(child_node(cst, node, i).kind));
  }
  return kinds;
}

bool check(bool condition, std::string_view message, std::size_t& failures) {
  if (!condition) {
    std::cerr << "check failed: " << message << '\n';
    ++failures;
    return false;
  }
  return true;
}

void test_custom_handlers(std::size_t& failures) {
  {
    const std::string source = "*bold* /italic/\n= Title\n= \nplain";
    hazar::VM vm{source};
    hazar::cst::Reader reader(source);
    const hazar::cst::Cst cst = reader.read(vm);
    std::string error;
    check(validate_cst(cst, source, error), "builtin escapes validate: " + error, failures);
    bool saw_bold = false;
    bool saw_italic = false;
    bool saw_heading = false;
    for (const hazar::cst::Node& node : cst.nodes) {
      if (node.kind == hazar::cst::NodeKind::WRAPPING_ESCAPE && cst.name_of(node) == "bold") {
        saw_bold = true;
        check(node.child_count == 1 &&
                  child_node(cst, node, 0).kind == hazar::cst::NodeKind::PLAIN_TEXT &&
                  cst.source_of(child_node(cst, node, 0)) == "bold",
              "bold children reuse content", failures);
      }
      if (node.kind == hazar::cst::NodeKind::WRAPPING_ESCAPE && cst.name_of(node) == "italic") {
        saw_italic = true;
      }
      if (node.kind == hazar::cst::NodeKind::BLOCK_READER_ESCAPE &&
          cst.name_of(node) == "heading1") {
        saw_heading = true;
        check(node.child_count == 1 &&
                  child_node(cst, node, 0).kind == hazar::cst::NodeKind::PLAIN_TEXT &&
                  cst.text_of(child_node(cst, node, 0)) == "Title",
              "heading children reuse content", failures);
      }
    }
    check(saw_bold && saw_italic && saw_heading, "builtin handlers present", failures);
    check(cst.diagnostics.empty(), "empty heading falls back without diagnostics", failures);
  }
  {
    const std::string source = "%abc% &xyz& $boom$ ~later~ ^bad^";
    hazar::VM vm{source};
    vm.wrap_escapes.insert(
        "%",
        make_function(
            1, hazar::VARIADIC,
            [](hazar::VM& inner, std::span<hazar::Value> args, std::vector<hazar::Value>& emissions,
               hazar::SourceLocation location) -> hazar::Result {
              (void)args;
              emissions.push_back(hazar::Value::from_int(42, location));
              const hazar::Value text =
                  hazar::Value::from_string(inner.heap.allocate_string("tail"), location);
              std::vector<hazar::Value> fields;
              hazar::GCRoot fields_root(inner.heap, &fields);
              fields.push_back(
                  hazar::Value::from_string(inner.heap.allocate_string("field"), location));
              emissions.push_back(text);
              emissions.push_back(inner.make_object(
                  inner.intern("boxed"),
                  std::span<const hazar::Value>(fields.data(), fields.size()), location));
              return hazar::Result::normal();
            }));
    vm.wrap_escapes.insert(
        "&", make_function(1, hazar::VARIADIC,
                           [](hazar::VM& inner, std::span<hazar::Value>, std::vector<hazar::Value>&,
                              hazar::SourceLocation) -> hazar::Result {
                             inner.read_context->fail_handler();
                             return hazar::Result::normal();
                           }));
    vm.wrap_escapes.insert(
        "$", make_function(1, hazar::VARIADIC,
                           [](hazar::VM&, std::span<hazar::Value>, std::vector<hazar::Value>&,
                              hazar::SourceLocation) -> hazar::Result {
                             return hazar::Result::interrupt();
                           }));
    vm.wrap_escapes.insert(
        "^", make_function(
                 1, hazar::VARIADIC,
                 [](hazar::VM& inner, std::span<hazar::Value>, std::vector<hazar::Value>& emissions,
                    hazar::SourceLocation location) -> hazar::Result {
                   std::vector<hazar::Value> fields;
                   hazar::GCRoot fields_root(inner.heap, &fields);
                   fields.push_back(
                       hazar::Value::from_string(inner.heap.allocate_string("oops"), location));
                   emissions.push_back(inner.make_object(
                       *inner.error_symbol,
                       std::span<const hazar::Value>(fields.data(), fields.size()), location));
                   return hazar::Result::normal();
                 }));
    vm.read_escapes.insert(
        "~",
        hazar::ReadingHandler{
            true,
            make_function(
                0, 0,
                [](hazar::VM& inner, std::span<hazar::Value>, std::vector<hazar::Value>& emissions,
                   hazar::SourceLocation location) -> hazar::Result {
                  std::vector<hazar::Value> fields;
                  hazar::GCRoot fields_root(inner.heap, &fields);
                  fields.push_back(hazar::Value::from_symbol(inner.intern("tag"), location));
                  emissions.push_back(inner.make_object(
                      inner.intern("badge"),
                      std::span<const hazar::Value>(fields.data(), fields.size()), location));
                  return hazar::Result::normal();
                })});
    hazar::cst::Reader reader(source);
    const hazar::cst::Cst cst = reader.read(vm);
    std::string error;
    check(validate_cst(cst, source, error), "custom escapes validate: " + error, failures);
    bool saw_multi = false;
    bool saw_fail = false;
    bool saw_interrupt = false;
    bool saw_inline = false;
    bool saw_error = false;
    for (const hazar::cst::Node& node : cst.nodes) {
      if (node.kind == hazar::cst::NodeKind::WRAPPING_ESCAPE && node.span.start == 0 &&
          node.span.end == 5) {
        saw_multi = true;
        const std::vector<std::string> kinds = child_kinds(cst, node);
        check(kinds == std::vector<std::string>{"INT_VALUE", "STRING_VALUE", "WRAPPING_ESCAPE"},
              "multi emission conversion", failures);
        check(child_node(cst, node, 2).name_length != 0 &&
                  cst.name_of(child_node(cst, node, 2)) == "boxed",
              "nested constructor conversion", failures);
      }
      if (node.kind == hazar::cst::NodeKind::PLAIN_TEXT &&
          cst.source_of(node).find("&xyz&") != std::string_view::npos) {
        saw_fail = true;
      }
      if (node.kind == hazar::cst::NodeKind::WRAPPING_ESCAPE &&
          (node.flags & hazar::cst::flags::DIAGNOSTIC) != 0 && cst.name_of(node) == "error") {
        saw_error = true;
      }
      if (node.kind == hazar::cst::NodeKind::WRAPPING_ESCAPE &&
          (node.flags & hazar::cst::flags::DIAGNOSTIC) != 0 && cst.name_of(node).empty()) {
        saw_interrupt = true;
      }
      if (node.kind == hazar::cst::NodeKind::INLINE_READER_ESCAPE && cst.name_of(node) == "badge") {
        saw_inline = true;
      }
    }
    check(saw_multi, "multi emission node present", failures);
    check(saw_fail, "handler failure fallback plaintext", failures);
    check(saw_interrupt, "interrupt creates diagnostic escape", failures);
    check(saw_inline, "inline reader handler present", failures);
    check(saw_error, "error constructor diagnostic node", failures);
    bool saw_interrupt_diagnostic = false;
    bool saw_error_diagnostic = false;
    for (const hazar::cst::Diagnostic& diagnostic : cst.diagnostics) {
      if (diagnostic.severity == hazar::cst::DiagnosticSeverity::ERROR &&
          diagnostic.span.start == source.find('$') &&
          diagnostic.message == "reader handler interrupted") {
        saw_interrupt_diagnostic = true;
      }
      if (diagnostic.severity == hazar::cst::DiagnosticSeverity::ERROR &&
          diagnostic.span.start == source.find('^') && diagnostic.message == "oops") {
        saw_error_diagnostic = true;
      }
    }
    check(saw_interrupt_diagnostic, "interrupt diagnostic", failures);
    check(saw_error_diagnostic, "error constructor diagnostic", failures);
  }
  {
    const std::string source = "~ quoted\ntext = Heading\nnext\n";
    hazar::VM vm{source};
    vm.read_escapes.insert(
        "~",
        hazar::ReadingHandler{
            false,
            make_function(
                0, 0,
                [](hazar::VM& inner, std::span<hazar::Value>, std::vector<hazar::Value>& emissions,
                   hazar::SourceLocation) -> hazar::Result {
                  hazar::ReadContext& context = *inner.read_context;
                  while (!context.at_end() && (context.peek() == ' ' || context.peek() == '\t')) {
                    context.advance(1);
                  }
                  std::vector<hazar::Value> content;
                  std::vector<hazar::Value> warnings;
                  hazar::GCRoot content_root(inner.heap, &content);
                  hazar::GCRoot warnings_root(inner.heap, &warnings);
                  context.read_line_contents(inner, content, warnings);
                  if (content.empty()) {
                    context.fail_handler();
                    return hazar::Result::normal();
                  }
                  if (!context.at_end() && context.peek() == '\r') {
                    context.advance(1);
                    if (!context.at_end() && context.peek() == '\n') {
                      context.advance(1);
                    }
                  } else if (!context.at_end() && context.peek() == '\n') {
                    context.advance(1);
                  }
                  const hazar::SourceLocation location = context.current_location();
                  emissions.push_back(inner.make_object(
                      inner.intern("quote"),
                      std::span<const hazar::Value>(content.data(), content.size()), location));
                  return hazar::Result::normal();
                })});
    hazar::cst::Reader reader(source);
    const hazar::cst::Cst cst = reader.read(vm);
    std::string error;
    check(validate_cst(cst, source, error), "block reader validate: " + error, failures);
    bool saw_quote = false;
    bool saw_heading = false;
    for (const hazar::cst::Node& node : cst.nodes) {
      if (node.kind == hazar::cst::NodeKind::BLOCK_READER_ESCAPE && cst.name_of(node) == "quote") {
        saw_quote = true;
        check(node.child_count == 1 && cst.text_of(child_node(cst, node, 0)) == "quoted",
              "block reader content reused", failures);
      }
      if (node.kind == hazar::cst::NodeKind::BLOCK_READER_ESCAPE &&
          cst.name_of(node) == "heading2") {
        saw_heading = true;
      }
    }
    check(saw_quote, "custom block reader node", failures);
    check(!saw_heading, "builtin block reader not triggered mid-line", failures);
  }
}
}

int main(int argc, char** argv) {
  const std::filesystem::path cases_dir =
      argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("test/cst_cases");
  std::size_t failures = 0;

  if (std::filesystem::exists(cases_dir)) {
    std::vector<std::filesystem::path> cases;
    for (const auto& entry : std::filesystem::directory_iterator(cases_dir)) {
      if (!entry.is_regular_file()) {
        continue;
      }
      const std::string name = entry.path().filename().string();
      if (ends_with(name, "_expected")) {
        continue;
      }
      cases.push_back(entry.path());
    }
    std::sort(cases.begin(), cases.end());
    for (const auto& path : cases) {
      const std::string name = path.filename().string();
      const std::filesystem::path expected_path = path.string() + "_expected";
      if (!std::filesystem::exists(expected_path)) {
        std::cerr << name << ": missing expected file\n";
        ++failures;
        continue;
      }
      const std::string input = read_file(path);
      const std::string expected = read_file(expected_path);
      hazar::VM vm{std::string(input)};
      const hazar::cst::Cst cst = parse(vm, input);
      std::string error;
      if (!validate_cst(cst, input, error)) {
        std::cerr << name << ": " << error << '\n';
        ++failures;
        continue;
      }
      const std::string actual = dump_cst(cst);
      if (actual != expected) {
        std::cerr << name << ": mismatch\n--- expected ---\n"
                  << expected << "--- actual ---\n"
                  << actual << "----------------\n";
        ++failures;
      }
    }
  } else {
    std::cerr << "cases directory not found: " << cases_dir << '\n';
    return 1;
  }

  test_custom_handlers(failures);
  if (failures > 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "cst tests passed\n";
  return 0;
}
