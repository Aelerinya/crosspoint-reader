#include "DeckTreeInput.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>

#include <algorithm>
#include <cstring>

#include "DeckScreens.h"
#include "DeckTheme.h"
#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "fontIds.h"
#include "images/DeckOperator.h"

using tree_input::Caps;
using tree_input::Engine;
using tree_input::Node;
using tree_input::TapResult;

namespace {

using B = MappedInputManager::Button;
// The trees are positional: key i is the i-th physical front button from the
// left, whatever the front-button remap says (the key bar is drawn the same way).

// Layout (480 x 800, design "UI" table).
constexpr int kFieldX = 16, kFieldY = 62, kFieldW = 448, kFieldH = 76, kFieldCut = 18;
constexpr int kAreaY = 156, kAreaH = 546;  // results / map / art, between field and path line
constexpr int kPathY = 716, kPathH = 16;
constexpr int kBarY = 748, kBarH = 38, kBarInset = 22, kBarGap = 10;
constexpr int kSideY = 246, kSideH = 80, kSideW = 26, kSideSlant = 14;
constexpr int kRowH = 84;

size_t utf8Next(const std::string& s, size_t i) {
  if (i >= s.size()) return s.size();
  i++;
  while (i < s.size() && (static_cast<uint8_t>(s[i]) & 0xC0) == 0x80) i++;
  return i;
}

uint32_t codepointAt(const std::string& s, const size_t i) {
  const auto b = [&](size_t k) { return k < s.size() ? static_cast<uint8_t>(s[k]) : 0u; };
  const uint8_t c = b(i);
  if (c < 0x80) return c;
  if ((c & 0xE0) == 0xC0) return ((c & 0x1Fu) << 6) | (b(i + 1) & 0x3Fu);
  if ((c & 0xF0) == 0xE0) return ((c & 0x0Fu) << 12) | ((b(i + 1) & 0x3Fu) << 6) | (b(i + 2) & 0x3Fu);
  return 0xFFFD;
}

// ASCII and Latin-1 lowercase to capitals (the display faces are capitals-only).
std::string upperLatin(const std::string& in) {
  std::string out = in;
  for (size_t i = 0; i < out.size(); i++) {
    const auto c = static_cast<uint8_t>(out[i]);
    if (c >= 'a' && c <= 'z') {
      out[i] = static_cast<char>(c - 'a' + 'A');
    } else if (c == 0xC3 && i + 1 < out.size()) {
      const auto n = static_cast<uint8_t>(out[i + 1]);
      if (n >= 0xA0 && n <= 0xBE && n != 0xB7) out[i + 1] = static_cast<char>(n - 0x20);
      i++;
    } else if (c == 0xC5 && i + 1 < out.size() && static_cast<uint8_t>(out[i + 1]) == 0x93) {
      out[i + 1] = static_cast<char>(0x92);  // œ -> Œ
      i++;
    }
  }
  return out;
}

// Largest display face (<= preferred) whose glyph set covers `s`:
// 46 = ASCII 0x20-0x5F, 31 = that + Latin-1 capitals, 22 = Latin.
int displaySizeFor(const std::string& s, const int preferred) {
  bool ascii = true, latin1Caps = true;
  for (size_t i = 0; i < s.size(); i = utf8Next(s, i)) {
    const uint32_t cp = codepointAt(s, i);
    const bool inAscii = cp >= 0x20 && cp <= 0x5F;
    ascii = ascii && inAscii;
    latin1Caps = latin1Caps && (inAscii || (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7));
  }
  if (preferred >= 46 && ascii) return 46;
  if (preferred >= 31 && latin1Caps) return 31;
  return 22;
}

int capHeight(const int size) { return size * 150 * 70 / (72 * 100); }

// drawText y that puts the capitals' top at capTop.
int capTextY(const GfxRenderer& r, const int size, const int capTop) {
  return capTop - deck::displayCapOffset(r, size);
}

void drawCapsCentered(const GfxRenderer& r, const int size, const int cx, const int cy, const char* text,
                      const bool black) {
  const int font = deck::displayFont(size);
  const int w = r.getTextWidth(font, text);
  r.drawText(font, cx - w / 2, capTextY(r, size, cy - capHeight(size) / 2), text, black);
}

void triangleRight(const GfxRenderer& r, const int x, const int cy, const int h, const bool black) {
  const int xs[] = {x, x + h / 2 + 1, x};
  const int ys[] = {cy - h / 2, cy, cy + h / 2};
  r.fillPolygon(xs, ys, 3, black);
}

std::string ellipsize(const GfxRenderer& r, const int font, std::string s, const int maxW, bool* cut = nullptr) {
  if (cut) *cut = false;
  if (r.getTextWidth(font, s.c_str()) <= maxW) return s;
  if (cut) *cut = true;
  while (!s.empty()) {
    size_t back = s.size() - 1;
    while (back > 0 && (static_cast<uint8_t>(s[back]) & 0xC0) == 0x80) back--;
    s.erase(back);
    if (r.getTextWidth(font, (s + "\xe2\x80\xa6").c_str()) <= maxW) break;
  }
  return s + "\xe2\x80\xa6";
}

// Side-button indicator: trapezoid open to the screen edge, narrow end inward.
void drawTrapezoid(const GfxRenderer& r, const bool rightEdge, const int y) {
  const int W = r.getScreenWidth();
  const auto X = [&](const int x) { return rightEdge ? W - x : x; };
  const int ox[] = {X(0), X(kSideW), X(kSideW), X(0)};
  const int oy[] = {y, y + kSideSlant, y + kSideH - kSideSlant, y + kSideH};
  r.fillPolygon(ox, oy, 4, true);
  const int ix[] = {X(0), X(kSideW - 2), X(kSideW - 2), X(0)};
  const int iy[] = {y + 2, y + kSideSlant + 1, y + kSideH - kSideSlant - 1, y + kSideH - 2};
  r.fillPolygon(ix, iy, 4, false);
}

void polyline(const GfxRenderer& r, const int* xs, const int* ys, const int n, const bool black) {
  for (int i = 0; i < n; i++) r.drawLine(xs[i], ys[i], xs[(i + 1) % n], ys[(i + 1) % n], black);
}

void glyphShift(const GfxRenderer& r, const int cx, const int cy, const bool black) {
  const int xs[] = {cx, cx + 7, cx + 3, cx + 3, cx - 3, cx - 3, cx - 7};
  const int ys[] = {cy - 7, cy, cy, cy + 6, cy + 6, cy, cy};
  polyline(r, xs, ys, 7, black);
  // Second pass one pixel in for a 2 px stroke.
  const int xs2[] = {cx, cx + 5, cx + 2, cx + 2, cx - 2, cx - 2, cx - 5};
  const int ys2[] = {cy - 5, cy - 1, cy - 1, cy + 5, cy + 5, cy - 1, cy - 1};
  polyline(r, xs2, ys2, 7, black);
}

void glyphBackspace(const GfxRenderer& r, const int cx, const int cy) {
  const int xs[] = {cx - 6, cx - 2, cx + 6, cx + 6, cx - 2};
  const int ys[] = {cy, cy - 4, cy - 4, cy + 4, cy + 4};
  polyline(r, xs, ys, 5, true);
  r.drawLine(cx, cy - 2, cx + 4, cy + 2, true);
  r.drawLine(cx, cy + 2, cx + 4, cy - 2, true);
}

void glyphSpace(const GfxRenderer& r, const int cx, const int cy) {
  r.fillRect(cx - 7, cy - 3, 2, 6, true);
  r.fillRect(cx + 5, cy - 3, 2, 6, true);
  r.fillRect(cx - 7, cy + 2, 14, 2, true);
}

void dashedH(const GfxRenderer& r, const int x, const int y, const int w) {
  for (int i = 0; i < w; i += 6) r.fillRect(x + i, y, std::min(3, w - i), 1, true);
}

}  // namespace

