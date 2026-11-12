#pragma once
// Button-tree text input (Deck design "Button-tree text input").
//
// Four front keys (BACK, OK, LEFT, RIGHT, read left to right) narrow a group
// until one character is left. Two trees:
//   Weighted (default): the 12 most frequent letters in 2 taps, the rest in 3;
//     RIGHT is always MORE, and MORE > QZ.# > # borrows one character from the
//     uniform tree.
//   Uniform (passwords): 64 characters, every one exactly 3 taps.
//
// Pure state, no Arduino, no drawing: the activity feeds it taps and draws
// what it reports. Tests: test/tree_input.
#include <cstddef>
#include <cstdint>
#include <string>

namespace tree_input {

enum class Tree : uint8_t { Weighted, Uniform };
enum class Caps : uint8_t { Off, Once, Locked };

constexpr int kKeys = 4;

struct Node {
  const char* label;  // group label; nullptr = concatenation of the children's labels
  const char* out;    // leaf: the character typed (UTF-8, lowercase); nullptr for a group
  const Node* kids;   // group: kKeys children (an entry with neither out nor kids is an empty slot)
  uint8_t flags;
};

enum NodeFlags : uint8_t {
  kUpperLabel = 1,  // leaf shown in capitals whatever the caps state (weighted letters)
};

struct TapResult {
  enum class Kind : uint8_t { Ignored, Picked, Committed } kind = Kind::Ignored;
  char out[8] = {};  // Committed: the character with caps applied
};

class Engine {
 public:
  void reset(Tree base);
  Tree base() const { return base_; }

  // Front key 0..3. A group descends (Picked); a leaf commits and returns to
  // Ready (one-shot caps cleared); an empty slot does nothing.
  TapResult tap(int key);
  // Left tap mid-letter: up one level. False in Ready.
  bool undo();
  // Left hold mid-letter / Done: drop the whole pending pick.
  void clearPending() { depth_ = 0; }
  bool pending() const { return depth_ > 0; }
  int depth() const { return depth_; }
  // True while the current level is inside the uniform tree (passwords, or a
  // character borrowed with #).
  bool inUniform() const;

  Caps caps() const { return caps_; }
  // Left tap in Ready: off -> once -> locked -> off.
  void cycleCaps();
  void setCaps(Caps c) { caps_ = c; }

  // The level the keys pick from now (root of the base tree in Ready).
  const Node* current() const;
  static const Node* root(Tree t);

  // Display label of child `key` of `node` (caps applied to case-sensitive
  // leaves). Empty for an empty slot.
  std::string keyLabel(const Node* node, int key) const;
  std::string keyLabel(int key) const { return keyLabel(current(), key); }
  // Labels of the picks made so far, e.g. {"MORE", "QZ.#"}.
  int pathLabels(std::string out[], int max) const;

  static bool isLeaf(const Node* n) { return n && n->out; }
  static bool isEmpty(const Node* n) { return !n || (!n->out && !n->kids); }
  static std::string label(const Node* n, Caps caps);

  // Accented forms of a just-typed letter (hold on its final tap), in key
  // order. `typed` is the committed character (its case decides the forms').
  // Returns how many (0 = the letter has none).
  static int accentForms(const char* typed, const char* forms[kKeys]);

  static void applyCaps(const char* in, Caps caps, char out[8]);

 private:
  Tree base_ = Tree::Weighted;
  Caps caps_ = Caps::Off;
  // Picks made in the current letter. Deepest path: MORE > QZ.# > # > group > leaf.
  static constexpr int kMaxDepth = 6;
  const Node* stack_[kMaxDepth] = {};
  int depth_ = 0;
};

}  // namespace tree_input
