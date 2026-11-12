#include "TreeInput.h"

#include <cstring>

namespace tree_input {

namespace {

#define LEAF(s) Node{nullptr, s, nullptr, 0}
#define ULEAF(s) \
  Node { nullptr, s, nullptr, kUpperLabel }
#define GROUP(label, kids) Node{label, nullptr, kids, 0}

// ---- Uniform 64 (passwords; also what # borrows from) ----------------------
const Node U_ABCD[] = {LEAF("a"), LEAF("b"), LEAF("c"), LEAF("d")};
const Node U_EFGH[] = {LEAF("e"), LEAF("f"), LEAF("g"), LEAF("h")};
const Node U_IJKL[] = {LEAF("i"), LEAF("j"), LEAF("k"), LEAF("l")};
const Node U_MNOP[] = {LEAF("m"), LEAF("n"), LEAF("o"), LEAF("p")};
const Node U_QRST[] = {LEAF("q"), LEAF("r"), LEAF("s"), LEAF("t")};
const Node U_UVWX[] = {LEAF("u"), LEAF("v"), LEAF("w"), LEAF("x")};
const Node U_YZ[] = {LEAF("y"), LEAF("z"), LEAF("-"), LEAF("_")};
const Node U_PUNCT[] = {LEAF("."), LEAF("@"), LEAF("'"), LEAF(",")};
const Node U_0123[] = {LEAF("0"), LEAF("1"), LEAF("2"), LEAF("3")};
const Node U_4567[] = {LEAF("4"), LEAF("5"), LEAF("6"), LEAF("7")};
const Node U_89[] = {LEAF("8"), LEAF("9"), LEAF("+"), LEAF("=")};
const Node U_SLASH[] = {LEAF("/"), LEAF(":"), LEAF(";"), LEAF("?")};
const Node U_BANG[] = {LEAF("!"), LEAF("#"), LEAF("$"), LEAF("%")};
const Node U_AMP[] = {LEAF("&"), LEAF("*"), LEAF("("), LEAF(")")};
const Node U_BRACK[] = {LEAF("["), LEAF("]"), LEAF("{"), LEAF("}")};
// The design lists `"~^` (63 characters); the backslash fills the 64th slot.
const Node U_QUOTE[] = {LEAF("\""), LEAF("~"), LEAF("^"), LEAF("\\")};

const Node U_AP[] = {GROUP(nullptr, U_ABCD), GROUP(nullptr, U_EFGH), GROUP(nullptr, U_IJKL), GROUP(nullptr, U_MNOP)};
const Node U_QZ[] = {GROUP(nullptr, U_QRST), GROUP(nullptr, U_UVWX), GROUP(nullptr, U_YZ), GROUP(nullptr, U_PUNCT)};
const Node U_09[] = {GROUP(nullptr, U_0123), GROUP(nullptr, U_4567), GROUP(nullptr, U_89), GROUP(nullptr, U_SLASH)};
const Node U_SYM[] = {GROUP(nullptr, U_BANG), GROUP(nullptr, U_AMP), GROUP(nullptr, U_BRACK), GROUP(nullptr, U_QUOTE)};

// "a–p" etc. (en dash).
const Node U_ROOT_KIDS[] = {GROUP("a\xe2\x80\x93p", U_AP), GROUP("q\xe2\x80\x93z", U_QZ),
                            GROUP("0\xe2\x80\x93"
                                  "9",
                                  U_09),
                            GROUP("SYM", U_SYM)};
const Node U_ROOT = GROUP("", U_ROOT_KIDS);

// ---- Weighted (default) ----------------------------------------------------
const Node W_INSH[] = {ULEAF("i"), ULEAF("n"), ULEAF("s"), ULEAF("h")};
const Node W_ETAO[] = {ULEAF("e"), ULEAF("t"), ULEAF("a"), ULEAF("o")};
const Node W_RDLC[] = {ULEAF("r"), ULEAF("d"), ULEAF("l"), ULEAF("c")};
const Node W_UMWF[] = {ULEAF("u"), ULEAF("m"), ULEAF("w"), ULEAF("f")};
const Node W_GYPB[] = {ULEAF("g"), ULEAF("y"), ULEAF("p"), ULEAF("b")};
const Node W_VKJX[] = {ULEAF("v"), ULEAF("k"), ULEAF("j"), ULEAF("x")};
// # descends into the uniform tree for one character (digits, symbols, comma).
const Node W_QZ[] = {ULEAF("q"), ULEAF("z"), LEAF("."), GROUP("#", U_ROOT_KIDS)};
const Node W_MORE[] = {GROUP(nullptr, W_UMWF), GROUP(nullptr, W_GYPB), GROUP(nullptr, W_VKJX), GROUP(nullptr, W_QZ)};
const Node W_ROOT_KIDS[] = {GROUP(nullptr, W_INSH), GROUP(nullptr, W_ETAO), GROUP(nullptr, W_RDLC),
                            GROUP("MORE", W_MORE)};
const Node W_ROOT = GROUP("", W_ROOT_KIDS);

#undef LEAF
#undef ULEAF
#undef GROUP

bool isAsciiLower(const char c) { return c >= 'a' && c <= 'z'; }

}  // namespace

const Node* Engine::root(const Tree t) { return t == Tree::Uniform ? &U_ROOT : &W_ROOT; }

void Engine::reset(const Tree base) {
  base_ = base;
  caps_ = Caps::Off;
  depth_ = 0;
}

const Node* Engine::current() const { return depth_ > 0 ? stack_[depth_ - 1] : root(base_); }

bool Engine::inUniform() const {
  if (base_ == Tree::Uniform) return true;
  for (int i = 0; i < depth_; i++) {
    if (stack_[i]->kids == U_ROOT_KIDS) return true;
  }
  return false;
}

TapResult Engine::tap(const int key) {
  TapResult r;
  if (key < 0 || key >= kKeys) return r;
  const Node* node = current();
  if (!node->kids) return r;
  const Node* child = &node->kids[key];
  if (isEmpty(child)) return r;
  if (isLeaf(child)) {
    applyCaps(child->out, caps_, r.out);
    if (caps_ == Caps::Once) caps_ = Caps::Off;
    depth_ = 0;
    r.kind = TapResult::Kind::Committed;
    return r;
  }
  if (depth_ >= kMaxDepth) return r;
  stack_[depth_++] = child;
  r.kind = TapResult::Kind::Picked;
  return r;
}

bool Engine::undo() {
  if (depth_ == 0) return false;
  depth_--;
  return true;
}

void Engine::cycleCaps() { caps_ = caps_ == Caps::Off ? Caps::Once : caps_ == Caps::Once ? Caps::Locked : Caps::Off; }

void Engine::applyCaps(const char* in, const Caps caps, char out[8]) {
  const size_t n = strnlen(in, 7);
  memcpy(out, in, n);
  out[n] = '\0';
  if (caps != Caps::Off && n == 1 && isAsciiLower(out[0])) out[0] = static_cast<char>(out[0] - 'a' + 'A');
}

std::string Engine::label(const Node* n, const Caps caps) {
  if (isEmpty(n)) return {};
  if (isLeaf(n)) {
    char buf[8];
    applyCaps(n->out, (n->flags & kUpperLabel) ? Caps::Once : caps, buf);
    return buf;
  }
  if (n->label) return n->label;
  std::string s;
  for (int i = 0; i < kKeys; i++) s += label(&n->kids[i], caps);
  return s;
}

std::string Engine::keyLabel(const Node* node, const int key) const {
  if (!node || !node->kids || key < 0 || key >= kKeys) return {};
  return label(&node->kids[key], caps_);
}

int Engine::pathLabels(std::string out[], const int max) const {
  int n = 0;
  for (int i = 0; i < depth_ && n < max; i++) out[n++] = label(stack_[i], caps_);
  return n;
}

int Engine::accentForms(const char* typed, const char* forms[kKeys]) {
  struct Row {
    char base;
    const char* lower[kKeys];
    const char* upper[kKeys];
  };
  // French frequency first: é before è, à before â.
  static const Row kRows[] = {
      {'e', {"\xc3\xa9", "\xc3\xa8", "\xc3\xaa", "\xc3\xab"}, {"\xc3\x89", "\xc3\x88", "\xc3\x8a", "\xc3\x8b"}},
      {'a', {"\xc3\xa0", "\xc3\xa2", "\xc3\xa4", "\xc3\xa6"}, {"\xc3\x80", "\xc3\x82", "\xc3\x84", "\xc3\x86"}},
      {'u', {"\xc3\xb9", "\xc3\xbb", "\xc3\xbc", nullptr}, {"\xc3\x99", "\xc3\x9b", "\xc3\x9c", nullptr}},
      {'i', {"\xc3\xae", "\xc3\xaf", nullptr, nullptr}, {"\xc3\x8e", "\xc3\x8f", nullptr, nullptr}},
      {'o', {"\xc3\xb4", "\xc3\xb6", "\xc5\x93", nullptr}, {"\xc3\x94", "\xc3\x96", "\xc5\x92", nullptr}},
      {'c', {"\xc3\xa7", nullptr, nullptr, nullptr}, {"\xc3\x87", nullptr, nullptr, nullptr}},
  };
  for (int i = 0; i < kKeys; i++) forms[i] = nullptr;
  if (!typed || !typed[0] || typed[1]) return 0;
  const bool upper = typed[0] >= 'A' && typed[0] <= 'Z';
  const char base = upper ? static_cast<char>(typed[0] - 'A' + 'a') : typed[0];
  for (const Row& row : kRows) {
    if (row.base != base) continue;
    int n = 0;
    for (int i = 0; i < kKeys; i++) {
      forms[i] = upper ? row.upper[i] : row.lower[i];
      if (forms[i]) n++;
    }
    return n;
  }
  return 0;
}

}  // namespace tree_input
