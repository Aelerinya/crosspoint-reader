#include "LibraryListActivity.h"

#include <BoardConfig.h>
#include <Epub.h>
#include <FreeInkUIIcon.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryText.h>
#include <Logging.h>
#include <Memory.h>
#include <Txt.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "activities/network/SendBookActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/Sprite.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "components/icons/headerIcons.h"
#include "components/icons/listIcons.h"
#include "components/icons/search32.h"
#include "components/themes/extra/DeckList.h"
#include "components/themes/extra/DeckTheme.h"
#include "fontIds.h"
#include "images/DeckOperator.h"
#include "util/BookCacheUtils.h"
#include "util/BookProgress.h"

namespace fui = freeink::ui;

namespace {
constexpr int SIDE_PADDING = 12;

// Side clearance for the footer text in the panel's bottom corners.
int bottomCornerClearance() {
  const auto& board = BoardConfig::ACTIVE;
  return board.bottomCornerRadius != 0 ? board.bottomCornerRadius : board.cornerRadius;
}

constexpr unsigned long LONG_PRESS_MS = 1000;

constexpr int RECENT_TAB = 0;
constexpr int TITLE_TAB = 1;
constexpr int AUTHOR_TAB = 2;
constexpr int TAB_SLOTS = AUTHOR_TAB + 1;

constexpr bool isDescending(const library::SortOrder order) {
  return order == library::SortOrder::RecentDesc || order == library::SortOrder::TitleDesc ||
         order == library::SortOrder::AuthorDesc;
}

constexpr bool isRecentSort(const library::SortOrder order) {
  return order == library::SortOrder::RecentAsc || order == library::SortOrder::RecentDesc;
}

constexpr bool isAuthorSort(const library::SortOrder order) {
  return order == library::SortOrder::AuthorAsc || order == library::SortOrder::AuthorDesc;
}

constexpr library::SortOrder orderForTab(const int tab, const uint8_t descendingTabs) {
  const bool descending = (descendingTabs & (1u << tab)) != 0;
  if (tab == TITLE_TAB) return descending ? library::SortOrder::TitleDesc : library::SortOrder::TitleAsc;
  if (tab == AUTHOR_TAB) return descending ? library::SortOrder::AuthorDesc : library::SortOrder::AuthorAsc;
  return descending ? library::SortOrder::RecentDesc : library::SortOrder::RecentAsc;
}

const char* tabLabelFor(const int tab) {
  if (tab == TITLE_TAB) return tr(STR_LIBRARY_TAB_TITLE);
  if (tab == AUTHOR_TAB) return tr(STR_LIBRARY_TAB_AUTHOR);
  return tr(STR_LIBRARY_TAB_RECENT);
}

}  // namespace

LibraryListActivity::LibraryListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiTabListActivity("Library", renderer, mappedInput, true) {
  // Three short tab labels: a full-slot pill would stretch across a third of
  // the screen, so cap it at the label plus padding (slots stay put).
  tabPillMaxPad = 16;
}

void LibraryListActivity::onEnter() {
  // One lock across the base lifecycle AND the data phase: the base onEnter
  // schedules a paint, and the render task must not read the index or the
  // filter before they are in place. The rebuild also needs the lock: the
  // render task's SD-loaded fonts read glyph data at draw time, and the walk
  // needs the card to itself.
  RenderLock lock(*this);
  {
    std::lock_guard<std::mutex> covers(coverMutex);
    coverWorkerStop = false;
  }
  UiTabListActivity::onEnter();
  app.on(ACTION_SEARCH, &LibraryListActivity::searchActionTrampoline, this);
  app.on(ACTION_REBUILD, &LibraryListActivity::rebuildActionTrampoline, this);
  app.on(ACTION_BACK, &LibraryListActivity::backActionTrampoline, this);

  // Recent is backed by the resident store. Prune before opening the index so
  // its persistence write never overlaps the long-lived index reader.
  if (RECENT_BOOKS.pruneMissing()) RECENT_BOOKS.saveToFile();

  // Rebuild when the index is missing, invalid, or was built with the other
  // metadata mode. Otherwise entering the screen stays instant.
  const bool readMetadata = SETTINGS.libraryUseMetadata != 0;
  const bool rebuildNeeded = library::isLibraryIndexDirty() || !index.open(library::libraryIndexPath()) ||
                             index.header().metadataEnabled != readMetadata;
  if (rebuildNeeded) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    rebuildIndex();
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  }
  degraded = index.isOpen() && index.ranksDegraded();
  if (index.isOpen() && index.dedupDegraded()) {
    LOG_ERR("LIB", "index was built without duplicate detection");
  }
  resolvePinned();

  // Entered while Confirm was still held (typical when launched from the home
  // menu): ignore its release, or we would open whatever sits at row 0.
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  requestUpdate(true);
}

void LibraryListActivity::onExit() {
  stopCoverWorker();
  index.close();
  Activity::onExit();
}

bool LibraryListActivity::rebuildIndex() {
  library::BuildStats stats;
  const bool ok = library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0);
  if (!ok) {
    LOG_ERR("LIB", "index build failed");
    return false;
  }
  LOG_INF("LIB", "reconciled: %u unchanged, %u added, %u renamed, %u removed, %u enriched (%u dup, %u unreadable)",
          static_cast<unsigned>(stats.unchanged), static_cast<unsigned>(stats.added),
          static_cast<unsigned>(stats.renamed), static_cast<unsigned>(stats.removed),
          static_cast<unsigned>(stats.enriched), static_cast<unsigned>(stats.duplicatesDropped),
          static_cast<unsigned>(stats.unreadableSkipped));
  if (stats.dedupDegraded) LOG_ERR("LIB", "rebuild completed without duplicate detection");
  return true;
}

void LibraryListActivity::swallowHeldReleases() {
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  lockNextBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
}

int LibraryListActivity::selectedEntry() const {
  const int entry = ringPos() - 1;
  return entry < 0 ? 0 : entry;
}

// The pinned overlay applies only to the shelf that reads as "what am I up
// to": the unfiltered Recent sort, newest first. A search result is a flat
// list the reader narrowed down on purpose, and the ascending toggle asks for
// oldest-first, which pinned fresh reads would contradict.
int LibraryListActivity::pinnedCount() const {
  if (activeTabIndex != RECENT_TAB || !query.empty() || !isDescending(sortOrder)) return 0;
  return pinnedTotal;
}

void LibraryListActivity::resolvePinned() {
  const auto& books = RECENT_BOOKS.getBooks();
  pinnedTotal = static_cast<uint8_t>(std::min<size_t>(books.size(), RecentBooksStore::MAX_RECENT_BOOKS));
  for (int i = 0; i < pinnedTotal; i++) pinnedAscRows[i] = 0xFFFF;
  if (pinnedTotal > 0 && index.isOpen()) {
    library::BookIdentity identities[RecentBooksStore::MAX_RECENT_BOOKS];
    for (int i = 0; i < pinnedTotal; i++) {
      const std::string& path = books[static_cast<size_t>(i)].path;
      identities[i].pathHash = library::clixPathHash(path.data(), path.size());
      // Size is only a lookup prefilter; 0 (stat failed, e.g. the index handle
      // is the card's one open reader) falls back to hash-only matching.
      identities[i].fileSize = 0;
      HalFile file;
      if (Storage.openFileForRead("LIB", path.c_str(), file)) {
        identities[i].fileSize = static_cast<uint32_t>(file.fileSize());
      }
    }
    if (!index.recentRowsFor(identities, pinnedTotal, pinnedAscRows)) {
      // Without the match the overlay would duplicate every pinned book that is
      // also in the index; better to drop the pins than to show doubles.
      LOG_ERR("LIB", "recent-book lookup failed; overlay disabled");
      pinnedTotal = 0;
    }
  }
  refreshOverlap();
}