// ---------------------------------------------------------------------------
// State

void DeckTreeInput::begin(const bool isPassword, const bool isSearch, const size_t maxLen, Preview livePreview,
                          const std::string& text, const unsigned long now) {
  password = isPassword;
  search = isSearch;
  maxLength = maxLen;
  preview = std::move(livePreview);
  engine.reset(password ? tree_input::Tree::Uniform : tree_input::Tree::Weighted);
  accentsOpen = false;
  mapOpen = false;
  heldKey = -1;
  heldKind = HoldKind::None;
  left = {};
  right = {};
  deferred = Action::None;
  lastPress = now - kSettleMs;
  chromeStale = false;
  lastQuery.clear();
  previewDue_ = search && preview && !text.empty();
  publish(text, true);
}

bool DeckTreeInput::supports(const InputType type, const freeink::ui::KeyboardLayoutId startLayout) {
  using L = freeink::ui::KeyboardLayoutId;
  return type == InputType::Password || startLayout == L::QwertyEn || startLayout == L::AzertyFr ||
         startLayout == L::QwertzDe || startLayout == L::SpanishEs;
}

// maxLength is a byte budget: callers copy the result into fixed buffers.
bool DeckTreeInput::insert(std::string& text, const char* s) const {
  if (maxLength > 0 && text.size() + strlen(s) > maxLength) return false;
  text += s;
  return true;
}

