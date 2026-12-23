#pragma once

#include <cstdint>
#include <string>
#include <vector>

class BookmarkUtil {
 public:
  static std::string getBookmarksDir();
  static std::string getBookmarkPath(const std::string& bookPath);
  // BookFusion ids of bookmarks deleted on this device, as raw uint32 records
  // beside the bookmark file. BookFusion keeps its copy, so without this the
  // next pull would bring a deleted bookmark straight back.
  static std::string getBookFusionDeletedPath(const std::string& bookPath);
  // No-op for a bookmark BookFusion never had (id 0) or never named (unknown id).
  static void recordBookFusionDeletion(const std::string& bookPath, uint32_t bookFusionId);
  // False when the file exists but can't be read.
  static bool loadBookFusionDeletions(const std::string& bookPath, std::vector<uint32_t>& out);
  static std::string sanitizeBookmarkSummary(std::string summary);
};
