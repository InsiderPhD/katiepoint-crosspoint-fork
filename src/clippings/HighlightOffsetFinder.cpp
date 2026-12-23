#include "HighlightOffsetFinder.h"

#include <Logging.h>
#include <Memory.h>
#include <Print.h>

#include <cstdlib>
#include <cstring>

#include "BodyTextScanner.h"

namespace HighlightOffsetFinder {
namespace {

// Characters the reader's clip text can't be trusted to preserve verbatim
// (collapsed/inserted whitespace, soft and inserted hyphens). Skipped on both
// sides of the match; they still count toward the UTF-16 offsets.
bool isIgnored(const uint32_t cp) {
  switch (cp) {
    case ' ':
    case '\t':
    case '\n':
    case '\r':
    case '\f':
    case '-':
    case 0x00A0:  // nbsp
    case 0x00AD:  // soft hyphen
    case 0x2010:  // hyphen
    case 0x2011:  // non-breaking hyphen
    case 0x202F:  // narrow nbsp
    case 0x205F:
    case 0x3000:
    case 0xFEFF:
      return true;
    default:
      return cp >= 0x2000 && cp <= 0x200B;  // en/em/thin/hair spaces, ZWSP
  }
}

uint32_t foldCase(const uint32_t cp) { return (cp >= 'A' && cp <= 'Z') ? cp + ('a' - 'A') : cp; }

using BodyText::encodeUtf8;
using BodyText::Utf8Decoder;

// Tracks the offset (in the requested unit) of <body> text content and runs KMP over the
// normalised (ignored chars dropped, ASCII folded) UTF-8 stream.
class OffsetMatcher final : public BodyText::Scanner {
 public:
  OffsetMatcher(const uint8_t* pattern, const uint16_t* failure, uint32_t* startRing, const size_t patternLen,
                const size_t expectedRawByte, const Unit unit)
      : pattern(pattern),
        failure(failure),
        startRing(startRing),
        m(patternLen),
        expectedRawByte(expectedRawByte),
        unit(unit) {}

  bool found() const { return hasMatch; }
  uint32_t start() const { return bestStart; }
  uint32_t end() const { return bestEnd; }

 protected:
  void onText(uint32_t cp, const bool visible) override {
    if (unit == Unit::Codepoint && !visible) return;
    const uint32_t cpStart = textPos;
    textPos += (unit == Unit::Utf16 && cp >= 0x10000) ? 2 : 1;
    if (isIgnored(cp)) return;
    cp = foldCase(cp);
    uint8_t bytes[4];
    const size_t n = encodeUtf8(cp, bytes);
    for (size_t i = 0; i < n; ++i) feedKmp(bytes[i], cpStart);
  }

 private:
  void feedKmp(const uint8_t b, const uint32_t cpStart) {
    startRing[normPos % m] = cpStart;
    ++normPos;
    while (q > 0 && pattern[q] != b) q = failure[q - 1];
    if (pattern[q] == b) ++q;
    if (q < m) return;

    // Full match ending on this byte. textPos is already past its code point.
    const uint32_t matchStart = startRing[(normPos - m) % m];
    const size_t rawByte = rawBytesSeen();
    const size_t distance = rawByte > expectedRawByte ? rawByte - expectedRawByte : expectedRawByte - rawByte;
    if (!hasMatch || distance < bestDistance) {
      hasMatch = true;
      bestDistance = distance;
      bestStart = matchStart;
      bestEnd = textPos;
    }
    q = failure[q - 1];
  }

  const uint8_t* pattern;
  const uint16_t* failure;
  uint32_t* startRing;
  const size_t m;
  const size_t expectedRawByte;
  const Unit unit;

  uint32_t textPos = 0;  // offset of the next body text character, in `unit`s
  size_t normPos = 0;
  size_t q = 0;

  bool hasMatch = false;
  size_t bestDistance = 0;
  uint32_t bestStart = 0;
  uint32_t bestEnd = 0;
};

// Maps a BookFusion anchor (UTF-16 units into the body text, end exclusive) onto
// CrossPoint's visible-codepoint offsets by counting both units over one pass.
// An offset that lands inside collapsed whitespace or hidden text snaps to the
// next visible code point, which is what an exclusive end wants and harmless
// for a start: the reader places words by their midpoints.
class OffsetConverter final : public BodyText::Scanner {
 public:
  OffsetConverter(const uint32_t utf16Start, const uint32_t utf16End) : utf16Start(utf16Start), utf16End(utf16End) {}

  // Call once the whole chapter has been fed: an end at the very end of the
  // body text is only reached here.
  void finish() {
    if (!haveStart && utf16Pos >= utf16Start) {
      cpStart = visiblePos;
      haveStart = true;
    }
    if (!haveEnd && utf16Pos >= utf16End) {
      cpEnd = visiblePos;
      haveEnd = true;
    }
  }

  bool found() const { return haveStart && haveEnd && cpEnd > cpStart; }
  uint32_t start() const { return cpStart; }
  uint32_t end() const { return cpEnd; }

