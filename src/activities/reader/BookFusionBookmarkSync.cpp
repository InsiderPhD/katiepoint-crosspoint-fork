#include "BookFusionBookmarkSync.h"

#include <HalStorage.h>
#include <I18n.h>
#include <JsonSettingsIO.h>
#include <Logging.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "util/BookmarkUtil.h"

namespace {
// Bookmarks store a KOReader-style xpath, "/body/DocFragment[N]/..." with N the
// 1-based spine index. Returns -1 when the xpath has no such step.
int spineIndexFromXPath(const std::string& xpath) {
  static constexpr char STEP[] = "DocFragment[";
  const size_t at = xpath.find(STEP);
  if (at == std::string::npos) return -1;
  const int oneBased = atoi(xpath.c_str() + at + sizeof(STEP) - 1);
  return oneBased >= 1 ? oneBased - 1 : -1;
}

// Inverse of Epub::calculateProgress for a known book fraction: the spine item
// holding it. Used for legacy bookmarks without an xpath.
int spineIndexFromBookFraction(const Epub& epub, const float fraction) {
  const int spineCount = epub.getSpineItemsCount();
  const float target = fraction * static_cast<float>(epub.getBookSize());
  for (int i = 0; i < spineCount; ++i) {
    if (target < static_cast<float>(epub.getCumulativeSpineItemSize(i))) return i;
  }
  return std::max(0, spineCount - 1);
}

float fractionInChapter(const Epub& epub, const int spineIndex, const float bookFraction) {
  const size_t before = spineIndex >= 1 ? epub.getCumulativeSpineItemSize(spineIndex - 1) : 0;
  const size_t chapterSize = epub.getCumulativeSpineItemSize(spineIndex) - before;
  if (chapterSize == 0) return 0.0f;
  const float offset = bookFraction * static_cast<float>(epub.getBookSize()) - static_cast<float>(before);
  return std::clamp(offset / static_cast<float>(chapterSize), 0.0f, 1.0f);
}

// True when the file was read, or there is none yet (no bookmarks).
bool loadBookmarkFile(const std::string& path, std::vector<BookmarkEntry>& out) {
  out.clear();
  if (!Storage.exists(path.c_str())) return true;
  const String json = Storage.readFile(path.c_str());
  return !json.isEmpty() && JsonSettingsIO::loadBookmarks(out, json.c_str());
}

// An xpath that names the chapter and nothing inside it, so ProgressMapper takes
// the page from the bookmark's percentage. The chapter has to be named: a
// percentage at a chapter's very start resolves to the end of the one before.
// The trailing slash matters, as without it this means "start of the chapter".
std::string chapterOnlyXPath(const int spineIndex) {
  char xpath[40];
  snprintf(xpath, sizeof(xpath), "/body/DocFragment[%d]/", spineIndex + 1);
  return xpath;
}
}  // namespace

int BookFusionBookmarkSync::prepare(const std::shared_ptr<Epub>& epub) {
  known.clear();
  pending.clear();
  pulled.clear();
  deletedIds.clear();
  fileBookmarkCount = 0;
  canPull = false;
  idsChanged = false;
  pulledCount = 0;
  if (!epub) return 0;
  spineCount = epub->getSpineItemsCount();
  if (spineCount <= 0 || epub->getBookSize() == 0) return 0;

  bookmarkPath = BookmarkUtil::getBookmarkPath(epub->getPath());
  std::vector<BookmarkEntry> bookmarks;
  if (!loadBookmarkFile(bookmarkPath, bookmarks)) return 0;
  canPull = true;
  fileBookmarkCount = bookmarks.size();

  const size_t waiting = static_cast<size_t>(
      std::count_if(bookmarks.begin(), bookmarks.end(), [](const BookmarkEntry& b) { return b.bookFusionId == 0; }));
  known.reserve(bookmarks.size());
  pending.reserve(std::min(waiting, MAX_PUSH_PER_SYNC));

  for (size_t i = 0; i < bookmarks.size(); ++i) {
    const BookmarkEntry& bookmark = bookmarks[i];
    int spineIndex = spineIndexFromXPath(bookmark.xpath);
    if (spineIndex < 0 || spineIndex >= spineCount) {
      spineIndex = spineIndexFromBookFraction(*epub, bookmark.percentage);
    }
    known.push_back({bookmark.bookFusionId, fractionInChapter(*epub, spineIndex, bookmark.percentage),
                     static_cast<uint16_t>(spineIndex)});
    if (bookmark.bookFusionId != 0 || pending.size() >= MAX_PUSH_PER_SYNC) continue;

    PendingPush item;
    item.fileIndex = static_cast<uint16_t>(i);
    // The user's own name wins; otherwise the chapter title, as the web reader does.
    if (!bookmark.name.empty()) {
      snprintf(item.title, sizeof(item.title), "%s", bookmark.name.c_str());
    } else {
      const int tocIndex = epub->getTocIndexForSpineIndex(spineIndex);
      if (tocIndex >= 0) {
        snprintf(item.title, sizeof(item.title), "%s", epub->getTocItem(tocIndex).title.c_str());
      } else {
        snprintf(item.title, sizeof(item.title), "%s%d", tr(STR_SECTION_PREFIX), spineIndex + 1);
      }
    }
    pending.push_back(item);
  }
  return static_cast<int>(pending.size());
}

