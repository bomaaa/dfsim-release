#pragma once
#include <string>

#include "memory_region.h"

// A new, separate sparse file format for initializing/dumping a
// MemoryRegion's contents -- deliberately NOT an extension of hex_file.h,
// whose own doc comment commits it to strictly positional, address-free
// values (one value per line, position implies which input index it is).
// A memory image instead needs an explicit address per value, since real
// address spaces are sparse (a nonzero `base=`, large gaps between
// touched words).
//
// File format: one `<addr_hex>:<data_hex>` entry per line, both exactly 8
// hex digits, no "0x" prefix (matching hex_file.h's own digit convention).
// `#` starts a comment running to end of line; blank lines are skipped
// (same conventions as hex_file.cpp/fu_config.cpp). addr must be a
// multiple of 4 (word-aligned byte address); a duplicate addr across
// lines is a load error (ambiguous initial value), not last-one-wins.
//
//   # comment
//   00001000:3F800000
//   00001004:40000000
//   # gap is fine -- this is a sparse image, not a dense dump
//   00002000:00000000
//
// load_mem_image/dump_mem_image are free functions, not MemoryRegion
// methods, so memory_region.h/.cpp stays free of file-IO/LoadError
// concerns -- same division of responsibility hex_file.h/fu_config.h
// already establish for this project's other loaders.

// Throws LoadError on a missing file, a malformed line, a misaligned
// address, or a duplicate address.
void load_mem_image(const std::string& path, MemoryRegion& region);

// Writes `region`'s current contents in the same format, address-sorted
// (deterministic, diffable output). Throws LoadError if the file can't be
// opened for writing.
void dump_mem_image(const std::string& path, const MemoryRegion& region);