void LibraryListActivity::refreshOverlap() {
  overlapCount = 0;
  const int total = static_cast<int>(index.bookCount());
  for (int i = 0; i < pinnedTotal; i++) {
    if (pinnedAscRows[i] == 0xFFFF || pinnedAscRows[i] >= total) continue;
    const uint16_t row =
        isDescending(sortOrder) ? static_cast<uint16_t>(total - 1 - pinnedAscRows[i]) : pinnedAscRows[i];
    overlapRows[overlapCount++] = row;
  }
  std::sort(overlapRows, overlapRows + overlapCount);
}

void LibraryListActivity::openSelectedBook() {
  std::string path;
  if (selectedEntry() < pinnedCount()) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (selectedEntry() >= static_cast<int>(books.size())) return;
    path = books[static_cast<size_t>(selectedEntry())].path;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(selectedEntry())));
    if (ordinal == 0xFFFF) return;

    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
      LOG_ERR("LIB", "cannot resolve path for row %d", selectedEntry());
      return;
    }
  }
  openBookByPath(path);
}

// Shared by row activation and the options menu: the reader screen this opens
// has its own surfaces; a lingering tap flash would gray an unrelated element
// there. The index handle is released first — on hardware only one reader can
// hold a file open at a time, and the reader is about to open files of its own.
void LibraryListActivity::openBookByPath(const std::string& path) {
  app.clearTapFlash();
  stopCoverWorker();
  index.close();
  onSelectBook(path);
}

void LibraryListActivity::activateIndex(const int index) {
  if (groupsCollapsed && isAuthorSort(sortOrder)) {
    openAuthor(index);
  } else if (groupsCollapsed) {
    expandGroup(index);
  } else {
    openSelectedBook();
  }
}

// Row long-press prompts delete wherever grouping does not own the gesture:
// an active search is already a flat list the reader narrowed down on purpose
// ("find it, hold it, delete it"), and so is an open author's list. The
// unfiltered Title list keeps collapse-to-groups. The Recent shelf always
// opens the row options menu.
bool LibraryListActivity::deleteEligible() const { return !groupsCollapsed && (!query.empty() || !groupable()); }

void LibraryListActivity::onRowLongPress(const int index) {
  if (isRecentSort(sortOrder)) {
    showRecentBookOptions(index);
  } else if (deleteEligible()) {
    promptDeleteBook(index);
  } else if (!groupsCollapsed && groupable()) {
    collapseGroups(index);
  } else {
    activateIndex(index);
  }
}

// Recent-shelf long-press menu (button hold and touch long-press). The first
// rows may come from RecentBooksStore; the rest are index rows sorted by
// modification time. Only store rows can be removed from recents.
void LibraryListActivity::showRecentBookOptions(const int entry) {
  if (entry < 0 || entry >= listCount()) return;

  std::string path;
  std::string title;
  std::string author;
  const bool isStoreRow = entry < pinnedCount();
  if (isStoreRow) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (entry >= static_cast<int>(books.size())) return;
    path = books[static_cast<size_t>(entry)].path;
    title = books[static_cast<size_t>(entry)].title;
    author = books[static_cast<size_t>(entry)].author;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record) || !index.readPath(record, path) ||
        !rowTextFor(entry, title, author)) {
      LOG_ERR("LIB", "cannot resolve Recent row %d", entry);
      return;
    }
  }

  enum Action { OPEN, SEND, REMOVE_RECENT, REBUILD, DELETE };
  static constexpr Action STORE_ACTIONS[] = {OPEN, SEND, REMOVE_RECENT, REBUILD, DELETE};
  static constexpr Action INDEX_ACTIONS[] = {OPEN, SEND, REBUILD, DELETE};
  const char* STORE_OPTIONS[] = {tr(STR_OPEN), tr(STR_SEND_TO_READER), tr(STR_REMOVE_FROM_RECENTS),
                                 tr(STR_LIBRARY_REBUILD), tr(STR_DELETE)};
  const char* INDEX_OPTIONS[] = {tr(STR_OPEN), tr(STR_SEND_TO_READER), tr(STR_LIBRARY_REBUILD), tr(STR_DELETE)};
  app.clearTapFlash();
  optionPopup.show(tr(STR_LIBRARY), title.c_str(), isStoreRow ? STORE_OPTIONS : INDEX_OPTIONS, isStoreRow ? 5 : 4, 0,
                   [this, path, title, isStoreRow](const int choice) {
                     swallowHeldReleases();
                     switch ((isStoreRow ? STORE_ACTIONS : INDEX_ACTIONS)[choice]) {
                       case OPEN:
                         openBookByPath(path);
                         break;
                       case SEND:
                         sendBookByPath(path, title);
                         break;
                       case REMOVE_RECENT:
                         promptRemoveRecentBook(path, title);
                         break;
                       case REBUILD:
                         promptRebuildIndex();
                         break;
                       case DELETE:
                         promptDeleteBookByPath(path, title);
                         break;
                     }
                   });
  if (deck::listsActive()) {
    // Deck sheet header: cover, title, "AUTHOR · 3% READ".
    std::string meta = author;
    const int progress = loadBookProgress(path);
    if (progress >= 0) {
      if (!meta.empty()) meta += " \xc2\xb7 ";
      meta += std::to_string(progress) + "% READ";
    }
    // The row thumb, if made; no worker request while the sheet is up.
    optionPopup.setBookSheet(deck::BookCardInfo{title, std::move(meta), deck::cachedBookThumb(path)});
  }
  requestUpdate();
}

void LibraryListActivity::sendBookByPath(const std::string& path, const std::string& title) {
  auto sender = makeUniqueNoThrow<SendBookActivity>(renderer, mappedInput, path, title);
  if (!sender) {
    LOG_ERR("LIB", "OOM: send activity");
    return;
  }
  stopCoverWorker();  // it would write the same cover thumb as the send screen
  startActivityForResult(std::move(sender), [this](const ActivityResult&) { resumeCoverWorker(); });
}

#if FREEINK_CAP_TOUCH
void LibraryListActivity::swipeDelete(const int entry) {
  activeNav().selected = entry + 1;
  if (isRecentSort(sortOrder) && entry < pinnedCount()) {
    const auto& book = RECENT_BOOKS.getBooks()[static_cast<size_t>(entry)];
    promptDeleteBookByPath(book.path, book.title);
  } else {
    promptDeleteBook(entry);
  }
}
#endif

// Manual index refresh, same card discipline as the onEnter rebuild: the walk
// wants the card to itself, and the render task must not read the index (or
// the filter) around it.
void LibraryListActivity::promptRebuildIndex() {
  RenderLock lock(*this);
  stopCoverWorker();  // the walk wants the card to itself
  GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
  index.close();
  rebuildIndex();
  if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  resetAfterRebuild();
  requestUpdate(true);
}

