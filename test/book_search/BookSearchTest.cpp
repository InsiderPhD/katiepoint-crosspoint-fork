// BookSearch must report the same chapter visible-text offsets the page parser
// records (see test/highlight_offset_finder), find matches across tags, entities,
// whitespace runs, soft hyphens and curly quotes, and cap its results.
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "BookSearch.h"
#include "Epub.h"

namespace {
int failures = 0;

// Same fixture as HighlightOffsetFinderTest, whose offsets were checked against Expat.
const std::string kChapter0 =
    "<?xml version=\"1.0\"?>\r\n<html><head><title>T</title><style>p{}</style></head>\r\n<body class=\"x\">\r\n"
    "<style>.a{color:red}</style>\r\n<p>Caf&#233; &amp; tea \xf0\x9f\x98\x80 here.</p>\r\n"
    "<script>var a = 1;</script>\r\n<div><span>The quick brown</span> fox <em>jumps</em> over</div>\r\n"
    "<p>Lone\rcarriage then target words</p>\r\n</body></html>";

const std::string kChapter1 =
    "<html><body><p>\xE2\x80\x9C"
    "Don\xE2\x80\x99t panic,\xE2\x80\x9D she   said.</p>"
    "<p>Extra\xC2\xAD"
    "ordinary QUICK things. Quick, quick!</p><p>\xC3\x89MILE and \xC3\xA9mile.</p></body></html>";

std::vector<BookSearch::Hit> search(const char* query, const size_t capacity = 32) {
  const Epub epub({kChapter0, kChapter1});
  auto searcher = std::make_unique<BookSearch::Searcher>();
  std::vector<BookSearch::Hit> hits(capacity);
  size_t count = 0;
  if (!searcher->setQuery(query)) return {};
  for (int spine = 0; spine < epub.getSpineItemsCount(); ++spine) {
    if (searcher->scanChapter(epub, spine, hits.data(), capacity, count) != BookSearch::Result::Ok) {
      failures++;
      std::printf("FAIL \"%s\": scan error on spine %d\n", query, spine);
    }
  }
  hits.resize(count);
  return hits;
}

void expect(const bool ok, const char* what, const char* query) {
  if (!ok) {
    failures++;
    std::printf("FAIL \"%s\": %s\n", query, what);
  }
}

std::string matchText(const BookSearch::Hit& hit) { return std::string(hit.snippet + hit.matchStart, hit.matchLen); }

void checkSingle(const char* query, const uint16_t spine, const uint32_t offset, const char* shownMatch) {
  const auto hits = search(query);
  if (hits.size() != 1) {
    failures++;
    std::printf("FAIL \"%s\": %zu hits, expected 1\n", query, hits.size());
    return;
  }
  const auto& hit = hits[0];
  if (hit.spineIndex != spine || hit.visibleOffset != offset || matchText(hit) != shownMatch) {
    failures++;
    std::printf("FAIL \"%s\": spine %u offset %u match \"%s\"\n  expected spine %u offset %u match \"%s\"\n", query,
                hit.spineIndex, hit.visibleOffset, matchText(hit).c_str(), spine, offset, shownMatch);
  }
}
}  // namespace

int main() {
  // Offsets agree with HighlightOffsetFinder's Codepoint unit for the same text.
  checkSingle("Caf\xC3\xA9 & tea", 0, 2, "Caf\xC3\xA9 & tea");
  checkSingle("here.", 0, 15, "here.");
  checkSingle("brown fox jumps", 0, 32, "brown fox jumps");
  checkSingle("target words", 0, 72, "target words");
  // Case, extra spaces in the query, whitespace runs in the text.
  checkSingle("  SHE said ", 1, 15, "she said");
  // Curly quotes typed as straight ones.
  checkSingle("don't panic,\"", 1, 1, "Don\xE2\x80\x99t panic,\xE2\x80\x9D");
  // A soft hyphen inside a word.
  checkSingle("extraordinary", 1, 26, "Extraordinary");
  // Hidden text (style/script) never matches.
  expect(search("color").empty(), "matched text inside <style>", "color");
  expect(search("var a").empty(), "matched text inside <script>", "var a");
  // Nothing to search for.
  expect(search("   ").empty(), "blank query matched", "   ");

  // Latin-1 case folding, and every hit counted.
  const auto emile = search("\xC3\xA9mile");
  expect(emile.size() == 2, "expected two hits", "émile");

  const auto quick = search("quick");
  expect(quick.size() == 4, "expected four hits across chapters", "quick");
  if (quick.size() == 4) {
    expect(quick[0].spineIndex == 0 && quick[1].spineIndex == 1, "hits out of reading order", "quick");
    expect(quick[1].visibleOffset < quick[2].visibleOffset, "offsets not increasing", "quick");
    expect(quick[0].chapterChars > quick[0].visibleOffset, "chapter length not recorded", "quick");
    // Context on both sides, whitespace collapsed, NUL-terminated within the buffer.
    const std::string snippet = quick[0].snippet;
    expect(snippet.find("The quick brown fox jumps over") != std::string::npos, "snippet lacks context", "quick");
    expect(snippet.size() < BookSearch::SNIPPET_BYTES, "snippet overran", "quick");
  }

  // The cap stops the search.
  const auto capped = search("quick", 2);
  expect(capped.size() == 2, "cap not honoured", "quick (cap 2)");

  // Non-overlapping matches.
  {
    const Epub epub({"<html><body><p>aaaa</p></body></html>"});
    BookSearch::Searcher searcher;
    BookSearch::Hit hits[8];
    size_t count = 0;
    searcher.setQuery("aa");
    searcher.scanChapter(epub, 0, hits, 8, count);
    expect(count == 2 && hits[1].visibleOffset == 2, "overlapping matches", "aa");
  }

  // Long match with multi-byte characters never splits one in the snippet.
  {
    std::string body = "<html><body><p>";
    for (int i = 0; i < 40; ++i) body += "\xE2\x80\x94x";  // em dash + x
    body += "</p></body></html>";
    const Epub epub({body});
    BookSearch::Searcher searcher;
    BookSearch::Hit hits[2];
    size_t count = 0;
    std::string query;
    for (int i = 0; i < 20; ++i) query += "\xE2\x80\x94x";
    searcher.setQuery(query.c_str());
    searcher.scanChapter(epub, 0, hits, 2, count);
    expect(count >= 1, "long multi-byte match not found", "em-dash run");
    for (size_t h = 0; h < count; ++h) {
      const std::string s = hits[h].snippet;
      const bool cleanEnd = s.empty() || (static_cast<uint8_t>(s.back()) & 0xC0) != 0xC0;
      const bool cleanStart = s.empty() || (static_cast<uint8_t>(s.front()) & 0xC0) != 0x80;
      expect(cleanEnd && cleanStart && s.size() < BookSearch::SNIPPET_BYTES, "snippet split a character",
             "em-dash run");
    }
  }

  if (failures == 0) std::printf("BookSearchTest: all checks passed\n");
  return failures == 0 ? 0 : 1;
}
