#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>
#include <vector>

class GfxRenderer;

// A theme's own drawing of a chapter's opening heading (a kicker line over the
// title), used in place of the book's heading text. The active UI theme
// registers one; layout and page rendering both ask the registered style.
struct ChapterHeadingStyle {
  // Stored in the section cache key: change it whenever the style's layout
  // (heights) changes, so cached pages are rebuilt. 0 means no style.
  uint8_t id;
  // Class of a heading already drawn into the book by its prep script; a
  // chapter document that has one gets no themed heading. May be null.
  const char* bakedHeadingClass;
  // Height of the block at `width`, or 0 when the style can't draw this text.
  uint16_t (*measure)(const GfxRenderer& renderer, const char* kicker, const char* title, uint16_t width);
  void (*draw)(const GfxRenderer& renderer, const char* kicker, const char* title, int x, int y, uint16_t width);

  static const ChapterHeadingStyle* active();
  static void setActive(const ChapterHeadingStyle* style);
};

namespace chapterHeading {

constexpr size_t MAX_TEXT_CODEPOINTS = 140;  // longer headings keep the book's styling
constexpr size_t MAX_INNER_IDS = 4;

// What a heading element holds, read ahead from the raw markup.
struct ScannedHeading {
  std::string text;              // tags stripped, entities decoded, whitespace collapsed
  std::vector<std::string> ids;  // id attributes of elements inside the heading
};

// Reads the heading whose start tag begins at the file's current position, up
// to its </hN> closing tag. No-break and thin spaces become spaces; soft hyphens
// and zero-width characters are dropped. False when it is too long, empty,
// self-closing, or uses markup the scanner doesn't understand (an unknown
// entity), so the caller keeps the book's own heading.
bool scanHeading(HalFile& file, const char* tagName, ScannedHeading& out);

// "Chapter 1: Supply" -> kicker "Chapter 1", title "Supply". Without a short
// prefix and a ':' or spaced dash, the kicker is the book title.
void splitHeading(const std::string& text, const std::string& bookTitle, std::string& kicker, std::string& title);

// Spine documents that hold no chapter (cover, title page, contents, ...),
// judged by file name.
bool isFrontMatterFile(const std::string& href);

// Upper bound for a kicker taken from the book title.
constexpr size_t MAX_KICKER_CODEPOINTS = 140;

}  // namespace chapterHeading
