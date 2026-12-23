#include "BookSearch.h"

#include <Epub.h>
#include <Logging.h>

#include <cstring>

namespace BookSearch {
namespace {

bool isSpace(const uint32_t cp) {
  switch (cp) {
    case ' ':
    case '\t':
    case '\n':
    case '\r':
    case '\f':
    case 0x00A0:  // nbsp
    case 0x1680:
    case 0x2028:
    case 0x2029:
    case 0x202F:  // narrow nbsp
    case 0x205F:
    case 0x3000:
      return true;
    default:
      return cp >= 0x2000 && cp <= 0x200A;  // en/em/thin/hair spaces
  }
}

// Invisible characters a publisher (or a hyphenator) puts inside words.
bool isIgnorable(const uint32_t cp) {
  return cp == 0x00AD || (cp >= 0x200B && cp <= 0x200D) || cp == 0x2060 || cp == 0xFEFF;
}

uint32_t fold(const uint32_t cp) {
  if (cp >= 'A' && cp <= 'Z') return cp + ('a' - 'A');
  if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 0x20;  // Latin-1 capitals
  switch (cp) {
    case 0x2018:
    case 0x2019:
    case 0x201A:
    case 0x201B:
    case 0x2032:
      return '\'';
    case 0x201C:
    case 0x201D:
    case 0x201E:
    case 0x201F:
    case 0x2033:
      return '"';
    case 0x2010:  // hyphen
    case 0x2011:  // non-breaking hyphen
      return '-';
    default:
      return cp;
  }
}

}  // namespace

bool Searcher::setQuery(const char* query) {
  m = 0;
  if (!query) return false;
  BodyText::Utf8Decoder decoder;
  bool prevSpace = true;  // drop leading spaces
  for (const char* p = query; *p != '\0'; ++p) {
    uint32_t cp;
    if (!decoder.feed(static_cast<uint8_t>(*p), cp) || isIgnorable(cp)) continue;
    if (isSpace(cp)) {
      if (prevSpace) continue;
      prevSpace = true;
      cp = ' ';
    } else {
      prevSpace = false;
    }
    uint8_t bytes[4];
    const size_t n = BodyText::encodeUtf8(fold(cp), bytes);
    if (m + n > MAX_QUERY_BYTES) break;  // over-long: search for the start of it
    memcpy(pattern + m, bytes, n);
    m += n;
  }
  while (m > 0 && pattern[m - 1] == ' ') --m;
  if (m == 0) return false;

  failure[0] = 0;
  for (size_t i = 1, k = 0; i < m; ++i) {
    while (k > 0 && pattern[i] != pattern[k]) k = failure[k - 1];
    if (pattern[i] == pattern[k]) ++k;
    failure[i] = static_cast<uint8_t>(k);
  }
  return true;
}

Result Searcher::scanChapter(const Epub& epub, const int spineIndex, Hit* out, const size_t capacity, size_t& count) {
  if (m == 0 || count >= capacity) return Result::Ok;
  resetScanner();
  displayPos = 0;
  visiblePos = 0;
  normPos = 0;
  q = 0;
  lastWasSpace = true;
  hits = out;
  hitCapacity = capacity;
  hitCount = &count;
  chapterFirstHit = count;
  spine = static_cast<uint16_t>(spineIndex);

  const bool ok = epub.readSpineItemContentsToStream(spineIndex, *this, 1024, /*allowEarlyStop=*/true);
  for (size_t i = chapterFirstHit; i < count; ++i) {
    out[i].chapterChars = visiblePos;
    out[i].tailWanted = 0;
  }
  hits = nullptr;
  hitCount = nullptr;
  if (!ok) {
    LOG_ERR("BSR", "Failed to read spine item %d", spineIndex);
    return Result::Error;
  }
  return Result::Ok;
}

size_t Searcher::write(const uint8_t* buffer, const size_t size) {
  // A short write ends the read early (allowEarlyStop): past </body>, or full.
  if (stopped()) return 0;
  return BodyText::Scanner::write(buffer, size);
}

void Searcher::onText(uint32_t cp, const bool visible) {
  // Hidden text neither counts toward offsets nor matches, as in the page parser.
  if (!visible) return;
  const uint32_t visibleStart = visiblePos++;
  if (isIgnorable(cp)) return;

  const uint32_t displayStart = displayPos;
  if (isSpace(cp)) {
    if (lastWasSpace) return;
    lastWasSpace = true;
    const uint8_t space = ' ';
    appendDisplay(&space, 1);
    feedMatch(' ', visibleStart, displayStart);
  } else {
    lastWasSpace = false;
    uint8_t display[4];
    appendDisplay(display, BodyText::encodeUtf8(cp, display));
    uint8_t norm[4];
    const size_t n = BodyText::encodeUtf8(fold(cp), norm);
    for (size_t i = 0; i < n; ++i) feedMatch(norm[i], visibleStart, displayStart);
  }

  if (*hitCount >= hitCapacity && !tailsPending()) stop();
}

void Searcher::feedMatch(const uint8_t b, const uint32_t visibleStart, const uint32_t displayStart) {
  visibleStartRing[normPos % m] = visibleStart;
  displayStartRing[normPos % m] = displayStart;
  ++normPos;
  while (q > 0 && pattern[q] != b) q = failure[q - 1];
  if (pattern[q] == b) ++q;
  if (q < m) return;
  // A full match ends on this byte, which closes a code point (UTF-8 never matches mid-character).
  const size_t first = (normPos - m) % m;
  recordHit(visibleStartRing[first], displayStartRing[first]);
  q = 0;  // non-overlapping: "aa" in "aaaa" is two hits, not three
}

void Searcher::appendDisplay(const uint8_t* bytes, const size_t n) {
  for (size_t i = 0; i < n; ++i) displayRing[(displayPos + i) & (DISPLAY_RING - 1)] = bytes[i];
  displayPos += n;

  // Trailing context for this chapter's recent hits. Only hits within the last
  // CONTEXT_AFTER_BYTES of text can still be open, and a match is at least one
  // byte, so looking further back than that never finds one.
  size_t looked = 0;
  for (size_t i = *hitCount; i > chapterFirstHit && looked < CONTEXT_AFTER_BYTES; --i, ++looked) {
    Hit& hit = hits[i - 1];
    if (hit.tailWanted == 0) continue;
    const size_t len = strlen(hit.snippet);
    if (n > hit.tailWanted || len + n >= SNIPPET_BYTES) {
      hit.tailWanted = 0;
      continue;
    }
    memcpy(hit.snippet + len, bytes, n);
    hit.snippet[len + n] = '\0';
    hit.tailWanted = static_cast<uint8_t>(hit.tailWanted - n);
  }
}

void Searcher::recordHit(const uint32_t visibleStart, const uint32_t displayStart) {
  if (*hitCount >= hitCapacity) return;
  Hit& hit = hits[(*hitCount)++];
  hit = Hit{};
  hit.spineIndex = spine;
  hit.visibleOffset = visibleStart;

  // Leading context from the display ring, starting on a character boundary.
  const uint32_t oldest = displayPos > DISPLAY_RING ? displayPos - DISPLAY_RING : 0;
  uint32_t from = displayStart > CONTEXT_BEFORE_BYTES ? displayStart - CONTEXT_BEFORE_BYTES : 0;
  if (from < oldest) from = oldest;
  while (from < displayPos && (displayRing[from & (DISPLAY_RING - 1)] & 0xC0) == 0x80) ++from;

  size_t len = 0;
  uint32_t p = from;
  for (; p < displayPos && len < SNIPPET_BYTES - 1; ++p) hit.snippet[len++] = displayRing[p & (DISPLAY_RING - 1)];
  if (p < displayPos && (displayRing[p & (DISPLAY_RING - 1)] & 0xC0) == 0x80) {
    // Out of room mid-character: drop its leading bytes too.
    while (len > 0) {
      const auto c = static_cast<uint8_t>(hit.snippet[--len]);
      if ((c & 0xC0) != 0x80) break;
    }
  }
  hit.snippet[len] = '\0';

  const size_t matchStart = displayStart > from ? displayStart - from : 0;
  hit.matchStart = static_cast<uint8_t>(matchStart < len ? matchStart : len);
  hit.matchLen = static_cast<uint8_t>(len - hit.matchStart);
  hit.tailWanted = CONTEXT_AFTER_BYTES;
}

bool Searcher::tailsPending() const { return *hitCount > chapterFirstHit && hits[*hitCount - 1].tailWanted > 0; }

}  // namespace BookSearch
