#include "ChapterHeading.h"

#include <Utf8.h>
#include <strings.h>

#include <cctype>
#include <cstdlib>
#include <cstring>

#include "htmlEntities.h"

namespace {
const ChapterHeadingStyle* activeStyle = nullptr;
}  // namespace

const ChapterHeadingStyle* ChapterHeadingStyle::active() { return activeStyle; }

void ChapterHeadingStyle::setActive(const ChapterHeadingStyle* style) { activeStyle = style; }

namespace chapterHeading {

namespace {

constexpr size_t MAX_SCAN_BYTES = 2048;  // markup read ahead for one heading
constexpr size_t MAX_TAG_BYTES = 160;    // kept of each tag: enough for its name and an early id
constexpr size_t MAX_ID_BYTES = 64;

bool isSpace(const char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// Value of attribute `name` in a start tag's text ("span id='x' class=y").
bool findAttribute(const std::string& tag, const char* name, std::string& value) {
  const size_t nameLen = strlen(name);
  for (size_t i = 0; i + nameLen < tag.size(); ++i) {
    if (!isSpace(tag[i]) || strncasecmp(tag.c_str() + i + 1, name, nameLen) != 0) continue;
    size_t j = i + 1 + nameLen;
    while (j < tag.size() && isSpace(tag[j])) ++j;
    if (j >= tag.size() || tag[j] != '=') continue;
    ++j;
    while (j < tag.size() && isSpace(tag[j])) ++j;
    if (j >= tag.size()) return false;
    const char quote = tag[j];
    if (quote != '"' && quote != '\'') return false;
    const size_t end = tag.find(quote, j + 1);
    if (end == std::string::npos) return false;
    value.assign(tag, j + 1, end - j - 1);
    return true;
  }
  return false;
}

// Numeric character reference body ("#233", "#xE9").
bool decodeNumericEntity(const std::string& name, uint32_t& cp) {
  if (name.size() < 2 || name[0] != '#') return false;
  const bool hex = name[1] == 'x' || name[1] == 'X';
  const char* digits = name.c_str() + (hex ? 2 : 1);
  if (*digits == '\0') return false;
  char* end = nullptr;
  const unsigned long value = strtoul(digits, &end, hex ? 16 : 10);
  if (*end != '\0' || value == 0 || value > 0x10FFFF) return false;
  cp = static_cast<uint32_t>(value);
  return true;
}

// Typographic spaces as plain spaces, invisible format characters dropped,
// runs collapsed and the ends trimmed.
std::string normalizeSpaces(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  bool pendingSpace = false;
  const auto* p = reinterpret_cast<const unsigned char*>(text.c_str());
  while (*p) {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0xAD || (cp >= 0x200B && cp <= 0x200D) || cp == 0x2060 || cp == 0xFEFF) continue;
    if (cp == ' ' || cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F || cp == 0x205F) {
      pendingSpace = !out.empty();
      continue;
    }
    if (pendingSpace) out.push_back(' ');
    pendingSpace = false;
    utf8AppendCodepoint(cp, out);
  }
  return out;
}

class HeadingScanner {
 public:
  HeadingScanner(const char* tagName, ScannedHeading& out) : tagName(tagName), tagNameLen(strlen(tagName)), out(out) {}

  enum class Result { More, Done, Fail };

  Result feed(const char c) {
    switch (state) {
      case State::StartTag:
        if (quote) {
          if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
          quote = c;
        } else if (c == '>') {
          if (lastStartTagChar == '/') return Result::Fail;  // <h1/> has no text
          state = State::Text;
        } else if (!isSpace(c)) {
          lastStartTagChar = c;
        }
        return Result::More;
      case State::Text:
        if (c == '<') {
          state = State::Tag;
          tag.clear();
        } else if (c == '&') {
          state = State::Entity;
          entity.clear();
        } else {
          return addByte(c);
        }
        return Result::More;
      case State::Entity:
        if (c != ';') {
          if (entity.size() >= 10) return Result::Fail;
          entity.push_back(c);
          return Result::More;
        }
        state = State::Text;
        return addEntity();
      case State::Tag:
        if (quote) {
          if (c == quote) quote = 0;
        } else if ((c == '"' || c == '\'') && tag[0] != '!') {
          quote = c;
        } else if (c == '>') {
          state = State::Text;
          return endTag();
        }
        if (tag.size() < MAX_TAG_BYTES) tag.push_back(c);
        return Result::More;
    }
    return Result::Fail;
  }

  bool finish() {
    out.text = normalizeSpaces(out.text);
    return !out.text.empty();
  }

 private:
  enum class State { StartTag, Text, Tag, Entity };

  Result addByte(const char c) {
    if (isSpace(c)) {
      pendingSpace = !out.text.empty();
      return Result::More;
    }
    if (pendingSpace) {
      out.text.push_back(' ');
      pendingSpace = false;
    }
    // Counted at each UTF-8 lead byte.
    if ((static_cast<uint8_t>(c) & 0xC0) != 0x80 && ++codepoints > MAX_TEXT_CODEPOINTS) return Result::Fail;
    out.text.push_back(c);
    return Result::More;
  }

