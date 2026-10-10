#pragma once
#include <string>

#include "dot_parser.h"

// Small validated-attribute-parsing helpers shared by every DOT-dialect
// loader (graph.cpp, mapped_graph.cpp), so they can't silently diverge on
// shared behavior -- same rationale as topology.h/hex_file.h.

// Parses an integer attribute, enforcing >= min_val. If the attribute is
// absent, returns default_val without validating it against min_val (this
// lets callers use out-of-range sentinels, e.g. expect_count's -1
// "unset"). Throws LoadError (naming `node_name` and `key`) on a
// malformed or out-of-range value.
int parse_int_attr(const AttrList& attrs, const std::string& key, const std::string& node_name,
                    int min_val, int default_val);