void LibraryListActivity::resetAfterRebuild() {
  // Sort positions, group starts, and pinned rows all point into the old order.
  applyFilter();
  resolvePinned();
  auto& nav = activeNav();
  const int count = listCount();
  if (count == 0) {
    nav.selected = 0;
  } else if (nav.selected > count) {
    nav.selected = count;
  }
  nav.followOnBuild = true;
}

void LibraryListActivity::promptRemoveRecentBook(const std::string& path, const std::string& title) {
  const bool reopenIndex = index.isOpen();
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_REMOVE_FROM_RECENTS), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: recent removal confirmation");
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  stopCoverWorker();  // paused under the dialog
  startActivityForResult(std::move(confirmation), [this, path, reopenIndex](const ActivityResult& result) {
    swallowHeldReleases();
    resumeCoverWorker();
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    if (!result.isCancelled && RECENT_BOOKS.removeByPath(path)) {
      resolvePinned();
      closeRouting();
      auto& nav = activeNav();
      const int count = listCount();
      if (count == 0) {
        nav.selected = 0;
      } else if (nav.selected > count) {
        nav.selected = count;
      }
      nav.followOnBuild = true;
    }
  });
}

void LibraryListActivity::promptDeleteBook(const int entry) {
  if (!index.isOpen() || entry < 0 || entry >= bookRowCount()) return;
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  if (ordinal == 0xFFFF) return;

  std::string path;
  library::ClixRecord record{};
  if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
    LOG_ERR("LIB", "cannot resolve path for row %d", entry);
    return;
  }
  std::string title;
  std::string author;
  rowTextFor(entry, title, author);
  promptDeleteBookByPath(path, title);
}

void LibraryListActivity::promptDeleteBookByPath(const std::string& path, const std::string& title) {
  // The dialog and the delete both want the card; reopen when we resume.
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_ITEM_CONFIRM), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: delete confirmation");
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  stopCoverWorker();  // paused under the dialog
  startActivityForResult(std::move(confirmation), [this, path](const ActivityResult& result) {
    swallowHeldReleases();
    {
      // Same lock rationale as onEnter: the walk wants the card to itself, and
      // the render task must not read the index (or the filter) around the
      // rebuild.
      RenderLock lock(*this);
      if (!result.isCancelled) {
        stopCoverWorker();  // no thumb write while the book and its cache are deleted
        LOG_DBG("LIB", "deleting %s", path.c_str());
        if (!removeBookFile(path)) LOG_ERR("LIB", "cannot delete %s", path.c_str());
        if (RECENT_BOOKS.removeByPath(path)) RECENT_BOOKS.saveToFile();
        GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
        rebuildIndex();
      }
      if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
      if (!result.isCancelled) {
        resetAfterRebuild();
      }
    }
    resumeCoverWorker();
    if (!result.isCancelled) {
      closeRouting();
      requestUpdate(true);
    }
  });
}

void LibraryListActivity::openSearch() {
  app.clearTapFlash();
  // No key filtering here on purpose. Greying out the letters that lead nowhere
  // was built, tested on device and removed: a letter you can see but cannot
  // reach reads as a broken keyboard, and the eye keeps returning to it.
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_LIBRARY_SEARCH), query, 48,
                                                           InputType::Text);
  if (!keyboard) {
    LOG_ERR("LIB", "OOM: search keyboard");
    return;
  }
  // Deck tree input: live results under the field, once per typing pause.
  keyboard->setSearchField([this](const std::string& q, DeckTreeInput::Row* rows, const int maxRows) {
    return previewMatches(q, rows, maxRows);
  });
  stopCoverWorker();  // paused under the keyboard
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    swallowHeldReleases();
    resumeCoverWorker();
    if (result.isCancelled) return;
    query = std::get<KeyboardResult>(result.data).text;
    {
      RenderLock lock(*this);  // the walk reads the shared index handle
      applyFilter();
    }
    auto& nav = activeNav();
    if (!query.empty() && filteredCount == 0 && !degraded) {
      // Up from the tab bar reopens Search even with no results.
      nav.selected = 0;
    } else {
      // A non-empty result belongs to the list: land on
      // its first surviving row, not on the strip.
      nav.selected = 1;
    }
    nav.top = 0;
    requestUpdate();
  });
}

void LibraryListActivity::stepTab(const int direction) {
  const int next = (activeTab() + (direction > 0 ? 1 : TAB_SLOTS - 1)) % TAB_SLOTS;
  selectTab(next, false);
}

void LibraryListActivity::onTabAction(const int index) {
  app.clearTapFlash();
  selectTab(index, true);
}

void LibraryListActivity::selectTab(const int index, const bool toggleIfActive) {
#if FREEINK_CAP_TOUCH
  closeSwipeDelete();
#endif
  if (index < 0 || index >= TAB_SLOTS) return;
  if (toggleIfActive && index == activeTab()) descendingTabs ^= static_cast<uint8_t>(1u << index);
  sortOrder = orderForTab(index, descendingTabs);
  activeTabIndex = index;
  // The filter, author groups and overlap rows hold positions in the old
  // order, so they must be rebuilt (with the render task off the index).
  {
    RenderLock lock(*this);
    applyFilter();
    refreshOverlap();
  }
  // Tab changes happen only while the bar owns focus. A tab's remembered row
  // must not pull focus back into the list after the switch.
  auto& nav = activeNav();
  nav.selected = 0;
  nav.top = 0;
  requestUpdate();
}

void LibraryListActivity::toggleSortDirection() { selectTab(activeTab(), true); }

int LibraryListActivity::tabCount() const { return TAB_SLOTS; }

int LibraryListActivity::activeTab() const { return activeTabIndex; }

const char* LibraryListActivity::tabLabel(const int index) const { return tabLabelFor(index); }

fui::TabIndicator LibraryListActivity::tabIndicator(const int index) const {
  if (index != activeTab()) return fui::TabIndicator::None;
  return isDescending(sortOrder) ? fui::TabIndicator::Down : fui::TabIndicator::Up;
}

int LibraryListActivity::bookRowCount() const {
  if (!query.empty()) return static_cast<int>(filteredCount);
  if (authorOpen()) return openCount;
  // Pinned books already in the index are skipped below the pins, not doubled;
  // pinned books the index missed still show, so the difference stays split.
  const int pinned = pinnedCount();
  return static_cast<int>(index.bookCount()) + (pinned > 0 ? pinned - overlapCount : 0);
}

int LibraryListActivity::listCount() const { return groupsCollapsed ? static_cast<int>(groupCount) : bookRowCount(); }

// Entry position on screen to row position in the sort order. Identity while
// unfiltered and unpinned, so the shelf costs nothing when nothing is typed.
// With pins active, entries below pinnedCount() belong to the store and must
// not reach this; the rest walk past the pinned books' own sort rows.
int LibraryListActivity::rowFor(const int entry) const {
  if (!query.empty()) {
    if (entry < 0 || entry >= static_cast<int>(filteredCount) || !filtered) return 0;
    return filtered[entry];
  }
  if (authorOpen()) return openFirst + entry;
  const int pinned = pinnedCount();
  if (pinned == 0) return entry;
  int row = entry - pinned;
  for (int i = 0; i < overlapCount; i++) {
    if (overlapRows[i] <= row) row++;
  }
  return row;
}

