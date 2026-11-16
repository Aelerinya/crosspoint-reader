#include "DeckChapterHeading.h"

#include <Epub/ChapterHeading.h>
#include <GfxRenderer.h>
#include <Utf8.h>

#include <algorithm>
#include <string>
#include <vector>

#include "DeckTheme.h"
#include "fontIds.h"

// The Deck ChapterHeading component (design system artifact "Deck"): a tracked
// kicker over the title in the display face, white on a black tab whose right
// edge slants, with 135° hatching beside it.
namespace {

constexpr int kKickerTracking = 2;
constexpr int kKickerGap = 4;
constexpr int kPadLeft = 12;
constexpr int kPadRight = 30;
constexpr int kSlant = 22;      // horizontal run of the tab's right edge
constexpr int kMinHatch = 50;   // a one-line title leaves at least this much hatch
constexpr int kHatchGap = 10;   // paper between the tab edge and the hatch
constexpr int kPadTop = 8;      // tab top to the capitals
constexpr int kPadBottom = 10;  // baseline of the last line to the tab bottom
constexpr int kMaxLines = 3;
// Display sizes, largest first. Changing them, the paddings above or the
// display fonts changes heading heights: bump kStyleId.
constexpr int kSizes[] = {22, 17};
constexpr uint8_t kStyleId = 1;
constexpr const char* kEllipsis = "\xE2\x80\xA6";

std::string upperLatin(const char* text) {
  std::string out;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  while (*p) {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0xDF) {
      out += "SS";  // ß
    } else if (cp == 0x131) {
      out += 'I';  // dotless i
    } else if (cp == 0x17F) {
      out += 'S';  // long s
    } else {
      utf8AppendCodepoint(utf8SmallCapsUpper(cp), out);
    }
  }
  return out;
}

bool covers(const GfxRenderer& r, const int fontId, const std::string& text, const EpdFontFamily::Style style) {
  const auto it = r.getFontMap().find(fontId);
  if (it == r.getFontMap().end()) return false;
  const auto* p = reinterpret_cast<const unsigned char*>(text.c_str());
  while (*p) {
    const uint32_t cp = utf8NextCodepoint(&p);
    // U+FFFD: text that wasn't valid UTF-8; better the book's own heading.
    if (cp == 0xFFFD || (cp != ' ' && !it->second.hasCodepoint(cp, style))) return false;
  }
  return true;
}

int capHeight(const int size) { return size * 150 * 70 / (72 * 100); }
int lineStep(const int size) { return size * 150 * 95 / (72 * 100); }

struct Layout {
  std::string kicker;  // empty when the UI face can't draw it
  int size = 0;
  std::vector<std::string> lines;
  int textWidth = 0;
  int kickerHeight = 0;
  int tabHeight = 0;
};