bool DeckTreeInput::backspace(std::string& text) {
  if (text.empty()) return false;
  size_t i = text.size() - 1;
  while (i > 0 && (static_cast<uint8_t>(text[i]) & 0xC0) == 0x80) i--;
  text.erase(i);
  return true;
}

bool DeckTreeInput::notePress(const unsigned long now) {
  const bool burst = now - lastPress < kSettleMs;
  lastPress = now;
  return burst;
}

DeckTreeInput::Chrome DeckTreeInput::makeChrome() const {
  Chrome c;
  c.caps = engine.caps();
  c.pending = engine.pending();
  c.map = mapOpen;
  c.mapNode = engine.current();
  c.moreKey = !accentsOpen && engine.current() == Engine::root(tree_input::Tree::Weighted);
  if (accentsOpen) {
    c.accents = true;
    for (int i = 0; i < tree_input::kKeys; i++) c.labels[i] = accentForms[i] ? accentForms[i] : "";
    c.path[0] = "ACCENTS";
    c.pathCount = 1;
    return c;
  }
  for (int i = 0; i < tree_input::kKeys; i++) c.labels[i] = engine.keyLabel(i);
  c.pathCount = engine.pathLabels(c.path, 6);
  return c;
}

void DeckTreeInput::publish(const std::string& text, const bool withChrome) {
  Chrome chrome;
  if (withChrome) chrome = makeChrome();
  std::lock_guard<std::mutex> lock(viewMutex);
  view.text = text;
  if (withChrome) view.chrome = std::move(chrome);
}