bool LibraryListActivity::groupable() const {
  return !degraded && !isRecentSort(sortOrder) && !authorOpen() && bookRowCount() > 0;
}

uint32_t LibraryListActivity::titleInitialFor(const int entry) {
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) return 0;
  return library::foldedGroupInitial(std::string_view(record.fold, record.foldLen));
}

bool LibraryListActivity::buildGroupStarts() {
  const int count = bookRowCount();
  if (count <= 0) return false;
  if (groupCapacity < count) {
    auto starts = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(count));
    if (!starts) {
      LOG_ERR("LIB", "cannot allocate %u-byte group map", static_cast<unsigned>(count * sizeof(uint16_t)));
      return false;
    }
    groupStarts = std::move(starts);
    groupCapacity = static_cast<uint16_t>(count);
  }

  groupCount = 0;
  uint32_t previousInitial = 0;
  std::string previousAuthor;
  std::string title;
  std::string author;
  previousAuthor.reserve(128);
  title.reserve(128);
  author.reserve(128);
  for (int entry = 0; entry < count; entry++) {
    bool startsGroup = entry == 0;
    if (isAuthorSort(sortOrder)) {
      rowTextFor(entry, title, author);
      startsGroup = startsGroup || author != previousAuthor;
      previousAuthor = author;
    } else {
      const uint32_t initial = titleInitialFor(entry);
      startsGroup = startsGroup || initial != previousInitial;
      previousInitial = initial;
    }
    if (startsGroup) groupStarts[groupCount++] = static_cast<uint16_t>(entry);
  }
  LOG_DBG("LIB", "group map: %u groups, %u bytes", static_cast<unsigned>(groupCount),
          static_cast<unsigned>(groupCapacity * sizeof(uint16_t)));
  return groupCount > 0;
}

int LibraryListActivity::groupForBook(const int bookEntry) const {
  int group = 0;
  while (group + 1 < groupCount && groupStarts[group + 1] <= bookEntry) group++;
  return group;
}

bool LibraryListActivity::collapseGroups(const int bookEntry) {
  RenderLock lock(*this);  // the walk reads the shared index handle
  if (!groupable() || !buildGroupStarts()) return false;
  expandedNav = activeNav();
  groupsCollapsed = true;
  auto& nav = activeNav();
  nav.reset(groupForBook(bookEntry) + 1);
  requestUpdate();
  return true;
}

void LibraryListActivity::expandGroup(const int groupEntry) {
  if (!groupsCollapsed || groupEntry < 0 || groupEntry >= groupCount) return;
  const int bookEntry = groupStarts[groupEntry];
  groupsCollapsed = false;
  activeNav() = expandedNav;
  auto& nav = activeNav();
  nav.selected = bookEntry + 1;
  nav.top = bookEntry;
  nav.followOnBuild = true;
  requestUpdate();
}

void LibraryListActivity::enterAuthorShelf() {
  openGroup = -1;
  if (!query.empty() || !isAuthorSort(sortOrder) || !groupable() || !buildGroupStarts()) return;
  groupsCollapsed = true;
}

void LibraryListActivity::openAuthor(const int groupEntry) {
  // Reads the index and sets state the render task draws from.
  RenderLock lock(*this);
  if (!groupsCollapsed || groupEntry < 0 || groupEntry >= groupCount) return;
  // Unfiltered Author sort has no pins, so group entries are sort rows.
  const int end = groupEntry + 1 < groupCount ? groupStarts[groupEntry + 1] : bookRowCount();
  openFirst = groupStarts[groupEntry];
  openCount = static_cast<uint16_t>(end - openFirst);
  authorsNav = activeNav();
  groupsCollapsed = false;
  openGroup = groupEntry;
  std::string title, author;
  rowTextFor(0, title, author);
  openAuthorName = author.empty() ? std::string(tr(STR_LIBRARY_UNKNOWN_AUTHOR)) : author;
  activeNav().reset(1);
  requestUpdate();
}

void LibraryListActivity::closeAuthor() {
  RenderLock lock(*this);
  if (!authorOpen()) return;
  openGroup = -1;
  groupsCollapsed = true;
  activeNav() = authorsNav;
  requestUpdate();
}

void LibraryListActivity::restoreExpandedList() {
  if (!groupsCollapsed) return;
  groupsCollapsed = false;
  activeNav() = expandedNav;
  requestUpdate();
}

// One pass over the sort order, keeping what matches. No index, no cache: at the
// 4096-book format cap this is 4096 comparisons of at most 96 bytes. The result
// array is allocated once with the exact upper bound and fails back to an
// explicit message rather than letting vector growth abort the firmware.
// One book against a folded query: the title fold first; on a miss the author
// is read into `author` (authorRead says whether it was). The stored fold covers
// the title only, so the author has to be read and folded here. That is the
// search most worth having: the reader who knows the author usually also knows
// where the book is, while "emily" finding Alice Hunter is the case the shelf
// exists to answer.
bool LibraryListActivity::recordMatches(const library::ClixRecord& record, const std::string& needle,
                                        std::string& author, bool& authorRead) {
  author.clear();
  authorRead = false;
  if (library::matchesQuery(std::string_view(record.fold, record.foldLen), needle)) return true;
  authorRead = index.readAuthor(record, author);
  return authorRead && library::matchesQuery(library::fold(author), needle);
}

void LibraryListActivity::applyFilter() {
  groupsCollapsed = false;
  openGroup = -1;
  groupCount = 0;
  filtered.reset();
  filteredCount = 0;
  filterFailed = false;
  // The header shows the active query in place of the screen title, so the
  // reader can see what narrowed the list without reopening the keyboard.
  headerSearchTitle = query.empty() ? std::string() : "“" + query + "”";
  if (query.empty()) {
    enterAuthorShelf();
    return;
  }

  const std::string needle = library::fold(query);
  const int total = static_cast<int>(index.bookCount());
  if (total <= 0) return;

  auto matches = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(total));
  if (!matches) {
    LOG_ERR("LIB", "cannot allocate %u-byte search result buffer", static_cast<unsigned>(total * sizeof(uint16_t)));
    filterFailed = true;
    return;
  }

  uint16_t matchCount = 0;
  std::string author;
  bool authorRead = false;
  for (int row = 0; row < total; row++) {
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(row));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) continue;
    if (recordMatches(record, needle, author, authorRead)) matches[matchCount++] = static_cast<uint16_t>(row);
  }
  filtered = std::move(matches);
  filteredCount = matchCount;
}

// Read-only counterpart of applyFilter() for the Deck keyboard's live results:
// the same recordMatches(), no allocation, no change to the shelf. Stops (returns -1) as
// soon as a button contact closes, so the walk never swallows a tap.
int LibraryListActivity::previewMatches(const std::string& q, DeckTreeInput::Row* rows, const int maxRows) {
  const std::string needle = library::fold(q);
  const int total = static_cast<int>(index.bookCount());
  int count = 0;
  std::string author;
  for (int row = 0; row < total; row++) {
    // A pin read plus two ADC samples: every 16 records is often enough.
    if ((row & 15) == 0 && gpio.rawInputActive()) return -1;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(row));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) continue;
    bool authorRead = false;
    if (!recordMatches(record, needle, author, authorRead)) continue;
    if (count < maxRows) {
      DeckTreeInput::Row& out = rows[count];
      if (!authorRead) authorRead = index.readAuthor(record, author);
      out.author = authorRead ? author : std::string();
      if (!index.readTitle(record, out.title) || out.title.empty()) index.readName(record, out.title);
      if (out.title.empty()) out.title = tr(STR_LIBRARY_UNKNOWN_TITLE);
    }
    count++;
  }
  return count;
}

