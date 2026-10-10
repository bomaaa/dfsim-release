#include "dot_parser.h"

#include <cctype>
#include <fstream>
#include <sstream>

#include "errors.h"

namespace {

enum class TokType { Ident, String, LBrace, RBrace, LBracket, RBracket, Equals, Comma, Semi, Arrow, End };

struct Token {
  TokType type;
  std::string text;
  int line;
};

// '.' is included so a bare (unquoted) decimal literal like `value=0.0010`
// tokenizes as one identifier rather than splitting at the '.' and hitting
// "unexpected character" on it. Never ambiguous with anything else in this
// dialect (no port/compass-point '.' syntax is supported).
bool is_ident_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
}

class Lexer {
 public:
  Lexer(const std::string& src, const std::string& filename) : src_(src), filename_(filename) {}

  Token next() {
    skip_ws_and_comments();
    if (pos_ >= src_.size()) return {TokType::End, "", line_};
    char c = src_[pos_];
    int start_line = line_;
    if (c == '{') { pos_++; return {TokType::LBrace, "{", start_line}; }
    if (c == '}') { pos_++; return {TokType::RBrace, "}", start_line}; }
    if (c == '[') { pos_++; return {TokType::LBracket, "[", start_line}; }
    if (c == ']') { pos_++; return {TokType::RBracket, "]", start_line}; }
    if (c == '=') { pos_++; return {TokType::Equals, "=", start_line}; }
    if (c == ',') { pos_++; return {TokType::Comma, ",", start_line}; }
    if (c == ';') { pos_++; return {TokType::Semi, ";", start_line}; }
    if (c == '-' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '>') {
      pos_ += 2;
      return {TokType::Arrow, "->", start_line};
    }
    if (c == '"') return read_string();
    if (is_ident_char(c)) return read_ident();
    // A leading '-' not immediately followed by '>' (already handled
    // above as an edge arrow) starts a negative bare numeric literal --
    // e.g. an attribute value like `value=-1.3333`, as seen in real
    // external DFG dumps (benchmarks/blackscholes_dfg.dot's constant
    // nodes). Deliberately not folded into is_ident_char() itself: that
    // would risk swallowing a `->` immediately following a bare
    // identifier (e.g. `a-1->b`) into the identifier instead of
    // recognizing the arrow -- this only ever fires for a '-' at the
    // very *start* of a token, matching how every real file seen so far
    // actually uses it (a value's leading sign, never a dash embedded
    // inside a longer name).
    if (c == '-' && pos_ + 1 < src_.size() && is_ident_char(src_[pos_ + 1])) return read_ident();
    fail("unexpected character '" + std::string(1, c) + "'");
    return {TokType::End, "", start_line};  // unreachable, fail() throws
  }

 private:
  [[noreturn]] void fail(const std::string& msg) {
    throw LoadError(filename_ + ":" + std::to_string(line_) + ": " + msg);
  }

  void skip_ws_and_comments() {
    for (;;) {
      while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
        if (src_[pos_] == '\n') line_++;
        pos_++;
      }
      if (pos_ + 1 < src_.size() && src_[pos_] == '/' && src_[pos_ + 1] == '/') {
        while (pos_ < src_.size() && src_[pos_] != '\n') pos_++;
        continue;
      }
      if (pos_ + 1 < src_.size() && src_[pos_] == '/' && src_[pos_ + 1] == '*') {
        pos_ += 2;
        while (pos_ + 1 < src_.size() && !(src_[pos_] == '*' && src_[pos_ + 1] == '/')) {
          if (src_[pos_] == '\n') line_++;
          pos_++;
        }
        if (pos_ + 1 >= src_.size()) fail("unterminated block comment");
        pos_ += 2;
        continue;
      }
      break;
    }
  }

  Token read_string() {
    int start_line = line_;
    pos_++;  // skip opening quote
    std::string out;
    while (pos_ < src_.size() && src_[pos_] != '"') {
      if (src_[pos_] == '\\' && pos_ + 1 < src_.size()) {
        out += src_[pos_ + 1];
        pos_ += 2;
      } else {
        if (src_[pos_] == '\n') line_++;
        out += src_[pos_];
        pos_++;
      }
    }
    if (pos_ >= src_.size()) fail("unterminated string literal");
    pos_++;  // skip closing quote
    return {TokType::String, out, start_line};
  }

  Token read_ident() {
    int start_line = line_;
    size_t s = pos_;
    // Optional leading '-' (a negative numeric literal; see next()'s own
    // comment on why this isn't just folded into is_ident_char).
    if (pos_ < src_.size() && src_[pos_] == '-') pos_++;
    while (pos_ < src_.size() && is_ident_char(src_[pos_])) pos_++;
    return {TokType::Ident, src_.substr(s, pos_ - s), start_line};
  }

  const std::string& src_;
  std::string filename_;
  size_t pos_ = 0;
  int line_ = 1;
};

