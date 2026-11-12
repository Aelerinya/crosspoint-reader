#include <gtest/gtest.h>

#include <set>
#include <string>

#include "TreeInput.h"

using tree_input::Caps;
using tree_input::Engine;
using tree_input::Node;
using tree_input::TapResult;
using tree_input::Tree;

namespace {

std::string type(Engine& e, std::initializer_list<int> keys) {
  std::string out;
  for (const int k : keys) {
    const TapResult r = e.tap(k);
    if (r.kind == TapResult::Kind::Committed) out += r.out;
  }
  return out;
}

// Every leaf reachable from `n`, with its depth below the root.
void collect(const Node* n, int depth, std::multiset<std::string>& out, std::set<int>& depths) {
  for (int i = 0; i < tree_input::kKeys; i++) {
    const Node* c = &n->kids[i];
    if (Engine::isEmpty(c)) continue;
    if (Engine::isLeaf(c)) {
      out.insert(c->out);
      depths.insert(depth + 1);
    } else if (std::string(c->label ? c->label : "") != "#") {
      collect(c, depth + 1, out, depths);
    }
  }
}

}  // namespace

TEST(TreeInput, WeightedTwoTapLetters) {
  Engine e;
  e.reset(Tree::Weighted);
  EXPECT_EQ(type(e, {1, 0}), "e");
  EXPECT_EQ(type(e, {0, 3}), "h");
  EXPECT_EQ(type(e, {2, 3}), "c");
  EXPECT_FALSE(e.pending());
}

TEST(TreeInput, WeightedMoreLetters) {
  Engine e;
  e.reset(Tree::Weighted);
  EXPECT_EQ(type(e, {3, 1, 2}), "p");
  EXPECT_EQ(type(e, {3, 3, 2}), ".");
  EXPECT_EQ(type(e, {3, 3, 1}), "z");
}

TEST(TreeInput, WeightedCoversAlphabet) {
  std::multiset<std::string> leaves;
  std::set<int> depths;
  collect(Engine::root(Tree::Weighted), 0, leaves, depths);
  for (char c = 'a'; c <= 'z'; c++) EXPECT_EQ(leaves.count(std::string(1, c)), 1u) << c;
  EXPECT_EQ(depths, (std::set<int>{2, 3}));
}

TEST(TreeInput, HashBorrowsOneUniformCharacter) {
  Engine e;
  e.reset(Tree::Weighted);
  EXPECT_EQ(type(e, {3, 3, 3}), "");
  EXPECT_TRUE(e.inUniform());
  EXPECT_EQ(e.keyLabel(2),
            "0\xe2\x80\x93"
            "9");
  EXPECT_EQ(type(e, {2, 0, 1}), "1");
  EXPECT_FALSE(e.inUniform());
  EXPECT_EQ(e.keyLabel(0), "INSH");
}

TEST(TreeInput, UniformEveryCharacterThreeTaps) {
  std::multiset<std::string> leaves;
  std::set<int> depths;
  collect(Engine::root(Tree::Uniform), 0, leaves, depths);
  EXPECT_EQ(leaves.size(), 64u);
  EXPECT_EQ(std::set<std::string>(leaves.begin(), leaves.end()).size(), 64u);
  EXPECT_EQ(depths, (std::set<int>{3}));
  Engine e;
  e.reset(Tree::Uniform);
  EXPECT_EQ(type(e, {0, 2, 3}), "l");
  EXPECT_EQ(type(e, {1, 3, 1}), "@");
}

TEST(TreeInput, UndoGoesUpOneLevel) {
  Engine e;
  e.reset(Tree::Weighted);
  e.tap(3);
  e.tap(1);
  EXPECT_EQ(e.depth(), 2);
  EXPECT_TRUE(e.undo());
  EXPECT_EQ(e.keyLabel(1), "GYPB");
  EXPECT_TRUE(e.undo());
  EXPECT_FALSE(e.undo());
  e.tap(0);
  e.clearPending();
  EXPECT_FALSE(e.pending());
}

TEST(TreeInput, CapsCycleAndOneShot) {
  Engine e;
  e.reset(Tree::Weighted);
  e.cycleCaps();
  EXPECT_EQ(e.caps(), Caps::Once);
  EXPECT_EQ(type(e, {1, 0}), "E");
  EXPECT_EQ(e.caps(), Caps::Off);
  e.cycleCaps();
  e.cycleCaps();
  EXPECT_EQ(e.caps(), Caps::Locked);
  EXPECT_EQ(type(e, {1, 1, 1, 2}), "TA");
  e.cycleCaps();
  EXPECT_EQ(e.caps(), Caps::Off);
}

TEST(TreeInput, LabelsFollowCaseOnlyInUniform) {
  Engine e;
  e.reset(Tree::Uniform);
  e.tap(0);
  EXPECT_EQ(e.keyLabel(0), "abcd");
  e.setCaps(Caps::Once);
  EXPECT_EQ(e.keyLabel(0), "ABCD");
  e.reset(Tree::Weighted);
  EXPECT_EQ(e.keyLabel(3), "MORE");
  e.tap(3);
  EXPECT_EQ(e.keyLabel(3), "QZ.#");
  std::string path[4];
  EXPECT_EQ(e.pathLabels(path, 4), 1);
  EXPECT_EQ(path[0], "MORE");
}

TEST(TreeInput, AccentForms) {
  const char* f[4];
  EXPECT_EQ(Engine::accentForms("e", f), 4);
  EXPECT_STREQ(f[0], "\xc3\xa9");
  EXPECT_EQ(Engine::accentForms("C", f), 1);
  EXPECT_STREQ(f[0], "\xc3\x87");
  EXPECT_EQ(Engine::accentForms("t", f), 0);
  EXPECT_EQ(Engine::accentForms("i", f), 2);
  EXPECT_EQ(f[2], nullptr);
}
