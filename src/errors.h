#pragma once
#include <stdexcept>
#include <string>

// Thrown for any load-time / graph-validation failure (§6.1, §6.2). Caught in
// main() and mapped to exit code 1.
class LoadError : public std::runtime_error {
 public:
  explicit LoadError(const std::string& msg) : std::runtime_error(msg) {}
};

// Thrown for a runtime fatal condition that must not be silently swallowed
// (currently: integer divide-by-zero, §4.3). Caught in main() and mapped to
// exit code 3.
class FatalRuntimeError : public std::runtime_error {
 public:
  explicit FatalRuntimeError(const std::string& msg) : std::runtime_error(msg) {}
};