// Staged back-out, shared by the Back button and the header's back arrow:
// clear the search, close an open author or expand collapsed groups, return
// focus to the tabs, then leave for home.
void LibraryListActivity::handleBackAction() {
  auto& nav = activeNav();
  if (!query.empty()) {
    query.clear();
    {
      RenderLock lock(*this);
      applyFilter();
    }
    nav.selected = 0;
    nav.top = 0;
    requestUpdate();
  } else if (authorOpen()) {
    closeAuthor();
  } else if (groupsCollapsed && !isAuthorSort(sortOrder)) {
    restoreExpandedList();
  } else if (!tabsFocused() && !degraded) {
    // Keep the current list and viewport while returning focus to the tabs.
    nav.selected = 0;
    requestUpdate();
  } else {
    onGoHome();
  }
}

void LibraryListActivity::searchActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->openSearch();
}

void LibraryListActivity::backActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->handleBackAction();
}

void LibraryListActivity::rebuildActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->promptRebuildIndex();
}

// Title and author for one entry, read straight from the index. Only ever
// called for rows about to be drawn, so at most a screenful of strings exists
// at once.
bool LibraryListActivity::rowTextFor(const int entry, std::string& title, std::string& author, std::string* fileName) {
  title.clear();
  author.clear();
  if (fileName) fileName->clear();
  if (entry < pinnedCount()) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (entry < 0 || entry >= static_cast<int>(books.size())) return false;
    const auto& book = books[static_cast<size_t>(entry)];
    title = book.title;
    author = book.author;
    if (fileName) *fileName = book.path;
    return true;
  }
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal != 0xFFFF && index.readRecord(ordinal, record)) {
    // The build already decided both fields — from the book's own metadata when
    // it has any, and with one spelling chosen per author across the library.
    // Re-parsing the name here would throw that away, and only works while the
    // name still looks like "Title - Author".
    if (!index.readAuthor(record, author)) author.clear();
    // The stored title when the book gave one, the filename otherwise.
    if (!index.readTitle(record, title) || title.empty()) index.readName(record, title);
    if (fileName) index.readName(record, *fileName);
  }
  if (title.empty()) title = tr(STR_LIBRARY_UNKNOWN_TITLE);
  return true;
}

bool LibraryListActivity::handleCustomInput() {
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;

  if (lockNextConfirmRelease && mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    lockNextConfirmRelease = false;
    return true;
  }
  if (lockNextBackRelease && mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    lockNextBackRelease = false;
    return true;
  }

  return false;
}

bool LibraryListActivity::handleButtons() {
  const int count = listCount();

  // Every hold action fires at the threshold, mid-hold, including the ones
  // that open a dialog (remove-recent, delete). The release that follows is
  // armed as suppressed by wasLongPressed() and consumed globally by
  // ActivityManager::loop() before any activity runs, so it cannot land in
  // the freshly opened confirmation and select its default.
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, LONG_PRESS_MS)) {
    if (tabsFocused()) {
      if (!degraded) toggleSortDirection();
    } else if (isRecentSort(sortOrder)) {
      showRecentBookOptions(selectedEntry());
    } else if (deleteEligible()) {
      if (count > 0) promptDeleteBook(selectedEntry());
    } else if (!groupsCollapsed && groupable()) {
      collapseGroups(selectedEntry());
    } else {
      activateIndex(selectedEntry());
    }
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    handleBackAction();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (tabsFocused()) {
      stepTab(1);
      return true;
    }
    if (count > 0) activateIndex(selectedEntry());
    return true;
  }

  return false;
}

void LibraryListActivity::navigateButtons() {
  const int count = listCount();
  if (mappedInput.wasPressed(MappedInputManager::Button::NavNext) ||
      mappedInput.wasPressed(MappedInputManager::Button::NavPrevious)) {
    navigationStartedOnTabs = tabsFocused();
  }
  buttonNavigator.onNextPress([this, count] {
    if (count > 0) moveRingTo(ringPos() == count ? 1 : ringPos() + 1);
  });
  buttonNavigator.onPreviousPress([this, count] {
    if ((!navigationStartedOnTabs || degraded) && count > 0) {
      moveRingTo(ringPos() <= 1 ? count : ringPos() - 1);
    }
  });
  // Search is an activation: defer it so holding Previous can still step tabs.
  buttonNavigator.onPreviousRelease([this] {
    if (navigationStartedOnTabs && tabsFocused() && !degraded) openSearch();
  });
  // A held button steps tabs while the strip has focus (the base behaviour
  // Settings keeps) and page-jumps once the selection is down in the rows,
  // where fast travel through a long shelf is what a hold means.
  buttonNavigator.onNextContinuous([this, count] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::nextPageIndex(selectedEntry(), count, activeNav().pageRows()) + 1);
    }
  });
  buttonNavigator.onPreviousContinuous([this, count] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(-1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::previousPageIndex(selectedEntry(), count, activeNav().pageRows()) + 1);
    }
  });
}