std::string withEllipsis(const GfxRenderer& r, const int fontId, std::string line, const int width) {
  const char* dots = covers(r, fontId, kEllipsis, EpdFontFamily::REGULAR) ? kEllipsis : "...";
  // Cut a word at a time, then a character at a time.
  while (!line.empty() && r.getTextWidth(fontId, (line + dots).c_str()) > width) {
    const size_t space = line.rfind(' ');
    if (space != std::string::npos && space > 0 &&
        r.getTextWidth(fontId, (line.substr(0, space) + dots).c_str()) > width) {
      line.resize(space);
    } else {
      utf8RemoveLastChar(line);
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
  }
  return line + dots;
}

std::vector<std::string> wrap(const GfxRenderer& r, const int fontId, const std::string& text, const int width) {
  std::vector<std::string> lines;
  std::string line;
  size_t i = 0;
  while (i < text.size()) {
    size_t j = text.find(' ', i);
    if (j == std::string::npos) j = text.size();
    const std::string word = text.substr(i, j - i);
    i = j + 1;
    if (word.empty()) continue;
    const std::string candidate = line.empty() ? word : line + " " + word;
    if (line.empty() || r.getTextWidth(fontId, candidate.c_str()) <= width) {
      line = candidate;
      continue;
    }
    lines.push_back(line);
    line = word;
    if (static_cast<int>(lines.size()) == kMaxLines - 1) {
      if (i < text.size()) line += " " + text.substr(i);
      i = text.size();
    }
  }
  if (!line.empty()) lines.push_back(line);
  for (std::string& l : lines) {
    if (r.getTextWidth(fontId, l.c_str()) > width) l = withEllipsis(r, fontId, l, width);
  }
  return lines;
}

bool layout(const GfxRenderer& r, const char* kicker, const char* title, const int width, Layout& out) {
  const std::string upTitle = upperLatin(title);
  if (upTitle.empty()) return false;
  const int textRoom = width - kPadLeft - kPadRight;
  // One line at the largest size that fits beside some hatching.
  for (const int size : kSizes) {
    const int font = deck::displayFont(size);
    if (!covers(r, font, upTitle, EpdFontFamily::REGULAR)) continue;
    const int w = r.getTextWidth(font, upTitle.c_str());
    if (w <= textRoom - kMinHatch) {
      out.size = size;
      out.lines = {upTitle};
      break;
    }
  }
  // Else wrapped at the smallest size that has every glyph.
  for (auto it = std::rbegin(kSizes); out.lines.empty() && it != std::rend(kSizes); ++it) {
    const int font = deck::displayFont(*it);
    if (!covers(r, font, upTitle, EpdFontFamily::REGULAR)) continue;
    out.size = *it;
    out.lines = wrap(r, font, upTitle, textRoom);
  }
  if (out.lines.empty()) return false;  // no display face has these letters
  const int font = deck::displayFont(out.size);
  for (const std::string& l : out.lines) out.textWidth = std::max(out.textWidth, r.getTextWidth(font, l.c_str()));

  out.kicker = upperLatin(kicker ? kicker : "");
  if (!covers(r, SMALL_FONT_ID, out.kicker, EpdFontFamily::BOLD)) out.kicker.clear();
  if (!out.kicker.empty()) {
    if (deck::trackedWidth(r, SMALL_FONT_ID, out.kicker.c_str(), kKickerTracking, true) > width) {
      const char* dots = covers(r, SMALL_FONT_ID, kEllipsis, EpdFontFamily::BOLD) ? kEllipsis : "...";
      std::string k = out.kicker;
      while (!k.empty() && deck::trackedWidth(r, SMALL_FONT_ID, (k + dots).c_str(), kKickerTracking, true) > width) {
        utf8RemoveLastChar(k);
        while (!k.empty() && k.back() == ' ') k.pop_back();
      }
      out.kicker = k + dots;
    }
    out.kickerHeight = r.getLineHeight(SMALL_FONT_ID) + kKickerGap;
  }
  out.tabHeight =
      kPadTop + capHeight(out.size) + (static_cast<int>(out.lines.size()) - 1) * lineStep(out.size) + kPadBottom;
  return true;
}

// A page is drawn about twenty times per turn (prewarm, B/W, gray strips), so
// the last heading's layout is kept. Null when the style can't draw the text.
// Not thread-safe: section builds and page renders both run under RenderLock.
const Layout* cachedLayout(const GfxRenderer& r, const char* kicker, const char* title, const uint16_t width) {
  static std::string lastKicker;
  static std::string lastTitle;
  static uint16_t lastWidth = 0;
  static bool lastOk = false;
  static Layout last;
  if (width != lastWidth || lastKicker != kicker || lastTitle != title) {
    lastKicker = kicker;
    lastTitle = title;
    lastWidth = width;
    last = Layout{};
    lastOk = width > kPadLeft + kPadRight + kMinHatch && layout(r, kicker, title, width, last);
  }
  return lastOk ? &last : nullptr;
}

uint16_t measure(const GfxRenderer& r, const char* kicker, const char* title, const uint16_t width) {
  const Layout* l = cachedLayout(r, kicker, title, width);
  return l ? static_cast<uint16_t>(l->kickerHeight + l->tabHeight) : 0;
}

void draw(const GfxRenderer& r, const char* kicker, const char* title, const int x, const int y, const uint16_t width) {
  const Layout* cached = cachedLayout(r, kicker, title, width);
  if (!cached) return;
  const Layout& l = *cached;
  if (!l.kicker.empty()) deck::drawTracked(r, SMALL_FONT_ID, x, y, l.kicker.c_str(), kKickerTracking, true, true);

  const int top = y + l.kickerHeight;
  const int h = l.tabHeight;
  const int tabW = std::min<int>(width, kPadLeft + l.textWidth + kPadRight);
  // With text anti-aliasing an overlay gray pass follows this B/W frame. It can
  // only lighten black pixels, so B/W inks the tab out to its partly covered
  // edge pixels and keeps the letters' edges dark (setLightTextEdges); the gray
  // planes lighten them. Without that pass (AA off, menus over the page, word
  // selection) the heading is complete, the letters a little lighter.
  // Absolute gray planes (UC8279 image pages; only known in the gray passes)
  // carry the whole frame, so those passes draw the B/W heading.
  const bool grayPass = r.getRenderMode() != GfxRenderer::BW && !r.grayPlanesAreAbsolute();
  const bool msbPlane = r.getRenderMode() == GfxRenderer::GRAYSCALE_MSB;
  for (int row = 0; row < h; ++row) {
    // Tab edge at this row's pixel centre, in 1/256 px. Pixels at least 1/6
    // covered are ink; the last shows light gray under 1/2, dark gray under 5/6.
    const int edge = tabW * 256 - kSlant * 256 * (2 * row + 1) / (2 * h);
    const int inked = (edge - 43 + 256) >> 8;
    if (grayPass) {
      const int coverage = edge - (inked - 1) * 256;
      if (coverage < 213 && (msbPlane || coverage >= 128)) r.drawPixel(x + inked - 1, top + row, false);
      continue;
    }
    r.fillRect(x, top + row, inked, 1, true);
    const int from = tabW - kSlant * row / h + kHatchGap;  // hatch leans with the tab
    if (from < width) deck::hatch(r, x + from, top + row, width - from, 1);
  }

  const int font = deck::displayFont(l.size);
  int ty = top + kPadTop - deck::displayCapOffset(r, l.size);
  r.setLightTextEdges(true);
  for (const std::string& line : l.lines) {
    r.drawText(font, x + kPadLeft, ty, line.c_str(), false);
    ty += lineStep(l.size);
  }
  r.setLightTextEdges(false);
}

// Books built with the prep script's heading images carry this class.
constexpr ChapterHeadingStyle kStyle{kStyleId, "x4-deck-head", measure, draw};

}  // namespace

namespace deck {
const ChapterHeadingStyle* chapterHeadingStyle() { return &kStyle; }
}  // namespace deck
