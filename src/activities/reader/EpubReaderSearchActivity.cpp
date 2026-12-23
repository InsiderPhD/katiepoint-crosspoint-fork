#include "EpubReaderSearchActivity.h"

#include <GfxRenderer.h>
#include <HalPowerManager.h>
#include <I18n.h>
#include <InflateReader.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TouchListNav.h"

namespace {
constexpr int ROW_HEIGHT = 56;
constexpr int LIST_START_Y = 60;
constexpr int SIDE_MARGIN = 20;
// The keyboard's limit, in characters; BookSearch keeps at most MAX_QUERY_BYTES of it.
constexpr size_t MAX_QUERY_CHARS = 40;
constexpr char ELLIPSIS[] = "\xE2\x80\xA6";

bool isContinuation(const char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }
}  // namespace

void EpubReaderSearchActivity::onEnter() {
  Activity::onEnter();
  if (!epub || epub->getSpineItemsCount() <= 0) {
    cancel();
    return;
  }
  openKeyboard();
}

void EpubReaderSearchActivity::onExit() {
  searcher.reset();
  hits.reset();
  Activity::onExit();
}

void EpubReaderSearchActivity::cancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

void EpubReaderSearchActivity::openKeyboard() {
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_SEARCH_BOOK), query,
                                                           MAX_QUERY_CHARS, InputType::Text);
  if (!keyboard) {
    LOG_ERR("SRCH", "OOM: search keyboard");
    if (state == State::Query) cancel();
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    const auto* kb = result.isCancelled ? nullptr : std::get_if<KeyboardResult>(&result.data);
    if (kb) {
      query = kb->text;
      beginSearch();
      return;
    }
    // Backing out of the first query leaves Search; backing out of a new one
    // returns to the previous results.
    if (state == State::Query) {
      cancel();
    } else {
      requestUpdate();
    }
  });
}

void EpubReaderSearchActivity::beginSearch() {
  if (!searcher) {
    // ~0.9KB of pattern tables and context rings: too big for the loop task's stack.
    searcher = makeUniqueNoThrow<BookSearch::Searcher>();
    hits = makeUniqueNoThrow<BookSearch::Hit[]>(MAX_RESULTS);
    if (!searcher || !hits) {
      LOG_ERR("SRCH", "OOM: search buffers (%u bytes)",
              static_cast<unsigned>(sizeof(BookSearch::Searcher) + MAX_RESULTS * sizeof(BookSearch::Hit)));
      searcher.reset();
      hits.reset();
      cancel();
      return;
    }
  }
  if (!searcher->setQuery(query.c_str())) {
    // Only spaces: nothing to look for.
    if (state == State::Query) {
      cancel();
    } else {
      requestUpdate();
    }
    return;
  }

  hitCount = 0;
  selectedIndex = 0;
  chaptersScanned = 0;
  readErrors = 0;
  nextSpine = std::clamp(startSpine, 0, epub->getSpineItemsCount() - 1);
  state = State::Searching;
  lastProgressRenderMs = millis();
  LOG_INF("SRCH", "Searching %d chapters from spine %d", epub->getSpineItemsCount(), nextSpine);
  requestUpdate();
}

void EpubReaderSearchActivity::scanNextChapter() {
  const unsigned long startMs = millis();
  BookSearch::Result result;
  {
    // The inflate window is leased from the framebuffer, so nothing may render
    // until the lease ends: hold the render lock across it. The next render
    // repaints the whole screen.
    RenderLock lock(*this);
    InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
    HalPowerManager::Lock powerLock;
    result = searcher->scanChapter(*epub, nextSpine, hits.get(), MAX_RESULTS, hitCount);
  }
  if (result != BookSearch::Result::Ok) ++readErrors;
  LOG_DBG("SRCH", "Spine %d scanned in %lu ms, %u hits so far", nextSpine, millis() - startMs,
          static_cast<unsigned>(hitCount));

  ++chaptersScanned;
  nextSpine = (nextSpine + 1) % epub->getSpineItemsCount();
  if (chaptersScanned >= epub->getSpineItemsCount() || hitCount >= MAX_RESULTS) {
    finishSearch();
    return;
  }
  if (millis() - lastProgressRenderMs >= PROGRESS_RENDER_MS) {
    lastProgressRenderMs = millis();
    requestUpdate();
  }
}