void LibraryListActivity::buildRows(UiScreen& screen) {
  auto& nav = activeNav();
  const int count = listCount();
  const bool authorGrouped = isAuthorSort(sortOrder) && !authorOpen();
  const bool grouped = !isRecentSort(sortOrder) && !authorOpen();

  fui::ListProps props;
  props.count = static_cast<uint16_t>(count);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 1;
  // Breathing room between rows; the dense theme default packs the two-line
  // rows edge-to-edge.
  props.rowGap = std::max<int16_t>(screen.theme().listRowGap, 6);
  props.headerUnderline = false;
  syncTabListViewport(screen, props);

  // Keep one extra entry in the reusable window for a clipped trailing row.
  const size_t cap = static_cast<size_t>(nav.visibleRows > 0 ? nav.visibleRows : 1) + 1;
  if (winTitles.size() < cap) winTitles.resize(cap);
  if (winAuthors.size() < cap) winAuthors.resize(cap);
  if (!groupsCollapsed && winHeaders.size() < cap) winHeaders.resize(cap);
  winItems.clear();
  if (winItems.capacity() < cap) winItems.reserve(cap);

  int rows = 0;
  int headers = 0;
  uint32_t previousInitial = 0;
  std::string rowFile;
  rowFile.reserve(128);
  // Capture this after syncTabListViewport(), which may clamp nav.top.
  const int windowStart = static_cast<int>(props.topIndex);
  for (int entry = windowStart; entry < count && rows < static_cast<int>(cap); entry++) {
    std::string& title = winTitles[static_cast<size_t>(rows)];
    std::string& author = winAuthors[static_cast<size_t>(rows)];
    fui::ListItem item;
    if (groupsCollapsed) {
      const int bookEntry = groupStarts[entry];
      if (authorGrouped) {
        rowTextFor(bookEntry, title, author);
        formatAuthorHeading(author, title);
      } else {
        formatInitialHeading(titleInitialFor(bookEntry), title);
      }
    } else {
      if (!rowTextFor(entry, title, author, &rowFile)) continue;
      uint32_t initial = 0;
      bool startsGroup = false;
      if (authorGrouped) {
        startsGroup = rows == 0 || author != winAuthors[static_cast<size_t>(rows - 1)];
      } else if (grouped) {
        initial = titleInitialFor(entry);
        startsGroup = rows == 0 || initial != previousInitial;
        previousInitial = initial;
      }
      if (startsGroup) {
        std::string& heading = winHeaders[static_cast<size_t>(headers++)];
        if (authorGrouped)
          formatAuthorHeading(author, heading);
        else
          formatInitialHeading(initial, heading);
        item.sectionHeading = heading.c_str();
      }
      // Deck rows carry no headings, so they always show the author line.
      if ((!authorGrouped || deck::listsActive()) && !authorOpen() && !author.empty()) item.subtitle = author.c_str();
    }

    item.label = title.c_str();
    // Group headings stay bare; every book row gets its file-type icon.
    if (!groupsCollapsed && !rowFile.empty()) item.icon = listIconFor(UITheme::getFileIcon(rowFile), 32);
    item.actionValue = static_cast<int16_t>(entry);
    winItems.push_back(item);
    rows++;
  }

  props.items = winItems.data();
  props.itemsWindowFirst = static_cast<uint16_t>(windowStart);
  props.itemsWindowCount = static_cast<uint16_t>(winItems.size());
#if FREEINK_CAP_TOUCH
  configureSwipeDelete(screen, props);
#endif
  finishDeckList(screen, props);
  screen.list(props);
  // Deck v2: the Operator lies on top of the list.
  if (deck::listsActive() && deck::companionOn()) drawSprite(renderer, kOpLibrary, 0, 0);
#if defined(ENABLE_SERIAL_LOG) && LOG_LEVEL >= 2
  const int next = nav.drawnRows;
  const auto body = screen.body();
  LOG_DBG("LIB", "page tab=%d top=%d full=%d loaded=%d body=%d..%d next=%d title=%s", activeTabIndex, windowStart,
          nav.drawnRows, rows, body.y, body.bottom(),
          next < rows ? winItems[static_cast<size_t>(next)].actionValue : -1,
          next < rows ? winItems[static_cast<size_t>(next)].label : "<none>");
  LOG_DBG("LIB", "page first=%d title=%s", rows > 0 ? winItems[0].actionValue : -1,
          rows > 0 ? winItems[0].label : "<none>");
#endif
}

void LibraryListActivity::formatInitialHeading(uint32_t initial, std::string& out) {
  out.clear();
  if (initial == 0) {
    out.push_back('#');
    return;
  }
  if (initial >= 'a' && initial <= 'z') initial -= 'a' - 'A';
  utf8AppendCodepoint(initial, out);
}

void LibraryListActivity::formatAuthorHeading(const std::string& author, std::string& out) const {
  out = author.empty() ? std::string(tr(STR_LIBRARY_UNKNOWN_AUTHOR)) : author;
  if (author.empty()) return;
  const size_t lastSpace = out.find_last_of(' ');
  if (lastSpace != std::string::npos && lastSpace + 1 < out.size()) {
    out = out.substr(lastSpace + 1) + ", " + out.substr(0, lastSpace);
  }
}

void LibraryListActivity::buildHeader(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  if (deck::listsActive()) {
    // Deck: the theme's tab header (search stays on the Left button).
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                   headerTitle());
    return;
  }
  const auto& theme = screen.theme();
  fui::HeaderProps header;
  header.title = headerTitle();
  header.titleText = theme.titleText;
  header.titleText.align = theme.headerTitleAlign;
  header.sidePadding = theme.headerSidePadding;
  header.minTouchSize = theme.minTouchSize;
  header.styles = theme.popup;
  if (header.styles.normal.border.kind == fui::PaintKind::None && theme.headerUnderline > 0) {
    header.styles.normal.border = fui::Paint::solid(fui::Color::Black);
    header.styles.normal.borderWidth = theme.headerUnderline;
  }
  header.trailingStyles = fui::plainStyles(fui::Paint::solid(fui::Color::Black));
  header.borderEdges = fui::EdgeBottom;
  // Same battery/clock band as every GUI.drawHeader screen; the header
  // heights are unified across themes, so the buttons derive from the band.
  GUI.applyHeaderStatus(renderer, header);
  if (mappedInput.hasTouch()) {
    header.leadingIcon = fui::bitmapFromIcon(icon_header_back_32);
    header.leadingAction = ACTION_BACK;
  }
  if (!degraded) {
    // Keep both touch actions together on the right; button boards reach
    // rebuild through the row options menu.
    header.trailingIcon = fui::bitmapFromIcon(icon_search_32);
    header.trailingAction = ACTION_SEARCH;
    if (mappedInput.hasTouch()) {
      header.trailingAdjacentIcon = fui::bitmapFromIcon(icon_refresh_cw_32);
      header.trailingAdjacentAction = ACTION_REBUILD;
    }
    // Vertical placement comes from applyHeaderStatus: buttons center on the
    // unified band.
  }
  const auto frameRect = screen.frame().screen();
  // Header and tabs share a screen-relative boundary, independent of bezel insets.
  const fui::Rect band = BaseTheme::headerBand(renderer,
                                               fui::Rect{frameRect.x, static_cast<int16_t>(metrics.topPadding),
                                                         frameRect.width, static_cast<int16_t>(metrics.headerHeight)},
                                               header);
  fui::header(screen.frame(), band, header);
}

void LibraryListActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // The position readout owns the line above the hints; rows must not overlap
  // it.
  constexpr int READOUT_GAP = 4;  // the list's fold sits just above the readout's line box
  const int16_t readoutReserved = static_cast<int16_t>(renderer.getLineHeight(SMALL_FONT_ID) + READOUT_GAP);
  const Rect area = UITheme::getContentArea(renderer);
  const auto bottomInset = static_cast<int16_t>(renderer.getScreenHeight() - area.y - area.height);
  if (deck::listsActive()) {
    buildDeckChrome(screen);
  } else {
    buildHeader(screen);
    screen.setContentMarginFromScreen(
        fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                    static_cast<int16_t>(bottomInset + metrics.buttonHintsHeight + readoutReserved), 0});
    if (!degraded) buildTabBar(screen);
  }
  if (bookRowCount() == 0) {
    const char* message = tr(STR_LIBRARY_NO_RESULTS);
    if (filterFailed) {
      message = tr(STR_LIBRARY_SEARCH_UNAVAILABLE);
    } else if (query.empty()) {
      message = tr(STR_LIBRARY_EMPTY);
    }
    screen.centeredText(message);
    return;
  }
  buildRows(screen);
}

