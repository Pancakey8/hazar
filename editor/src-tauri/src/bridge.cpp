#include "bridge.hpp"

#include <hazar/pipeline.hpp>

#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>

namespace hazar_editor {

rust::String run_document(rust::Str source) {
  try {
    const std::string_view input(source.data(), source.size());
    const hazar::pipeline::Result result = hazar::pipeline::run(input);
    const std::string json = hazar::pipeline::to_json(result);
    return rust::String(json);
  } catch (const std::exception& error) {
    throw std::runtime_error(error.what());
  } catch (...) {
    throw std::runtime_error("document run failed");
  }
}

}