void BookFusionBookmarkSync::preparePull(const std::shared_ptr<Epub>& epub) {
  if (!canPull) return;
  // Without the deletions a pull would bring deleted bookmarks back: skip it.
  if (!BookmarkUtil::loadBookFusionDeletions(epub->getPath(), deletedIds)) {
    canPull = false;
    return;
  }
  // Sized now (~2.5KB at most) so nothing here grows while TLS holds the heap.
  const size_t room = known.size() < MAX_LOCAL_FOR_PULL ? MAX_LOCAL_FOR_PULL - known.size() : 0;
  const size_t maxPulled = std::min(room, MAX_PULL_PER_SYNC);
  known.reserve(known.size() + maxPulled);
  pulled.reserve(maxPulled);
}

int BookFusionBookmarkSync::pull(const uint32_t bookId) {
  int remoteCount = 0;
  const auto result = BookFusionSyncClient::listBookmarks(bookId, onRemoteBookmark, this, &remoteCount);
  if (result != BookFusionSyncClient::OK) {
    LOG_ERR("BFS", "Bookmark pull failed: %s", BookFusionSyncClient::errorString(result));
    return -1;
  }
  LOG_INF("BFS", "Bookmark pull: %u new of %d on BookFusion", static_cast<unsigned>(pulled.size()), remoteCount);
  return remoteCount;
}

void BookFusionBookmarkSync::onRemoteBookmark(void* ctx, const BookFusionRemoteBookmark& remote) {
  static_cast<BookFusionBookmarkSync*>(ctx)->addRemote(remote);
}

void BookFusionBookmarkSync::addRemote(const BookFusionRemoteBookmark& remote) {
  if (!canPull || remote.id == 0) return;
  if (std::any_of(known.begin(), known.end(), [&remote](const Known& k) { return k.id == remote.id; })) return;
  if (std::find(deletedIds.begin(), deletedIds.end(), remote.id) != deletedIds.end()) return;

  float position = 0.0f;
  const int chapter = remote.chapterPosition(spineCount, position);
  if (chapter < 0) {
    LOG_INF("BFS", "Bookmark %lu skipped: no usable position (chapter %d of %d)", static_cast<unsigned long>(remote.id),
            remote.chapterIndex, spineCount);
    return;
  }

  // Already bookmarked here at the same place: take over the id when ours has
  // none (never pushed, or pushed without learning its id), add nothing.
  static constexpr float SAME_PLACE_EPSILON = 0.002f;  // of the chapter: well under a page
  const auto same = std::find_if(known.begin(), known.end(), [&](const Known& k) {
    return k.chapterIndex == chapter && std::fabs(k.positionInChapter - position) <= SAME_PLACE_EPSILON;
  });
  if (same != known.end()) {
    if (same->id == 0 || same->id == BookmarkEntry::BOOKFUSION_ID_UNKNOWN) {
      same->id = remote.id;
      idsChanged = true;
    }
    return;
  }

  if (pulled.size() >= MAX_PULL_PER_SYNC || known.size() >= MAX_LOCAL_FOR_PULL) {
    LOG_INF("BFS", "Bookmark %lu not pulled: limit reached", static_cast<unsigned long>(remote.id));
    return;
  }
  Pulled item;
  snprintf(item.title, sizeof(item.title), "%s", remote.title);
  pulled.push_back(item);
  known.push_back({remote.id, position, static_cast<uint16_t>(chapter)});
}