DeckTreeInput::Action DeckTreeInput::loop(const MappedInputManager& input, std::string& text, const unsigned long now) {
  if (deferred != Action::None) {
    const Action a = deferred;
    deferred = Action::None;
    return a;
  }
  bool textChanged = false;
  bool chromeNow = false;

  // Front keys: act on press, never wait for a hold.
  for (int k = 0; k < tree_input::kKeys; k++) {
    if (!input.wasFrontPositionPressed(k)) continue;
    const bool burst = notePress(now);
    if (!burst) chromeNow = true;
    heldKey = k;
    heldSince = now;
    heldKind = HoldKind::None;
    if (accentsOpen) {
      accentsOpen = false;
      chromeStale = true;
      if (accentForms[k]) {
        // Replace the plain letter only when the accented form fits.
        std::string replaced = text;
        backspace(replaced);
        if (insert(replaced, accentForms[k])) {
          text = std::move(replaced);
          textChanged = true;
        }
        continue;
      }
    }
    const bool wasReady = !engine.pending();
    const TapResult r = engine.tap(k);
    if (r.kind == TapResult::Kind::Committed) {
      if (insert(text, r.out)) {
        textChanged = true;
        const char* forms[tree_input::kKeys];
        if (Engine::accentForms(r.out, forms) > 0) {
          heldKind = HoldKind::Accents;
          strncpy(heldTyped, r.out, sizeof(heldTyped) - 1);
        }
      }
      chromeStale = true;
    } else if (r.kind == TapResult::Kind::Picked) {
      if (wasReady && k == tree_input::kKeys - 1) heldKind = HoldKind::Map;
      chromeStale = true;
    }
  }

  // A front key held past the threshold: accents for the letter it typed, or the map.
  if (heldKey >= 0) {
    if (!input.isFrontPositionPressed(heldKey)) {
      heldKey = -1;
    } else if (heldKind != HoldKind::None && now - heldSince >= kHoldMs) {
      if (heldKind == HoldKind::Accents) {
        accentsOpen = Engine::accentForms(heldTyped, accentForms) > 0;
      } else {
        mapOpen = !mapOpen;
      }
      heldKind = HoldKind::None;
      chromeNow = true;
    }
  }

  // Left side: tap = caps (Ready) / up one level (mid-letter); hold = backspace
  // with auto-repeat (Ready) / drop the pick (mid-letter); hold on empty = leave.
  // Leave and Done are decided at the hold threshold but act one pass after the
  // release, so the screen underneath sees neither the rest of the hold nor the
  // release edge (latched for the whole frame) as its own.
  if (input.wasPressed(B::Up)) left = Side{};
  if (input.wasPressed(B::Up)) left.down = true, left.since = now;
  if (left.down) {
    if (input.isPressed(B::Up)) {
      if (!left.fired && now - left.since >= kHoldMs) {
        left.fired = true;
        notePress(now);
        if (accentsOpen) accentsOpen = false, chromeStale = true;
        if (engine.pending()) {
          engine.clearPending();
          chromeNow = true;
        } else if (text.empty()) {
          left.leave = true;
        } else {
          textChanged = backspace(text);
          left.repeating = true;
          left.nextRepeat = now + kRepeatMs;
        }
      } else if (left.repeating && now >= left.nextRepeat) {
        notePress(now);
        textChanged = backspace(text) || textChanged;
        left.nextRepeat += kRepeatMs;
      }
    } else {
      if (left.leave) {
        left = Side{};
        deferred = Action::Cancel;
        return Action::None;
      }
      if (!left.fired) {
        notePress(now);
        accentsOpen = false;
        if (engine.pending()) {
          engine.undo();
          chromeStale = true;
        } else {
          engine.cycleCaps();
          chromeNow = true;  // the caps mark is the glyph that changed
        }
      }
      left = Side{};
    }
  }

  // Right side: tap = space (Ready only); hold = Done.
  if (input.wasPressed(B::Down)) right = Side{};
  if (input.wasPressed(B::Down)) right.down = true, right.since = now;
  if (right.down) {
    if (input.isPressed(B::Down)) {
      if (!right.fired && now - right.since >= kHoldMs) {
        right.fired = true;
        right.leave = true;
      }
    } else {
      if (right.leave) {
        right = Side{};
        engine.clearPending();
        deferred = Action::Submit;
        return Action::None;
      }
      if (!right.fired) {
        const bool burst = notePress(now);
        if (accentsOpen) accentsOpen = false, chromeStale = true;
        if (!engine.pending() && insert(text, " ")) textChanged = true;
        if (!burst && chromeStale) chromeNow = true;
      }
      right = Side{};
    }
  }

  const bool settled = now - lastPress >= kSettleMs;
  if (chromeStale && settled) chromeNow = true;
  // Not while a button is down: the walk would stop at once and retry every pass.
  const bool buttonDown = heldKey >= 0 || left.down || right.down;
  if (search && preview && settled && !buttonDown && text != lastQuery) previewDue_ = true;

  if (chromeNow) {
    chromeStale = false;
    publish(text, true);
    return Action::Redraw;
  }
  if (textChanged) {
    publish(text, false);
    return Action::Redraw;
  }
  return Action::None;
}

bool DeckTreeInput::refreshPreview(const std::string& text) {
  previewDue_ = false;
  Row rows[kMaxRows];
  int total = 0;
  if (!text.empty() && preview) total = preview(text, rows, kMaxRows);
  if (total < 0) return false;  // interrupted by a press: lastQuery stays stale, retried at the next pause
  lastQuery = text;
  std::lock_guard<std::mutex> lock(viewMutex);
  view.hasResults = !text.empty();
  view.query = text;
  view.total = total;
  view.rowCount = std::min(total, kMaxRows);
  for (int i = 0; i < kMaxRows; i++) view.rows[i] = i < view.rowCount ? std::move(rows[i]) : Row{};
  return true;
}

// ---------------------------------------------------------------------------
// Drawing

void DeckTreeInput::render(const GfxRenderer& r, const char* header, const char* tag) {
  View v;
  {
    std::lock_guard<std::mutex> lock(viewMutex);
    v = view;
  }
  deck::drawSmallHeader(r, header);
  drawField(r, v);
  if (v.chrome.map) {
    drawMap(r, v.chrome);
  } else if (search && v.hasResults) {
    drawResults(r, v);
  } else {
    int top = kAreaY + 10;
    if (tag && tag[0]) top += deck::drawBlockTag(r, kFieldX, top, tag) + 10;
    const int bottom = kAreaY + kAreaH;
    const int W = r.getScreenWidth();
    if (deck::companionOn() && bottom - top >= kOpPressL.height) {
      drawSprite(r, kOpPressL, (W - kOpPressL.width) / 2, top + (bottom - top - kOpPressL.height) / 2);
    }
  }
  drawPath(r, v.chrome);
  drawKeyBar(r, v.chrome);
  drawSides(r, v.chrome);
}