// "12/69 books" at the bottom right: which book is selected, out of how many.
//
// NOT a page count. How many rows fit varies with the view (author headings
// consume band height), so a page total grows and shrinks as you scroll. The
// book position is stable by construction, and it answers the question the
// reader actually has: how far in am I, and how much is left.
void LibraryListActivity::buildDeckChrome(UiScreen& screen) {
  constexpr int kX = 16;
  const int W = renderer.getScreenWidth();
  const int H = renderer.getScreenHeight();
  deck::drawSmallHeader(renderer, headerTitle());
  // Big tab: "LIBRARY" in the display face on black, slanted right edge, then a bar.
  const int tabY = 54, tabH = 70;
  const int big = deck::displayFont(31);
  const std::string title = deck::upper(headerTitle());
  const int tw = renderer.getTextWidth(big, title.c_str());
  const char* kana = deck::kanaFor(title);
  const int kw = kana ? renderer.getTextWidth(deck::kanaFont(), kana) + 8 : 0;
  const int tabW = 14 + tw + kw + 44;
  const int xs[] = {kX, kX + tabW, kX + tabW - 30, kX};
  const int ys[] = {tabY, tabY, tabY + tabH, tabY + tabH};
  renderer.fillPolygon(xs, ys, 4, true);
  const int cap = 31 * 150 * 70 / 7200;
  const int capTop = tabY + (tabH - cap) / 2 + 4;
  renderer.drawText(big, kX + 14, capTop - deck::displayCapOffset(renderer, 31), title.c_str(), false);
  if (kana) renderer.drawText(deck::kanaFont(), kX + 14 + tw + 8, capTop, kana, false);
  const int barX = kX + tabW - 26;
  const int bx[] = {barX + 16, W - kX, W - kX, barX};
  const int by[] = {tabY, tabY, tabY + 16, tabY + 16};
  renderer.fillPolygon(bx, by, 4, true);

  // List box: 3 px frame from y 280 to above the key bar; a black strip of sort tabs on top.
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int boxTop = 280, boxBottom = H - metrics.buttonHintsHeight;
  renderer.drawRect(kX, boxTop, W - 2 * kX, boxBottom - boxTop, 3, true);
  const int stripH = renderer.getLineHeight(SMALL_FONT_ID) + 16;
  renderer.fillRect(kX, boxTop, W - 2 * kX, stripH, true);
  // Rows queue their missing covers again on every build.
  {
    std::lock_guard<std::mutex> lock(coverMutex);
    deckCoverQueue.clear();
  }
  if (authorOpen()) {
    // AUTHOR tab (Back returns to the authors list), then the name and count.
    const int th = renderer.getLineHeight(SMALL_FONT_ID) + 4;
    const int ty = boxTop + (stripH - th) / 2;
    const std::string label = deck::upper(tabLabel(AUTHOR_TAB));
    const int w = deck::trackedWidth(renderer, SMALL_FONT_ID, label.c_str(), 2, true) + 28;
    deck::fillSlant(renderer, kX + 12, ty, w, th, false);
    deck::drawTracked(renderer, SMALL_FONT_ID, kX + 26, ty + 2, label.c_str(), 2, true, true);
    const std::string& author = openAuthorName;
    const std::string count = std::to_string(openCount);
    const int cw = deck::trackedWidth(renderer, SMALL_FONT_ID, count.c_str(), 2, true);
    const int nx = kX + 12 + w + 10;
    const int nmax = W - kX - 12 - cw - 12 - nx;
    const std::string name =
        renderer.truncatedText(SMALL_FONT_ID, deck::upper(author).c_str(), nmax, EpdFontFamily::BOLD);
    deck::drawTracked(renderer, SMALL_FONT_ID, nx, ty + 2, name.c_str(), 2, false, true);
    deck::drawTracked(renderer, SMALL_FONT_ID, W - kX - 12 - cw, ty + 2, count.c_str(), 2, false, true);
  } else if (!degraded) {
    int tx = kX + 12;
    const int th = renderer.getLineHeight(SMALL_FONT_ID) + 4;
    const int ty = boxTop + (stripH - th) / 2;
    for (int i = 0; i < tabCount(); i++) {
      const std::string label = deck::upper(tabLabel(i));
      const int w = deck::trackedWidth(renderer, SMALL_FONT_ID, label.c_str(), 2, true) + 28;
      const bool active = i == activeTab();
      if (active) {
        deck::fillSlant(renderer, tx, ty, w, th, false);
      } else {
        deck::drawSlant(renderer, tx, ty, w, th, 2, false);
      }
      deck::drawTracked(renderer, SMALL_FONT_ID, tx + 14, ty + 2, label.c_str(), 2, active, true);
      if (active && tabsFocused()) renderer.fillRect(tx, ty + th + 2, w - 6, 2, false);
      tx += w + 8;
    }
  }
  // Rows go inside the frame, under the strip.
  screen.setContentMarginFromScreen(
      fui::Insets{static_cast<int16_t>(boxTop + stripH), 3, static_cast<int16_t>(H - boxBottom + 3), 3});
}

void LibraryListActivity::deckRowExtra(const int index, deck::Row& row) {
  int entry = index;
  if (groupsCollapsed) {
    // Author rows: book count, and the first book's cover.
    if (!isAuthorSort(sortOrder) || index < 0 || index >= groupCount) return;
    entry = groupStarts[index];
    const int end = index + 1 < groupCount ? groupStarts[index + 1] : bookRowCount();
    row.right = std::to_string(end - entry);
  }
  // Full path: the recents store it; the index rebuilds it from the record.
  std::string file;
  if (entry < pinnedCount()) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (entry >= static_cast<int>(books.size())) return;
    file = books[static_cast<size_t>(entry)].path;
  } else {
    if (!this->index.isOpen()) return;
    const uint16_t ordinal = this->index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !this->index.readRecord(ordinal, record) || !this->index.readPath(record, file)) return;
  }
  if (file.empty()) return;
  std::string thumb;
  if (deckCoverFor(file, thumb)) row.coverPath = thumb;
  if (groupsCollapsed) return;
  // Progress for books already opened (the recents), NEW for none.
  for (const auto& b : RECENT_BOOKS.getBooks()) {
    if (b.path != file) continue;
    const auto cached = deckProgress.find(file);
    int pct;
    if (cached != deckProgress.end()) {
      pct = cached->second;
    } else {
      pct = loadBookProgress(file);
      deckProgress[file] = pct;
    }
    if (pct >= 0) row.right = std::to_string(pct) + "%";
    return;
  }
}

namespace {
constexpr int kDeckCoverHeight = 74;
// The C3 render task runs the same decode (OPF parse + JPEG/PNG) for Home
// thumbnails in 8 KB; Xtensa frames are larger. Short-lived: only while covers
// are missing.
#if defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && CONFIG_FREERTOS_NUMBER_OF_CORES > 1
constexpr uint32_t kCoverWorkerStackBytes = 12288;
#else
constexpr uint32_t kCoverWorkerStackBytes = 8192;
#endif
// Dual-core boards run input and rendering on core 1; single-core has only 0.
constexpr BaseType_t kCoverWorkerCore = 0;
}  // namespace

