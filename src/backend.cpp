#include <hazar/backend.hpp>

#include <hazar/vm.hpp>

#include <utility>

namespace hazar {

void Backend::set_value_handler(ValueType type, BackendHandler handler) {
  const auto index = static_cast<std::size_t>(type);
  if (index < value_handlers.size()) {
    value_handlers[index] = std::move(handler);
  }
}

void Backend::set_constructor_handler(SymbolId constructor, BackendHandler handler) {
  constructor_handlers.insert_or_assign(constructor, std::move(handler));
}

void Backend::set_constructor_handler(VM& vm, std::string_view name, BackendHandler handler) {
  if (const auto constructor = vm.ctor_symbol(name)) {
    set_constructor_handler(*constructor, std::move(handler));
  }
}

void Backend::set_default_handler(BackendHandler handler) { default_handler = std::move(handler); }

void Backend::convert(VM& vm, std::span<const Value> values, std::ostream& out) {
  for (const Value& value : values) {
    convert_value(vm, value, out);
  }
}

void Backend::convert_value(VM& vm, const Value& value, std::ostream& out) {
  const BackendHandler* handler = nullptr;
  if (value.is_object() && value.object != nullptr) {
    if (const auto found = constructor_handlers.find(value.object->ctor_symbol);
        found != constructor_handlers.end()) {
      handler = &found->second;
    }
  }
  if (handler == nullptr) {
    const auto index = static_cast<std::size_t>(value.type);
    if (index < value_handlers.size() && value_handlers[index]) {
      handler = &*value_handlers[index];
    }
  }
  if (handler == nullptr && default_handler) {
    handler = &default_handler;
  }
  if (handler != nullptr) {
    (*handler)(*this, vm, value, out);
  }
}

}