void DeckTreeInput::drawField(const GfxRenderer& r, const View& v) const {
  deck::drawChamfer(r, kFieldX, kFieldY, kFieldW, kFieldH, kFieldCut, 3);
  const int small = SMALL_FONT_ID;
  const int midY = kFieldY + kFieldH / 2;
  deck::drawTracked(r, small, kFieldX + 20, midY - r.getLineHeight(small) / 2, "//", 2, true, true);
  const int textX = kFieldX + 20 + deck::trackedWidth(r, small, "//", 2, true) + 14;
  const int right = kFieldX + kFieldW - 20;

  // Search: display face, capitals (search ignores case). Other fields: the UI
  // face, so case shows and l, 1 and I differ.
  std::string shown = search ? upperLatin(v.text) : v.text;
  int font, cw, ch, ty;
  EpdFontFamily::Style style = EpdFontFamily::REGULAR;
  if (search) {
    const int size = displaySizeFor(shown, 31);
    font = deck::displayFont(size);
    ch = capHeight(31) + 1;
    cw = 22;
    const int cy = midY - ch / 2;
    ty = capTextY(r, size, cy + ch - capHeight(size));
  } else {
    font = UI_12_FONT_ID;
    style = EpdFontFamily::BOLD;
    ch = r.getLineHeight(font);
    cw = 12;
    ty = midY - ch / 2;
  }
  const int maxW = right - textX - cw - 6;
  while (!shown.empty() && r.getTextWidth(font, shown.c_str(), style) > maxW) {
    shown.erase(0, utf8Next(shown, 0));  // keep the end visible
  }
  r.drawText(font, textX, ty, shown.c_str(), true, style);
  const int cx = textX + r.getTextWidth(font, shown.c_str(), style) + (shown.empty() ? 0 : 4);
  const int cy = midY - ch / 2;
  if (v.chrome.pending) {
    r.drawRect(cx, cy, cw, ch, 3, true);
    deck::hatch(r, cx + 3, cy + 3, cw - 6, ch - 6);
  } else {
    r.fillRect(cx, cy, cw, ch, true);
  }
}

void DeckTreeInput::drawPath(const GfxRenderer& r, const Chrome& c) const {
  const int small = SMALL_FONT_ID;
  const int cy = kPathY + kPathH / 2;
  const int ty = cy - r.getLineHeight(small) / 2;
  const int dx[] = {20, 25, 20, 15};
  const int dy[] = {cy - 5, cy, cy + 5, cy};
  r.fillPolygon(dx, dy, 4, true);
  int x = 34;
  if (c.pathCount == 0) {
    r.fillRect(x, cy - 1, 14, 2, true);  // idle: an em-dash rule
  }
  for (int i = 0; i < c.pathCount; i++) {
    deck::drawTracked(r, small, x, ty, c.path[i].c_str(), 2, true, true);
    x += deck::trackedWidth(r, small, c.path[i].c_str(), 2, true) + 8;
    triangleRight(r, x, cy, 10, true);
    x += 16;
  }
  if (c.map) {
    const int W = r.getScreenWidth();
    const int w = deck::trackedWidth(r, small, "MAP", 2, true);
    deck::drawSlant(r, W - 16 - w - 24, kPathY - 3, w + 24, kPathH + 6, 2);
    deck::drawTracked(r, small, W - 16 - w - 12, ty, "MAP", 2, true, true);
  }
}

void DeckTreeInput::drawKeyBar(const GfxRenderer& r, const Chrome& c) const {
  const int W = r.getScreenWidth();
  const int keyW = (W - 2 * kBarInset - 3 * kBarGap) / tree_input::kKeys;
  const int font = UI_10_FONT_ID;
  const int ty = kBarY + (kBarH - r.getLineHeight(font)) / 2;
  for (int i = 0; i < tree_input::kKeys; i++) {
    const int x = kBarInset + i * (keyW + kBarGap);
    const bool filled = i == 1;  // OK, as in the Deck key bar
    if (filled) {
      deck::fillSlant(r, x, kBarY, keyW, kBarH);
    } else {
      deck::drawSlant(r, x, kBarY, keyW, kBarH, 2);
    }
    const std::string& label = c.labels[i];
    if (label.empty()) continue;
    const bool more = c.moreKey && i == tree_input::kKeys - 1;
    int tracking = 2;
    int tw = deck::trackedWidth(r, font, label.c_str(), tracking, true);
    if (tw > keyW - 24) tracking = 0, tw = deck::trackedWidth(r, font, label.c_str(), 0, true);
    const int full = tw + (more ? 12 : 0);
    const int tx = x + (keyW - full) / 2;
    deck::drawTracked(r, font, tx, ty, label.c_str(), tracking, !filled, true);
    if (more) triangleRight(r, tx + tw + 6, kBarY + kBarH / 2, 10, !filled);
  }
}