// Cover thumb for a row (render task). Never decodes a cover here: a missing
// thumb is queued for the worker, and the row shows the hatch until it exists.
bool LibraryListActivity::deckCoverFor(const std::string& file, std::string& thumb) {
  std::lock_guard<std::mutex> lock(coverMutex);
  const auto cached = deckCovers.find(file);
  if (cached != deckCovers.end()) {
    thumb = cached->second;
    return !thumb.empty();
  }
  // Bounded: about one entry per row seen; a long scroll starts over.
  if (deckCovers.size() >= 24) deckCovers.clear();
  if (!FsHelpers::hasReflowableBookExtension(file) || Txt::isTxtOrMd(file)) {
    deckCovers[file] = "";
    return false;
  }
  if (file == deckCoverBusy) return false;  // half written
  const Epub epub(file, "/.crosspoint");
  std::string path = epub.getThumbBmpPath(kDeckCoverHeight);
  if (Storage.exists(path.c_str())) {
    thumb = path;
    deckCovers[file] = std::move(path);
    return true;
  }
  if (std::find(deckCoverQueue.begin(), deckCoverQueue.end(), file) == deckCoverQueue.end()) {
    deckCoverQueue.push_back(file);
  }
  startCoverWorkerLocked();
  return false;
}

// Caller holds coverMutex. The worker lives only while there is work.
void LibraryListActivity::startCoverWorkerLocked() {
  if (coverWorkerRunning || coverWorkerStop) return;
  coverWorkerRunning = true;
  TaskHandle_t handle = nullptr;
  // Idle priority: input and rendering always win the CPU over a decode.
  if (xTaskCreatePinnedToCore(&LibraryListActivity::coverWorkerTrampoline, "LibraryCovers", kCoverWorkerStackBytes,
                              this, tskIDLE_PRIORITY, &handle, kCoverWorkerCore) != pdPASS) {
    LOG_ERR("LIB", "cannot start cover worker");
    coverWorkerRunning = false;
  }
}

// Drops queued covers and waits for the one in progress (it writes the card).
// The worker stays stopped until resumeCoverWorker() (dialog closed) or onEnter.
void LibraryListActivity::stopCoverWorker() {
  std::unique_lock<std::mutex> lock(coverMutex);
  coverWorkerStop = true;
  deckCoverQueue.clear();
  coverWorkerIdle.wait(lock, [this] { return !coverWorkerRunning; });
}

// The Library is current again: rows drawn from now on may start the worker.
void LibraryListActivity::resumeCoverWorker() {
  std::lock_guard<std::mutex> lock(coverMutex);
  coverWorkerStop = false;
}

// Lock-free: the main loop asks every pass and must not wait behind a decode.
bool LibraryListActivity::coverWorkerBusy() { return coverWorkerRunning.load(); }

void LibraryListActivity::coverWorkerTrampoline(void* self) {
  static_cast<LibraryListActivity*>(self)->coverWorkerLoop();
  vTaskDelete(nullptr);
}

void LibraryListActivity::coverWorkerLoop() {
  while (true) {
    std::string file;
    {
      std::lock_guard<std::mutex> lock(coverMutex);
      if (coverWorkerStop || deckCoverQueue.empty()) {
        coverWorkerRunning = false;
        LOG_DBG("LIB", "cover worker done, stack headroom %u B",
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        // stopCoverWorker() may destroy this activity once it sees the flag:
        // nothing below touches members.
        coverWorkerIdle.notify_all();
        return;
      }
      file = deckCoverQueue.front();
      deckCoverQueue.erase(deckCoverQueue.begin());
      deckCoverBusy = file;
    }
    // Full CPU speed comes from backgroundWorkActive(): the power Lock has one
    // slot, which the render task that started this worker usually holds.
    std::string thumb;
    {
      Epub epub(file, "/.crosspoint");
      if (epub.generateThumbBmpFromSource(kDeckCoverHeight)) thumb = epub.getThumbBmpPath(kDeckCoverHeight);
    }
    bool pageDone;
    {
      std::lock_guard<std::mutex> lock(coverMutex);
      deckCovers[file] = std::move(thumb);
      deckCoverBusy.clear();
      pageDone = deckCoverQueue.empty() && !coverWorkerStop;
    }
    // One redraw per page of new covers. Immediate: the deferred flag belongs
    // to the main loop.
    if (pageDone) requestUpdate(true);
  }
}

void LibraryListActivity::drawPositionReadout() const {
  if (deck::listsActive()) return;  // Deck: labels only
  const int count = listCount();
  if (count <= 0) return;

  char buf[32];
  const char* positionFormat = groupsCollapsed ? tr(STR_LIBRARY_GROUP_POSITION) : tr(STR_LIBRARY_POSITION);
  snprintf(buf, sizeof(buf), positionFormat, selectedEntry() + 1, count);
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getTextWidth(SMALL_FONT_ID, buf);
  // Bottom-right of the viewable area, clear of the bezel and rounded corner.
  const Rect area = UITheme::getContentArea(renderer);
  const int right = std::max(renderer.getScreenWidth() - area.x - area.width, bottomCornerClearance());
  const int x = renderer.getScreenWidth() - right - width - SIDE_PADDING;
  const int y = area.y + area.height - metrics.buttonHintsHeight - renderer.getLineHeight(SMALL_FONT_ID);
  renderer.drawText(SMALL_FONT_ID, x, y, buf, true);
}

const char* LibraryListActivity::headerTitle() const {
  if (!headerSearchTitle.empty()) return headerSearchTitle.c_str();
  // Deck names the open author in its strip and keeps the LIBRARY tab.
  if (authorOpen() && !deck::listsActive()) return openAuthorName.c_str();
  return degraded ? tr(STR_LIBRARY_TITLE_UNSORTED) : tr(STR_LIBRARY);
}

void LibraryListActivity::drawHoldHelp() const {
  // Deck: labels only, no help text under the controls.
  if (mappedInput.hasTouch() || groupsCollapsed || deck::listsActive()) return;
  const char* help = nullptr;
  if (tabsFocused() && !degraded)
    help = tr(STR_LIBRARY_HOLD_SORT);
  else if (!tabsFocused() && isRecentSort(sortOrder) && listCount() > 0)
    help = tr(STR_LIBRARY_HOLD_OPTIONS);  // recent rows: hold opens the row menu
  else if (!tabsFocused() && deleteEligible() && listCount() > 0)
    help = tr(STR_HOLD_OPEN_TO_DELETE);
  else if (!tabsFocused() && groupable())
    help = tr(STR_LIBRARY_HOLD_GROUPS);
  if (!help) return;

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const Rect area = UITheme::getContentArea(renderer);
  const int left = std::max(area.x, bottomCornerClearance());
  const int y = area.y + area.height - metrics.buttonHintsHeight - lineHeight;
  GUI.drawHelpText(renderer,
                   Rect{left + SIDE_PADDING, y, renderer.getScreenWidth() / 2 - left - SIDE_PADDING, lineHeight}, help);
}

// OptionPopup is a self-contained modal: it owns the whole frame (hints
// included) whenever it is up, mirroring the FileBrowser pattern.
void LibraryListActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiTabListActivity::render(std::move(lock));
}

void LibraryListActivity::drawFooter() {
  drawPositionReadout();
  drawHoldHelp();

  const bool backGoesHome =
      tabsFocused() && query.empty() && !authorOpen() && (!groupsCollapsed || isAuthorSort(sortOrder));
  const char* backLabel = backGoesHome ? tr(STR_HOME) : tr(STR_BACK);
  const char* confirmLabel = groupsCollapsed ? tr(STR_SELECT) : tr(STR_OPEN);
  const bool canSearch = tabsFocused() && !degraded;
  const auto labels = mappedInput.mapLabels(backLabel, tabsFocused() ? tr(STR_TOGGLE) : confirmLabel,
                                            canSearch ? tr(STR_SEARCH) : tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