  Result addEntity() {
    char numeric[5] = {};
    const char* utf8 = nullptr;
    uint32_t cp = 0;
    static constexpr struct {
      const char* name;
      const char* utf8;
    } kXmlEntities[] = {{"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}};
    for (const auto& known : kXmlEntities) {
      if (entity == known.name) utf8 = known.utf8;
    }
    if (utf8) {
    } else if (decodeNumericEntity(entity, cp)) {
      utf8AppendCodepoint(numeric, cp);
      utf8 = numeric;
    } else {
      const std::string full = "&" + entity + ";";
      utf8 = lookupHtmlEntity(full.c_str(), full.size());
      if (!utf8) return Result::Fail;
    }
    if (strcmp(utf8, "\xC2\xA0") == 0) return addByte(' ');  // no-break space
    for (const char* p = utf8; *p; ++p) {
      if (addByte(*p) == Result::Fail) return Result::Fail;
    }
    return Result::More;
  }

  Result endTag() {
    if (tag.empty() || tag[0] == '!' || tag[0] == '?') return Result::More;  // comment, PI
    if (tag[0] == '/') {
      const bool same = strncasecmp(tag.c_str() + 1, tagName, tagNameLen) == 0 &&
                        (tag.size() == tagNameLen + 1 || isSpace(tag[tagNameLen + 1]));
      return same ? Result::Done : Result::More;
    }
    if (strncasecmp(tag.c_str(), "br", 2) == 0 && (tag.size() == 2 || isSpace(tag[2]) || tag[2] == '/')) {
      pendingSpace = !out.text.empty();
    }
    std::string id;
    if (findAttribute(tag, "id", id) && !id.empty() && id.size() <= MAX_ID_BYTES && out.ids.size() < MAX_INNER_IDS) {
      out.ids.push_back(std::move(id));
    }
    return Result::More;
  }

  const char* tagName;
  size_t tagNameLen;
  ScannedHeading& out;
  State state = State::StartTag;
  char quote = 0;
  char lastStartTagChar = 0;
  bool pendingSpace = false;
  size_t codepoints = 0;
  std::string tag;
  std::string entity;
};

bool isDash(const std::string& s, const size_t at, size_t& len) {
  if (at < s.size() && s[at] == '-') return len = 1, true;
  // U+2013 EN DASH, U+2014 EM DASH
  if (s.compare(at, 3, "\xE2\x80\x93") == 0 || s.compare(at, 3, "\xE2\x80\x94") == 0) return len = 3, true;
  return false;
}

}  // namespace

bool scanHeading(HalFile& file, const char* tagName, ScannedHeading& out) {
  out.text.clear();
  out.ids.clear();
  HeadingScanner scanner(tagName, out);
  char buffer[128];
  size_t scanned = 0;
  while (scanned < MAX_SCAN_BYTES) {
    const int n = file.read(buffer, sizeof(buffer));
    if (n <= 0) return false;
    for (int i = 0; i < n; ++i) {
      switch (scanner.feed(buffer[i])) {
        case HeadingScanner::Result::More:
          break;
        case HeadingScanner::Result::Done:
          return scanner.finish();
        case HeadingScanner::Result::Fail:
          return false;
      }
    }
    scanned += static_cast<size_t>(n);
  }
  return false;
}

// Mirrors split_heading() in the xteink prep script (deck_epub.py):
// ^(.{1,32}?)\s*(?::|\s[-–—]\s)\s*(.+)$, and the title needs two characters.
void splitHeading(const std::string& text, const std::string& bookTitle, std::string& kicker, std::string& title) {
  const auto* begin = reinterpret_cast<const unsigned char*>(text.c_str());
  const auto* p = begin;
  for (int count = 1; count <= 32 && *p; ++count) {
    utf8NextCodepoint(&p);
    const size_t prefixEnd = static_cast<size_t>(p - begin);
    size_t at = prefixEnd;
    while (at < text.size() && text[at] == ' ') ++at;
    size_t sepEnd = 0;
    size_t dashLen = 0;
    if (at < text.size() && text[at] == ':') {
      sepEnd = at + 1;
    } else if (at > prefixEnd && isDash(text, at, dashLen) && at + dashLen < text.size() && text[at + dashLen] == ' ') {
      sepEnd = at + dashLen + 1;
    } else {
      continue;
    }
    size_t rest = sepEnd;
    while (rest < text.size() && text[rest] == ' ') ++rest;
    if (rest >= text.size()) continue;
    // First match wins; a one-character title falls back to the whole text.
    const auto* restPtr = begin + rest;
    utf8NextCodepoint(&restPtr);
    if (*restPtr == '\0') break;
    kicker.assign(text, 0, prefixEnd);
    while (!kicker.empty() && kicker.back() == ' ') kicker.pop_back();
    title.assign(text, rest, std::string::npos);
    return;
  }
  kicker = normalizeSpaces(bookTitle);
  const auto* start = reinterpret_cast<const unsigned char*>(kicker.c_str());
  const auto* end = start;
  for (size_t n = 0; n < MAX_KICKER_CODEPOINTS && *end; ++n) utf8NextCodepoint(&end);
  kicker.resize(static_cast<size_t>(end - start));
  title = text;
}

// A word of the file name (split at anything but a letter) starting with one of
// these (English, plus French couverture/titre/tdm/sommaire): "Cover.xhtml", "titlepage",
// "toc01" match; "discovery", "subtitle" don't.
bool isFrontMatterFile(const std::string& href) {
  static constexpr const char* kWords[] = {"cover", "title",    "imprint",    "colophon", "copyright", "toc",
                                           "nav",   "contents", "couverture", "titre",    "tdm",       "sommaire"};
  const size_t slash = href.find_last_of('/');
  const std::string name = href.substr(slash == std::string::npos ? 0 : slash + 1);
  size_t i = 0;
  while (i < name.size()) {
    while (i < name.size() && !isalpha(static_cast<unsigned char>(name[i]))) ++i;
    size_t j = i;
    while (j < name.size() && isalpha(static_cast<unsigned char>(name[j]))) ++j;
    for (const char* word : kWords) {
      const size_t len = strlen(word);
      if (j - i >= len && strncasecmp(name.c_str() + i, word, len) == 0) return true;
    }
    i = j;
  }
  return false;
}

}  // namespace chapterHeading
