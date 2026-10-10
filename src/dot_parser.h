#pragma once
#include <string>
#include <unordered_map>
#include <vector>

// Small in-memory representation of the accepted DOT subset (§7.3): a
// digraph block, plain node declarations with key=value attribute lists,
// plain a -> b edges with optional key=value attribute lists, // and /* */
// comments. No subgraphs, no HTML labels, no full Graphviz grammar.
struct AttrList {
  std::unordered_map<std::string, std::string> map;
  bool has(const std::string& k) const { return map.count(k) != 0; }
  const std::string* find(const std::string& k) const {
    auto it = map.find(k);
    return it == map.end() ? nullptr : &it->second;
  }
};

struct DotNodeDecl {
  std::string name;
  AttrList attrs;
  int line;
};

struct DotEdgeDecl {
  std::string from, to;
  AttrList attrs;
  int line;
};

struct DotGraph {
  std::vector<DotNodeDecl> node_decls;
  std::vector<DotEdgeDecl> edge_decls;
};

// Throws LoadError (with file:line context) on any syntax error.
DotGraph parse_dot_file(const std::string& path);