void EpubReaderSearchActivity::finishSearch() {
  LOG_INF("SRCH", "Search done: %u hits in %d chapters (%d read errors)", static_cast<unsigned>(hitCount),
          chaptersScanned, readErrors);
  state = State::Results;
  // Start on the first match at or after the page the reader was on: the scan
  // began with that chapter, so only its earlier matches come before it.
  selectedIndex = hitCount > 0 ? 1 : 0;
  for (size_t i = 0; i < hitCount; ++i) {
    if (hits[i].spineIndex != startSpine || hits[i].visibleOffset >= startOffset) {
      selectedIndex = static_cast<int>(i) + 1;
      break;
    }
  }
  requestUpdate();
}

void EpubReaderSearchActivity::activateSelected() {
  if (selectedIndex == 0) {
    openKeyboard();
    return;
  }
  const BookSearch::Hit& hit = hits[selectedIndex - 1];
  setResult(SearchJumpResult{hit.spineIndex, hit.visibleOffset});
  finish();
}

Rect EpubReaderSearchActivity::listAreaRect() const {
  const int startY = listTopY();
  return Rect{0, startY, renderer.getScreenWidth(), renderer.getScreenHeight() - startY - ROW_HEIGHT};
}

int EpubReaderSearchActivity::getPageItems() const {
  return std::max(1, GUI.contentHeightWithoutIndicator(listAreaRect()) / ROW_HEIGHT);
}

// Top edge of the first row band, shared by render() and the tap hit-testing.
int EpubReaderSearchActivity::listTopY() const {
  const bool isPortraitInverted = renderer.getOrientation() == GfxRenderer::Orientation::PortraitInverted;
  return LIST_START_Y + (isPortraitInverted ? 50 : 0);
}

void EpubReaderSearchActivity::loop() {
  if (state == State::Searching) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      finishSearch();  // keep what was found so far
      return;
    }
    scanNextChapter();
    return;
  }
  if (state != State::Results) return;

  const int pageItems = getPageItems();
  const int total = rowCount();

#if FREEINK_CAP_TOUCH
  // Full Touch: first tap on a row selects it, a second tap opens it.
  if (CrossPointSettings::FULL_TOUCH_UI) {
    int lx, ly;
    const TouchListNav::Contact contact = TouchListNav::touchContact(mappedInput, lx, ly);
    if (contact != TouchListNav::Contact::None) {
      const int top = listTopY();
      const int row = (ly - top) / ROW_HEIGHT;
      if (ly >= top && row >= 0 && row < pageItems) {
        const int itemIndex = selectedIndex / pageItems * pageItems + row;
        if (itemIndex < total) {
          const bool activate = TouchListNav::tapActivates(mappedInput, contact, itemIndex, selectedIndex);
          const bool moved = itemIndex != selectedIndex;
          selectedIndex = itemIndex;
          if (activate) {
            activateSelected();
          } else if (moved) {
            requestUpdate();
          }
          return;
        }
      }
    }
  }
#endif

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelected();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    cancel();
    return;
  }

  buttonNavigator.onNextRelease([this, total] {
    selectedIndex = ButtonNavigator::nextIndex(selectedIndex, total);
    requestUpdate();
  });
  buttonNavigator.onPreviousRelease([this, total] {
    selectedIndex = ButtonNavigator::previousIndex(selectedIndex, total);
    requestUpdate();
  });
  if (TouchListNav::pageSwipe(mappedInput, total, pageItems, selectedIndex)) {
    requestUpdate();
    return;
  }
  buttonNavigator.onNextContinuous([this, total, pageItems] {
    selectedIndex = ButtonNavigator::nextPageIndex(selectedIndex, total, pageItems);
    requestUpdate();
  });
  buttonNavigator.onPreviousContinuous([this, total, pageItems] {
    selectedIndex = ButtonNavigator::previousPageIndex(selectedIndex, total, pageItems);
    requestUpdate();
  });
}

void EpubReaderSearchActivity::render(RenderLock&&) {
  renderer.clearScreen();
  if (state == State::Searching) {
    renderSearching();
  } else if (state == State::Results) {
    renderResults();
  } else {
    return;  // the keyboard is about to cover this screen
  }
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}