void DeckTreeInput::drawSides(const GfxRenderer& r, const Chrome& c) const {
  const int W = r.getScreenWidth();
  // X4C/X3: one side button on each long edge. Boards with both on the right
  // edge (X4) get the two marks stacked there, Up above Down.
  const bool edges = gpio.hasEdgeSideButtons();
  const bool leftOnRight = !edges;
  const int leftY = kSideY;
  const int rightY = edges ? kSideY : kSideY + kSideH + 20;

  // Left: caps (large) over backspace (small).
  drawTrapezoid(r, leftOnRight, leftY);
  const int lcx = leftOnRight ? W - 12 : 12;
  const int bigY = leftY + kSideH / 2 - 10;
  const int smallY = leftY + kSideH / 2 + 14;
  if (c.caps != Caps::Off) {
    r.fillRect(lcx - 9, bigY - 9, 19, 18, true);
    glyphShift(r, lcx, bigY, false);
    if (c.caps == Caps::Locked) r.fillRect(lcx - 9, bigY + 11, 19, 2, true);
  } else {
    glyphShift(r, lcx, bigY, true);
  }
  glyphBackspace(r, lcx, smallY);

  // Right: space (large) over OK (small).
  drawTrapezoid(r, true, rightY);
  const int rcx = W - 12;
  glyphSpace(r, rcx, rightY + kSideH / 2 - 10);
  const int small = SMALL_FONT_ID;
  const int okW = r.getTextWidth(small, "OK", EpdFontFamily::BOLD);
  r.drawText(small, rcx - okW / 2, rightY + kSideH / 2 + 14 - r.getLineHeight(small) / 2, "OK", true,
             EpdFontFamily::BOLD);
}

void DeckTreeInput::drawResults(const GfxRenderer& r, const View& v) const {
  const int W = r.getScreenWidth();
  const int x0 = kFieldX, w = W - 2 * kFieldX;
  r.drawRect(x0, kAreaY, w, kAreaH, 3, true);
  if (v.rowCount == 0) {
    drawCapsCentered(r, 31, W / 2, kAreaY + kAreaH / 2, "NO MATCH", true);
    return;
  }
  const int title = deck::displayFont(22);
  const int small = SMALL_FONT_ID;
  const std::string needle = upperLatin(v.query);
  const int textX = x0 + 3 + 72;
  const int textW = x0 + w - 16 - textX;
  for (int i = 0; i < v.rowCount; i++) {
    const int ry = kAreaY + 3 + i * kRowH;
    if (ry + kRowH > kAreaY + kAreaH) break;
    if (i > 0) r.fillRect(x0 + 3, ry - 2, w - 6, 2, true);
    const Row& row = v.rows[i];
    // Initials block in place of a cover.
    const int bx = x0 + 3 + 11, by = ry + (kRowH - 2 - 74) / 2;
    r.fillRect(bx, by, 50, 74, true);
    std::string initials;
    bool start = true;
    for (const char ch : row.title) {
      const bool word = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
      if (word && start && initials.size() < 3) initials += static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
      start = !word && ch != '\'';
    }
    const int f17 = deck::displayFont(17);
    while (initials.size() > 1 && r.getTextWidth(f17, initials.c_str()) > 50 - 8) initials.pop_back();
    r.drawText(f17, bx + 4, capTextY(r, 17, by + 74 - 4 - capHeight(17)), initials.c_str(), false);
    // Title in capitals, the matched part underlined.
    bool cut = false;
    const std::string up = upperLatin(row.title);
    const std::string shown = ellipsize(r, title, up, textW, &cut);
    const int capTop = ry + 18;
    const int ty = capTextY(r, 22, capTop);
    r.drawText(title, textX, ty, shown.c_str(), true);
    // The search matches word starts: underline the first such match.
    size_t at = needle.empty() ? std::string::npos : up.find(needle);
    while (at != std::string::npos && at > 0 && static_cast<uint8_t>(up[at - 1]) != ' ') at = up.find(needle, at + 1);
    if (at != std::string::npos && at + needle.size() <= shown.size() - (cut ? 3 : 0)) {
      const int ux = textX + r.getTextWidth(title, up.substr(0, at).c_str());
      const int uw = r.getTextWidth(title, needle.c_str());
      r.fillRect(ux, capTop + capHeight(22) + 3, uw, 3, true);
    }
    if (!row.author.empty()) {
      const std::string author = ellipsize(r, small, upperLatin(row.author), textW);
      deck::drawTracked(r, small, textX, capTop + capHeight(22) + 12, author.c_str(), 1, true, true);
    }
  }
  if (v.total > v.rowCount) {
    char more[24];
    snprintf(more, sizeof(more), "+%d MORE", v.total - v.rowCount);
    const int mw = deck::trackedWidth(r, small, more, 2, true);
    deck::drawTracked(r, small, x0 + w - 12 - mw, kAreaY + kAreaH - 10 - r.getLineHeight(small), more, 2, true, true);
  }
}

