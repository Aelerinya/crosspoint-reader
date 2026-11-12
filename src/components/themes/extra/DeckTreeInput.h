#pragma once
// Deck button-tree text input: the keyboard on Deck button boards.
// Deck design "Button-tree text input". Engine: lib/TreeInput.
//
// loop() (main task) resolves presses into text and tree state at once and
// publishes a View; render() (render task) copies the View under viewMutex and
// draws only from the copy, so a refresh never delays reading the buttons.
// While typing fast (presses < kSettleMs apart) the View's chrome (key bar,
// path line, cursor style, results) is not updated: only the text changes on
// screen. The chrome catches up once typing pauses.
#include <FreeInkUI.h>
#include <TreeInput.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

class GfxRenderer;
class MappedInputManager;
enum class InputType;

class DeckTreeInput {
 public:
  struct Row {
    std::string title;
    std::string author;
  };
  static constexpr int kMaxRows = 6;
  // Live results for search fields: fills up to maxRows rows for `query` and
  // returns the total match count, or -1 when it stopped early because a button
  // contact closed (retried at the next pause). Called from the main task with
  // the render lock held, once per typing pause. Must not change the caller's
  // state: a cancelled search leaves the caller as it was.
  using Preview = std::function<int(const std::string& query, Row* rows, int maxRows)>;

  // Fields the trees can type (they are Latin): passwords, and fields whose
  // keyboard would start on a Latin layout.
  static bool supports(InputType type, freeink::ui::KeyboardLayoutId startLayout);

  enum class Action : uint8_t { None, Redraw, Submit, Cancel };

  void begin(bool password, bool search, size_t maxLength, Preview preview, const std::string& text, unsigned long now);
  // One main-loop pass. Mutates `text`; Redraw means "requestUpdate()".
  Action loop(const MappedInputManager& input, std::string& text, unsigned long now);
  // True once per settle when the results are stale: the caller takes the
  // render lock (Try: never wait for a refresh) and calls refreshPreview().
  bool previewDue() const { return previewDue_; }
  // False when the preview was interrupted (nothing changed, nothing to draw).
  bool refreshPreview(const std::string& text);
  void render(const GfxRenderer& r, const char* header, const char* tag);

  static constexpr unsigned long kHoldMs = 400;    // CrossPoint's power long-press threshold
  static constexpr unsigned long kSettleMs = 600;  // burst/settle boundary
  static constexpr unsigned long kRepeatMs = 300;  // backspace auto-repeat

 private:
  struct Chrome {
    std::string labels[tree_input::kKeys];
    std::string path[6];
    int pathCount = 0;
    bool pending = false;
    bool accents = false;
    bool map = false;
    bool moreKey = false;  // key 4 is MORE (weighted tree, Ready): draw its arrow
    const tree_input::Node* mapNode = nullptr;
    tree_input::Caps caps = tree_input::Caps::Off;
  };
  struct View {
    std::string text;
    Chrome chrome;
    Row rows[kMaxRows];
    int rowCount = 0;
    int total = 0;
    bool hasResults = false;  // a query was searched (show the box, even empty)
    std::string query;        // what the rows were searched for
  };

  tree_input::Engine engine;
  bool password = false;
  bool search = false;
  size_t maxLength = 0;
  Preview preview;

  // Accent picker: open after a hold on a letter's final tap.
  bool accentsOpen = false;
  const char* accentForms[tree_input::kKeys] = {};
  bool mapOpen = false;

  // Front key being held (-1 none): what its hold would do.
  enum class HoldKind : uint8_t { None, Accents, Map };
  int heldKey = -1;
  HoldKind heldKind = HoldKind::None;
  unsigned long heldSince = 0;
  char heldTyped[8] = {};

  // Side buttons: tap on release, hold at kHoldMs.
  struct Side {
    bool down = false;
    bool fired = false;
    unsigned long since = 0;
    unsigned long nextRepeat = 0;
    bool repeating = false;
    bool leave = false;  // hold armed Leave (left) or Done (right): acts on release
  };
  Side left, right;

  unsigned long lastPress = 0;
  Action deferred = Action::None;  // Cancel/Submit waiting for the pass after the release
  bool chromeStale = false;
  bool previewDue_ = false;
  std::string lastQuery;

  std::mutex viewMutex;
  View view;  // guarded by viewMutex

  bool insert(std::string& text, const char* s) const;
  static bool backspace(std::string& text);
  Chrome makeChrome() const;
  void publish(const std::string& text, bool withChrome);
  // Records a press for the burst rule; returns whether it is part of a burst.
  bool notePress(unsigned long now);

  // Drawing (all from a View copy).
  void drawField(const GfxRenderer& r, const View& v) const;
  void drawPath(const GfxRenderer& r, const Chrome& c) const;
  void drawKeyBar(const GfxRenderer& r, const Chrome& c) const;
  void drawSides(const GfxRenderer& r, const Chrome& c) const;
  void drawResults(const GfxRenderer& r, const View& v) const;
  void drawMap(const GfxRenderer& r, const Chrome& c) const;
};