int BookFusionBookmarkSync::push(const uint32_t bookId) {
  if (bookId == 0) return 0;
  int pushedCount = 0;
  for (const PendingPush& item : pending) {
    Known& local = known[item.fileIndex];
    if (local.id != 0) continue;  // pull() found it on BookFusion
    BookFusionBookmark bookmark;
    bookmark.title = item.title;
    bookmark.chapterIndex = local.chapterIndex;
    bookmark.pagePositionInChapter = local.positionInChapter;
    bookmark.pagePositionInBook =
        (static_cast<float>(local.chapterIndex) + local.positionInChapter) / static_cast<float>(spineCount);

    uint32_t remoteId = 0;
    const auto result = BookFusionSyncClient::createBookmark(bookId, bookmark, &remoteId);
    if (result == BookFusionSyncClient::OK) {
      local.id = remoteId != 0 ? remoteId : BookmarkEntry::BOOKFUSION_ID_UNKNOWN;
      idsChanged = true;
      ++pushedCount;
      continue;
    }
    LOG_ERR("BFS", "Bookmark push failed (chapter %u): %s", static_cast<unsigned>(local.chapterIndex),
            BookFusionSyncClient::errorString(result));
    // A rejected bookmark (SERVER_ERROR) means every other one would be rejected
    // the same way, so stop on any failure rather than repeat the request.
    break;
  }
  return pushedCount;
}

int BookFusionBookmarkSync::syncedTotal() const {
  return static_cast<int>(std::count_if(known.begin(), known.end(), [](const Known& k) { return k.id != 0; }));
}

void BookFusionBookmarkSync::commit(const std::shared_ptr<Epub>& epub) {
  if (epub && (idsChanged || !pulled.empty())) {
    std::vector<BookmarkEntry> bookmarks;
    // The sync blocks the reader, so the file cannot have changed since
    // prepare(); the count check only guards against a failed read.
    if (loadBookmarkFile(bookmarkPath, bookmarks) && bookmarks.size() == fileBookmarkCount) {
      for (size_t i = 0; i < fileBookmarkCount; ++i) bookmarks[i].bookFusionId = known[i].id;

      bookmarks.reserve(fileBookmarkCount + pulled.size());
      for (size_t i = 0; i < pulled.size(); ++i) {
        const Known& place = known[fileBookmarkCount + i];
        BookmarkEntry entry;
        entry.xpath = chapterOnlyXPath(place.chapterIndex);
        entry.percentage = epub->calculateProgress(place.chapterIndex, place.positionInChapter);
        entry.name = pulled[i].title;
        // BookFusion sends no page text; the chapter stands in when there is no name.
        const int tocIndex = epub->getTocIndexForSpineIndex(place.chapterIndex);
        entry.summary = tocIndex >= 0 ? BookmarkUtil::sanitizeBookmarkSummary(epub->getTocItem(tocIndex).title)
                                      : tr(STR_SECTION_PREFIX) + std::to_string(place.chapterIndex + 1);
        entry.bookFusionId = place.id;
        bookmarks.push_back(std::move(entry));
      }

      Storage.mkdir(BookmarkUtil::getBookmarksDir().c_str());
      if (JsonSettingsIO::saveBookmarks(bookmarks, bookmarkPath.c_str())) {
        pulledCount = static_cast<int>(pulled.size());
        fileBookmarkCount = bookmarks.size();
      } else {
        LOG_ERR("BFS", "Failed to save bookmarks after the BookFusion sync");
      }
    } else {
      LOG_ERR("BFS", "Bookmark file changed during sync; nothing recorded");
    }
  }
  // known stays for syncedTotal(); the rest is done with.
  idsChanged = false;
  std::vector<PendingPush>().swap(pending);
  std::vector<Pulled>().swap(pulled);
  std::vector<uint32_t>().swap(deletedIds);
}