 protected:
  void onText(const uint32_t cp, const bool visible) override {
    if (!haveStart && utf16Pos >= utf16Start) {
      cpStart = visiblePos;
      haveStart = true;
    }
    if (!haveEnd && utf16Pos >= utf16End) {
      cpEnd = visiblePos;
      haveEnd = true;
      stop();
      return;
    }
    utf16Pos += cp >= 0x10000 ? 2 : 1;
    if (visible) ++visiblePos;
  }

 private:
  const uint32_t utf16Start;
  const uint32_t utf16End;
  uint32_t utf16Pos = 0;
  uint32_t visiblePos = 0;
  bool haveStart = false;
  bool haveEnd = false;
  uint32_t cpStart = 0;
  uint32_t cpEnd = 0;
};

}  // namespace

Result find(const Epub& epub, const int spineIndex, const std::string& clipText, const float expectedFraction,
            uint32_t& outStart, uint32_t& outEnd, const Unit unit) {
  const std::string href = epub.getSpineItem(spineIndex).href;
  if (href.empty()) {
    LOG_ERR("HLO", "No spine item %d", spineIndex);
    return Result::Error;
  }

  // Normalised pattern is never longer than the clip text (ignored chars only
  // shrink it; case folding keeps byte length). Clip text is capped at
  // CLIPPING_TEXT_MAX (512), so these three buffers total <= ~3.5KB. Heap, not
  // stack: well past the 256-byte local budget. Freed on return.
  const size_t cap = clipText.size();
  if (cap == 0) return Result::NotFound;
  auto pattern = makeUniqueNoThrow<uint8_t[]>(cap);
  auto failure = makeUniqueNoThrow<uint16_t[]>(cap);
  auto startRing = makeUniqueNoThrow<uint32_t[]>(cap);
  if (!pattern || !failure || !startRing) {
    LOG_ERR("HLO", "Pattern alloc failed (%u bytes)", static_cast<unsigned>(cap * 7));
    return Result::Error;
  }

  size_t m = 0;
  Utf8Decoder decoder;
  for (const char ch : clipText) {
    uint32_t cp;
    if (!decoder.feed(static_cast<uint8_t>(ch), cp) || isIgnored(cp)) continue;
    uint8_t bytes[4];
    const size_t n = encodeUtf8(foldCase(cp), bytes);
    if (m + n > cap) break;  // U+FFFD re-encoding of a bad byte can grow it
    memcpy(pattern.get() + m, bytes, n);
    m += n;
  }
  if (m == 0) return Result::NotFound;

  failure[0] = 0;
  for (size_t i = 1, k = 0; i < m; ++i) {
    while (k > 0 && pattern[i] != pattern[k]) k = failure[k - 1];
    if (pattern[i] == pattern[k]) ++k;
    failure[i] = static_cast<uint16_t>(k);
  }

  size_t itemSize = 0;
  epub.getItemSize(href, &itemSize);
  float fraction = expectedFraction < 0.0f ? 0.0f : (expectedFraction > 1.0f ? 1.0f : expectedFraction);
  const auto expectedRawByte = static_cast<size_t>(fraction * static_cast<float>(itemSize));

  OffsetMatcher matcher(pattern.get(), failure.get(), startRing.get(), m, expectedRawByte, unit);
  if (!epub.readItemContentsToStream(href, matcher, 1024)) {
    LOG_ERR("HLO", "Failed to read %s", href.c_str());
    return Result::Error;
  }
  if (!matcher.found()) {
    LOG_INF("HLO", "Clip text not found in spine %d (%u pattern bytes)", spineIndex, static_cast<unsigned>(m));
    return Result::NotFound;
  }
  outStart = matcher.start();
  outEnd = matcher.end();
  LOG_DBG("HLO", "Spine %d: offsets %lu-%lu", spineIndex, static_cast<unsigned long>(outStart),
          static_cast<unsigned long>(outEnd));
  return Result::Found;
}

Result convertUtf16ToCodepoint(const Epub& epub, const int spineIndex, const uint32_t utf16Start,
                               const uint32_t utf16End, uint32_t& outStart, uint32_t& outEnd) {
  if (utf16End <= utf16Start) return Result::NotFound;
  const std::string href = epub.getSpineItem(spineIndex).href;
  if (href.empty()) {
    LOG_ERR("HLO", "No spine item %d", spineIndex);
    return Result::Error;
  }
  OffsetConverter converter(utf16Start, utf16End);
  if (!epub.readItemContentsToStream(href, converter, 1024)) {
    LOG_ERR("HLO", "Failed to read %s", href.c_str());
    return Result::Error;
  }
  converter.finish();
  if (!converter.found()) {
    LOG_INF("HLO", "UTF-16 range %lu-%lu is past the body text of spine %d", static_cast<unsigned long>(utf16Start),
            static_cast<unsigned long>(utf16End), spineIndex);
    return Result::NotFound;
  }
  outStart = converter.start();
  outEnd = converter.end();
  LOG_DBG("HLO", "Spine %d: UTF-16 %lu-%lu -> codepoints %lu-%lu", spineIndex, static_cast<unsigned long>(utf16Start),
          static_cast<unsigned long>(utf16End), static_cast<unsigned long>(outStart),
          static_cast<unsigned long>(outEnd));
  return Result::Found;
}

}  // namespace HighlightOffsetFinder