void DeckTreeInput::drawMap(const GfxRenderer& r, const Chrome& c) const {
  const Node* node = c.mapNode;
  if (!node || !node->kids) return;
  constexpr int kInset = 32, kGap = 8, kCut = 15;
  const int W = r.getScreenWidth();
  const int colW = (W - 2 * kInset - 3 * kGap) / tree_input::kKeys;
  for (int i = 0; i < tree_input::kKeys; i++) {
    const int x = kInset + i * (colW + kGap);
    const bool filled = i == 1;
    if (filled) {
      deck::fillChamfer(r, x, kAreaY, colW, kAreaH, kCut);
    } else {
      deck::drawChamfer(r, x, kAreaY, colW, kAreaH, kCut, 2);
    }
    const Node* child = &node->kids[i];
    if (Engine::isEmpty(child)) continue;
    const int cx = x + colW / 2;
    if (Engine::isLeaf(child)) {
      const std::string l = Engine::label(child, c.caps);
      drawCapsCentered(r, displaySizeFor(l, 46), cx, kAreaY + kAreaH / 2, l.c_str(), !filled);
      continue;
    }
    // Children all leaves: stack them. Otherwise one row per sub-group.
    bool leaves = true;
    std::string all;
    for (int k = 0; k < tree_input::kKeys; k++) {
      const Node* g = &child->kids[k];
      leaves = leaves && (Engine::isLeaf(g) || Engine::isEmpty(g));
      all += Engine::label(g, c.caps);
    }
    const int slot = kAreaH / tree_input::kKeys;
    const int size = displaySizeFor(all, leaves ? 46 : 22);
    for (int k = 0; k < tree_input::kKeys; k++) {
      const Node* g = &child->kids[k];
      const int sy = kAreaY + k * slot;
      if (!leaves && k > 0) {
        if (filled) {
          for (int d = 0; d < colW - 16; d += 6) r.fillRect(x + 8 + d, sy, 3, 1, false);
        } else {
          dashedH(r, x + 8, sy, colW - 16);
        }
      }
      if (Engine::isEmpty(g)) continue;
      if (leaves || Engine::isLeaf(g)) {
        drawCapsCentered(r, size, cx, sy + slot / 2, Engine::label(g, c.caps).c_str(), !filled);
        continue;
      }
      bool flat = true;  // sub-group of characters (else of groups: show its label)
      for (int j = 0; j < tree_input::kKeys; j++) flat = flat && !g->kids[j].kids;
      if (!flat) {
        drawCapsCentered(r, size, cx, sy + slot / 2, Engine::label(g, c.caps).c_str(), !filled);
        continue;
      }
      // A sub-group: its characters spread across the column.
      const int font = deck::displayFont(size);
      const int cols = tree_input::kKeys;
      const int step = (colW - 12) / cols;
      for (int j = 0; j < cols; j++) {
        const std::string ch = Engine::label(&g->kids[j], c.caps);
        if (ch.empty()) continue;
        const int w = r.getTextWidth(font, ch.c_str());
        r.drawText(font, x + 6 + j * step + (step - w) / 2, capTextY(r, size, sy + slot / 2 - capHeight(size) / 2),
                   ch.c_str(), !filled);
      }
    }
  }
}