void EpubReaderSearchActivity::renderSearching() {
  const int total = std::max(1, epub->getSpineItemsCount());
  const Rect popup = GUI.drawPopup(renderer, tr(STR_SEARCHING_BOOK));
  const int percent = chaptersScanned * 100 / total;
  if (percent > 0) GUI.fillPopupProgress(renderer, popup, percent);
  const auto labels = mappedInput.mapLabels(tr(STR_SEARCH_STOP), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

// One line: leading context, the match in bold, trailing context. The match is
// kept on screen: the leading context loses characters from its start first.
void EpubReaderSearchActivity::drawSnippet(int x, const int y, const int maxWidth, const BookSearch::Hit& hit,
                                           const bool black) const {
  // One copy, split in place by moving a NUL along it (3 separate copies would
  // be 336 bytes of render-task stack).
  char buf[BookSearch::SNIPPET_BYTES];
  memcpy(buf, hit.snippet, sizeof(buf));
  buf[sizeof(buf) - 1] = '\0';
  const size_t len = strlen(buf);
  const size_t matchStart = std::min<size_t>(hit.matchStart, len);
  const size_t matchEnd = std::min<size_t>(matchStart + hit.matchLen, len);
  const int right = x + maxWidth;

  // Match first, to know what is left for the context.
  const char savedAfterMatch = buf[matchEnd];
  buf[matchEnd] = '\0';
  const char* match = buf + matchStart;
  const int matchWidth = renderer.getTextWidth(UI_10_FONT_ID, match, EpdFontFamily::BOLD);
  buf[matchEnd] = savedAfterMatch;

  // Leading context: at most 2/5 of the room the match leaves.
  const char savedMatchStart = buf[matchStart];
  buf[matchStart] = '\0';
  const char* pre = buf;
  while (*pre == ' ') ++pre;
  const int preBudget = std::max(0, (maxWidth - matchWidth) * 2 / 5);
  int preWidth = renderer.getTextWidth(UI_10_FONT_ID, pre);
  bool trimmed = false;
  if (preWidth > preBudget) {
    const int ellipsisWidth = renderer.getTextWidth(UI_10_FONT_ID, ELLIPSIS);
    trimmed = true;
    while (*pre != '\0' && ellipsisWidth + preWidth > preBudget) {
      ++pre;
      while (isContinuation(*pre)) ++pre;
      preWidth = renderer.getTextWidth(UI_10_FONT_ID, pre);
    }
    if (*pre == '\0') {
      trimmed = false;
      preWidth = 0;
    }
  }
  if (trimmed) {
    renderer.drawText(UI_10_FONT_ID, x, y, ELLIPSIS, black);
    x += renderer.getTextWidth(UI_10_FONT_ID, ELLIPSIS);
  }
  if (*pre != '\0') {
    renderer.drawText(UI_10_FONT_ID, x, y, pre, black);
    x += preWidth;
  }
  buf[matchStart] = savedMatchStart;

  // The match, truncated only if it alone is wider than the row.
  buf[matchEnd] = '\0';
  if (x + matchWidth > right) {
    const std::string fitted =
        renderer.truncatedText(UI_10_FONT_ID, match, std::max(0, right - x), EpdFontFamily::BOLD);
    renderer.drawText(UI_10_FONT_ID, x, y, fitted.c_str(), black, EpdFontFamily::BOLD);
    return;
  }
  renderer.drawText(UI_10_FONT_ID, x, y, match, black, EpdFontFamily::BOLD);
  x += matchWidth;
  buf[matchEnd] = savedAfterMatch;

  // Trailing context in what is left.
  const char* post = buf + matchEnd;
  if (*post != '\0' && x < right) {
    const std::string fitted = renderer.truncatedText(UI_10_FONT_ID, post, right - x);
    renderer.drawText(UI_10_FONT_ID, x, y, fitted.c_str(), black);
  }
}

void EpubReaderSearchActivity::renderResults() {
  const auto pageWidth = renderer.getScreenWidth();
  const auto orientation = renderer.getOrientation();
  const bool isLandscapeCw = orientation == GfxRenderer::Orientation::LandscapeClockwise;
  const bool isLandscapeCcw = orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const bool isPortraitInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterWidth = (isLandscapeCw || isLandscapeCcw) ? 30 : 0;
  const int contentX = isLandscapeCw ? hintGutterWidth : 0;
  const int contentWidth = pageWidth - hintGutterWidth;
  const int contentY = isPortraitInverted ? 50 : 0;

  // One buffer for every formatted line, used in turn: the render task's stack is small.
  char text[128];

  // Title: the query, in quotes; under it, how many matches.
  snprintf(text, sizeof(text), "\xE2\x80\x9C%s\xE2\x80\x9D", query.c_str());
  const std::string title =
      renderer.truncatedText(UI_12_FONT_ID, text, contentWidth - SIDE_MARGIN * 2, EpdFontFamily::BOLD);
  const int titleX =
      contentX + (contentWidth - renderer.getTextWidth(UI_12_FONT_ID, title.c_str(), EpdFontFamily::BOLD)) / 2;
  renderer.drawText(UI_12_FONT_ID, titleX, 10 + contentY, title.c_str(), true, EpdFontFamily::BOLD);

  if (hitCount > 0) {
    snprintf(text, sizeof(text),
             hitCount >= MAX_RESULTS ? tr(STR_SEARCH_RESULTS_CAPPED_FORMAT) : tr(STR_SEARCH_RESULTS_FORMAT),
             static_cast<int>(hitCount));
    const int summaryX = contentX + (contentWidth - renderer.getTextWidth(SMALL_FONT_ID, text)) / 2;
    renderer.drawText(SMALL_FONT_ID, summaryX, 38 + contentY, text);
  }

  const int pageItems = getPageItems();
  const int total = rowCount();
  const int pageStart = selectedIndex / pageItems * pageItems;
  const int marginLeft = contentX + SIDE_MARGIN;
  const int textWidth = contentWidth - SIDE_MARGIN * 2;

  for (int i = 0; i < pageItems; ++i) {
    const int index = pageStart + i;
    if (index >= total) break;
    const int rowY = listTopY() + i * ROW_HEIGHT;
    const bool selected = index == selectedIndex;
    if (selected) renderer.fillRect(contentX, rowY, contentWidth - 1, ROW_HEIGHT, true);

    if (index == 0) {
      const int y = rowY + (ROW_HEIGHT - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
      renderer.drawText(UI_10_FONT_ID, marginLeft, y, tr(STR_SEARCH_NEW), !selected, EpdFontFamily::BOLD);
      continue;
    }

    const BookSearch::Hit& hit = hits[index - 1];
    drawSnippet(marginLeft, rowY + 5, textWidth, hit, !selected);

    // Where it is: the chapter, and how far through the book.
    const int tocIndex = epub->getTocIndexForSpineIndex(hit.spineIndex);
    const std::string chapter = tocIndex >= 0 ? epub->getTocItem(tocIndex).title : std::string();
    const float chapterFraction =
        hit.chapterChars > 0 ? static_cast<float>(hit.visibleOffset) / static_cast<float>(hit.chapterChars) : 0.0f;
    const int percent =
        static_cast<int>(std::lround(epub->calculateProgress(hit.spineIndex, chapterFraction) * 100.0f));
    snprintf(text, sizeof(text), tr(STR_SEARCH_LOCATION_FORMAT),
             chapter.empty() ? tr(STR_UNKNOWN_CHAPTER) : chapter.c_str(), percent);
    const std::string locationFitted = renderer.truncatedText(SMALL_FONT_ID, text, textWidth);
    renderer.drawText(SMALL_FONT_ID, marginLeft, rowY + 31, locationFitted.c_str(), !selected);
  }

  if (hitCount == 0) {
    snprintf(text, sizeof(text), tr(STR_SEARCH_NO_MATCHES), query.c_str());
    const std::string fitted = renderer.truncatedText(UI_10_FONT_ID, text, textWidth);
    renderer.drawCenteredText(UI_10_FONT_ID, listTopY() + ROW_HEIGHT + 30, fitted.c_str());
  }

  GUI.drawPageIndicator(renderer, listAreaRect(), selectedIndex / pageItems + 1, (total + pageItems - 1) / pageItems);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), selectedIndex == 0 ? tr(STR_SEARCH) : tr(STR_OPEN),
                                            tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