class Parser {
 public:
  Parser(const std::string& src, const std::string& filename)
      : lexer_(src, filename), filename_(filename) {
    advance();
  }

  DotGraph parse() {
    DotGraph g;
    expect_ident("digraph");
    // Optional graph name -- a bare identifier or a quoted string (real
    // Graphviz output commonly quotes it, e.g. `digraph "some.name" {`).
    if (cur_.type == TokType::Ident || cur_.type == TokType::String) advance();
    expect(TokType::LBrace);
    while (cur_.type != TokType::RBrace) {
      if (cur_.type == TokType::End) fail("unexpected end of file, expected '}'");
      parse_stmt(g);
    }
    expect(TokType::RBrace);
    return g;
  }

 private:
  void advance() { cur_ = lexer_.next(); }

  [[noreturn]] void fail(const std::string& msg) {
    throw LoadError(filename_ + ":" + std::to_string(cur_.line) + ": " + msg);
  }

  void expect(TokType t) {
    if (cur_.type != t) fail("unexpected token '" + cur_.text + "'");
    advance();
  }

  void expect_ident(const std::string& text) {
    if (cur_.type != TokType::Ident || cur_.text != text) fail("expected '" + text + "'");
    advance();
  }

  std::string expect_id_or_string() {
    if (cur_.type != TokType::Ident && cur_.type != TokType::String) {
      fail("expected an identifier or quoted string");
    }
    std::string t = cur_.text;
    advance();
    return t;
  }

  AttrList parse_optional_attr_list() {
    AttrList attrs;
    if (cur_.type != TokType::LBracket) return attrs;
    advance();
    while (cur_.type != TokType::RBracket) {
      std::string key = expect_id_or_string();
      expect(TokType::Equals);
      std::string val = expect_id_or_string();
      attrs.map[key] = val;
      // Real DOT treats ',' as an optional separator between key=value
      // pairs -- whitespace alone is also valid (e.g. Graphviz's own
      // dot-printer emits `graph [fontname=Courier fontsize=14 ...]` with
      // no commas at all), so consume one if present but don't require it.
      if (cur_.type == TokType::Comma) advance();
    }
    expect(TokType::RBracket);
    return attrs;
  }

  void parse_stmt(DotGraph& g) {
    int line = cur_.line;
    std::string id1 = expect_id_or_string();
    if (cur_.type == TokType::Equals) {
      // DOT also allows a bare `ID = ID ;` statement to set a single
      // graph/subgraph attribute directly (equivalent to putting it in a
      // `graph [...]` list) -- e.g. `label="foo";` at the top of a real
      // Graphviz dump. Cosmetic only; consumed and discarded like the
      // graph/node/edge default-attribute statements below.
      advance();
      expect_id_or_string();
      if (cur_.type == TokType::Semi) advance();
      return;
    }
    if (cur_.type == TokType::Arrow) {
      std::vector<std::string> chain{id1};
      while (cur_.type == TokType::Arrow) {
        advance();
        chain.push_back(expect_id_or_string());
      }
      AttrList attrs = parse_optional_attr_list();
      if (cur_.type == TokType::Semi) advance();
      for (size_t i = 0; i + 1 < chain.size(); ++i) {
        g.edge_decls.push_back({chain[i], chain[i + 1], attrs, line});
      }
    } else {
      AttrList attrs = parse_optional_attr_list();
      if (cur_.type == TokType::Semi) advance();
      // Graphviz reserves the bare words graph/node/edge followed by an
      // attr list as *default-attribute* statements (e.g. `node
      // [fontname=Courier]` sets a default for subsequently-declared
      // nodes), not a literal node declaration -- exactly like real DOT,
      // where you'd have to quote "graph" to use it as an actual node
      // name. We don't implement default-attribute inheritance (nothing
      // we care about -- opcode, file, depth, ... -- is ever left to a
      // default in practice), so these are simply discarded.
      if (id1 == "graph" || id1 == "node" || id1 == "edge") return;
      g.node_decls.push_back({id1, attrs, line});
    }
  }

  Lexer lexer_;
  std::string filename_;
  Token cur_{};
};

}  // namespace

DotGraph parse_dot_file(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw LoadError("cannot open graph file '" + path + "'");
  std::ostringstream ss;
  ss << in.rdbuf();
  std::string src = ss.str();
  Parser parser(src, path);
  return parser.parse();
}
