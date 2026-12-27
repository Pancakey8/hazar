#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include <hazar/value.hpp>

namespace hazar {

struct VM;

struct ReadCheckpoint {
  std::size_t id = 0;
};

struct ReadContext {
  virtual ~ReadContext() = default;

  virtual bool at_end() const = 0;
  virtual char peek() const = 0;
  virtual std::string_view remaining() const = 0;
  virtual bool starts_with(std::string_view text) const = 0;
  virtual bool at_beginning_of_line() const = 0;
  virtual void advance(std::size_t count) = 0;
  virtual void skip_ws() = 0;
  virtual void read_line_contents(VM& vm, std::vector<Value>& emissions,
                                  std::vector<Value>& warnings) = 0;
  virtual void parse_inline_content(VM& vm, std::vector<Value>& emissions,
                                    std::vector<Value>& warnings, std::string_view stops,
                                    bool trim_outer) = 0;
  virtual bool consume_line_ending() = 0;
  virtual std::size_t offset() const = 0;
  virtual SourceLocation location(std::size_t start, std::size_t end) const = 0;
  virtual std::string_view indentation() const = 0;
  virtual ReadCheckpoint checkpoint() = 0;
  virtual void restore_checkpoint(ReadCheckpoint checkpoint) = 0;
  virtual void commit_checkpoint(ReadCheckpoint checkpoint) = 0;
  virtual void fail_handler() = 0;
  virtual SourceLocation current_location() const = 0;
  virtual std::string_view source_text() const = 0;
};

struct ReadContextScope {
  VM& vm;
  ReadContext* previous;

  ReadContextScope(VM& target, ReadContext& context);
  ~ReadContextScope();

  ReadContextScope(const ReadContextScope&) = delete;
  ReadContextScope& operator=(const ReadContextScope&) = delete;
  ReadContextScope(ReadContextScope&&) = delete;
  ReadContextScope& operator=(ReadContextScope&&) = delete;
};

}
