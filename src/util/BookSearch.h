#pragma once

#include <cstddef>
#include <cstdint>

#include "clippings/BodyTextScanner.h"

class Epub;

// Full-text search over a book's chapters, one spine item at a time, straight
// from the EPUB's XHTML: no section cache needed, so a chapter that was never
// laid out is searched the same as the one on screen.
//
// Matching collapses whitespace runs to one space, drops soft hyphens and
// zero-width characters, folds ASCII and Latin-1 letters to lower case, and
// reads curly quotes as straight ones (the keyboard only types straight ones).
//
// A hit is anchored by its chapter visible-text offset: Unicode codepoints of
// body text outside head/style/script/title/rp, the unit the section cache's
// page-start LUT is keyed by (Section::getPageForVisibleTextOffset), so it maps
// to a page under whatever layout the reader has when it jumps.
//
// Reading a chapter inflates it: the caller must hold an InflateScratchLease
// (or have 32KB contiguous free) and must not render while scanChapter runs.
namespace BookSearch {

// The keyboard caps the query here; normalisation only shrinks it.
constexpr size_t MAX_QUERY_BYTES = 64;
constexpr size_t SNIPPET_BYTES = 112;
constexpr size_t CONTEXT_BEFORE_BYTES = 36;
constexpr size_t CONTEXT_AFTER_BYTES = 56;

struct Hit {
  uint32_t visibleOffset = 0;  // match start, chapter visible codepoints
  uint32_t chapterChars = 0;   // the chapter's visible codepoints, for a book percentage
  uint16_t spineIndex = 0;
  uint8_t matchStart = 0;  // the match's bytes within snippet
  uint8_t matchLen = 0;
  uint8_t tailWanted = 0;            // context bytes still to append after the match (scan-time only)
  char snippet[SNIPPET_BYTES] = {};  // NUL-terminated UTF-8, whitespace collapsed
};

enum class Result : uint8_t { Ok, Error };

// The compiled query plus the scan state: ~0.9KB, so the caller heap-allocates
// one per search (makeUniqueNoThrow) rather than putting it on a task stack.
class Searcher final : public BodyText::Scanner {
 public:
  // False when the query normalises to nothing (only spaces) or is too long.
  bool setQuery(const char* query);

  // Appends this chapter's hits to out[count..capacity), in reading order, and
  // stops reading the chapter once capacity is reached. chapterChars is filled
  // in on every hit once the chapter is done (or with the count so far when the
  // scan stopped early).
  Result scanChapter(const Epub& epub, int spineIndex, Hit* out, size_t capacity, size_t& count);

  size_t write(const uint8_t* buffer, size_t size) override;
  using BodyText::Scanner::write;

 protected:
  void onText(uint32_t cp, bool visible) override;

 private:
  static constexpr size_t DISPLAY_RING = 128;  // power of two: indices are masked

  void feedMatch(uint8_t b, uint32_t visibleStart, uint32_t displayStart);
  void appendDisplay(const uint8_t* bytes, size_t n);
  void recordHit(uint32_t visibleStart, uint32_t displayStart);
  bool tailsPending() const;

  uint8_t pattern[MAX_QUERY_BYTES] = {};
  uint8_t failure[MAX_QUERY_BYTES] = {};
  size_t m = 0;

  // Per-chapter state, reset by scanChapter.
  uint32_t visibleStartRing[MAX_QUERY_BYTES] = {};  // visible offset of each matched byte's codepoint
  uint32_t displayStartRing[MAX_QUERY_BYTES] = {};  // display position of the same
  uint8_t displayRing[DISPLAY_RING] = {};           // the last DISPLAY_RING bytes of display text
  uint32_t displayPos = 0;                          // display bytes produced so far
  uint32_t visiblePos = 0;                          // visible codepoints seen so far
  size_t normPos = 0;
  size_t q = 0;
  bool lastWasSpace = true;  // drops leading whitespace and collapses runs

  Hit* hits = nullptr;
  size_t hitCapacity = 0;
  size_t* hitCount = nullptr;
  size_t chapterFirstHit = 0;
  uint16_t spine = 0;
};

}  // namespace BookSearch
