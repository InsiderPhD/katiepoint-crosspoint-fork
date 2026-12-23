#pragma once

#include <Epub.h>

#include <memory>
#include <string>

#include "activities/Activity.h"
#include "util/BookSearch.h"
#include "util/ButtonNavigator.h"

struct Rect;

// Search Book: asks for a query on the keyboard, then searches the book's chapters
// one per loop() pass, starting with the chapter on screen and wrapping round, so
// the first matches listed are the ones after the reader's position. Back while
// searching stops and keeps what was found. The list's first row starts a new
// search; Confirm on a match returns a SearchJumpResult.
class EpubReaderSearchActivity final : public Activity {
 public:
  // query: the reader's last search, shown in the keyboard and updated by it, so
  // reopening Search picks up where it left off. The reader outlives this activity.
  EpubReaderSearchActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::shared_ptr<Epub> epub,
                           int currentSpineIndex, uint32_t currentVisibleOffset, std::string& query)
      : Activity("EpubReaderSearch", renderer, mappedInput),
        epub(std::move(epub)),
        startSpine(currentSpineIndex),
        startOffset(currentVisibleOffset),
        query(query) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool skipLoopDelay() override { return state == State::Searching; }
  bool preventAutoSleep() override { return state == State::Searching; }
  bool handlesDirectTouch() const override { return state == State::Results; }

 private:
  // 50 x 128B = 6.4KB of results, allocated once per visit: the list is the whole
  // point of the screen, and a fixed cap keeps it a single block that never grows.
  static constexpr size_t MAX_RESULTS = 50;
  static constexpr unsigned long PROGRESS_RENDER_MS = 2000;

  enum class State : uint8_t { Query, Searching, Results };

  std::shared_ptr<Epub> epub;
  const int startSpine;
  const uint32_t startOffset;
  std::string& query;

  std::unique_ptr<BookSearch::Searcher> searcher;
  std::unique_ptr<BookSearch::Hit[]> hits;
  size_t hitCount = 0;
  State state = State::Query;
  int nextSpine = 0;
  int chaptersScanned = 0;
  int readErrors = 0;
  unsigned long lastProgressRenderMs = 0;

  ButtonNavigator buttonNavigator;
  int selectedIndex = 0;  // row 0 is "New search", row i + 1 is hits[i]

  void openKeyboard();
  void beginSearch();
  void scanNextChapter();
  void finishSearch();
  void activateSelected();
  void cancel();

  int rowCount() const { return static_cast<int>(hitCount) + 1; }
  int getPageItems() const;
  Rect listAreaRect() const;
  int listTopY() const;

  void renderSearching();
  void renderResults();
  void drawSnippet(int x, int y, int maxWidth, const BookSearch::Hit& hit, bool black) const;
};
