#pragma once
#include <cstdint>
#include <string>
#include <vector>

// §4.4 hex file format: one 32-bit value per line, 8 hex digits, no "0x"
// prefix, upper or lower case. Blank lines and lines starting with '#' are
// skipped. Throws LoadError on a missing file or a malformed line.
// `node_name` is only used to make the error message point at the right
// node. Shared by every loader that reads input dataflits (load_from_dot,
// load_from_mapped_dot, ...) so the format/error-message never drifts.
std::vector<uint32_t> load_hex_file(const std::string& path, const std::string& node_name);
