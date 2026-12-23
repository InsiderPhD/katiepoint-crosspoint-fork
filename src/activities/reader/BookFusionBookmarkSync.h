#pragma once
#include <BookFusionSyncClient.h>
#include <Epub.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "BookmarkEntry.h"

/**
 * Syncs the open book's bookmarks with BookFusion: each local one is pushed
 * once, and ones made elsewhere (web reader, phone) are added here. Additive
 * both ways: a bookmark deleted on one side is never deleted on the other, but
 * one deleted here is remembered so a pull does not bring it back.
 *
 * Split up so the SD card and the book metadata are only touched outside the
 * TLS window (which lends wolfSSL the framebuffer and runs on a tight heap):
 *   prepare()     - before TLS: reads the bookmark file, keeps a small fixed
 *                   record per bookmark BookFusion hasn't got.
 *   preparePull() - before TLS, after prepare(): only when pull() will follow.
 *   pull()        - inside TLS, on the caller's open connection: network only.
 *   push()        - likewise. Run it after pull(), which spots bookmarks
 *                   BookFusion already has at the same place.
 *   commit()      - after TLS: writes new ids and pulled bookmarks to the file.
 */
class BookFusionBookmarkSync {
 public:
  // Returns the number of bookmarks waiting to be pushed.
  int prepare(const std::shared_ptr<Epub>& epub);
  void preparePull(const std::shared_ptr<Epub>& epub);
  // Lists BookFusion's bookmarks and holds the ones missing here until
  // commit(). Returns BookFusion's total, or -1 when it could not be listed.
  int pull(uint32_t bookId);
  // Returns the number created. Stops at the first auth or transport failure;
  // the rest stay pending for the next sync.
  int push(uint32_t bookId);
  void commit(const std::shared_ptr<Epub>& epub);
  // Bookmarks of this book that BookFusion has, counting this sync's pushes.
  int syncedTotal() const;
  // Every bookmark saved for this book on the device (valid after prepare(),
  // and counting pulled ones after commit()).
  int localTotal() const { return static_cast<int>(fileBookmarkCount); }
  // Pulled bookmarks saved to the device (valid after commit()).
  int pulledTotal() const { return pulledCount; }

 private:
  // Bound the heap held across the TLS session; later bookmarks go next sync.
  static constexpr size_t MAX_PUSH_PER_SYNC = 16;
  static constexpr size_t MAX_PULL_PER_SYNC = 32;
  // No pull past this many per book: the reader keeps the list in RAM.
  static constexpr size_t MAX_LOCAL_FOR_PULL = 64;

  // One per bookmark in the file, in file order; pulled ones follow in the
  // order commit() appends them.
  struct Known {
    uint32_t id = 0;  // BookmarkEntry::bookFusionId
    float positionInChapter = 0.0f;
    uint16_t chapterIndex = 0;
  };
  struct PendingPush {
    uint16_t fileIndex = 0;
    char title[BookmarkEntry::MAX_NAME_LENGTH + 1] = {};
  };
  struct Pulled {
    char title[BookmarkEntry::MAX_NAME_LENGTH + 1] = {};
  };

  static void onRemoteBookmark(void* ctx, const BookFusionRemoteBookmark& remote);
  void addRemote(const BookFusionRemoteBookmark& remote);

  std::string bookmarkPath;
  std::vector<Known> known;
  std::vector<PendingPush> pending;
  std::vector<Pulled> pulled;
  std::vector<uint32_t> deletedIds;  // deleted here; not to be pulled back
  size_t fileBookmarkCount = 0;
  int spineCount = 0;
  bool canPull = false;
  bool idsChanged = false;
  int pulledCount = 0;
};
