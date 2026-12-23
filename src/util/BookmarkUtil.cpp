#include "BookmarkUtil.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cctype>

#include "BookmarkEntry.h"

std::string BookmarkUtil::getBookmarksDir() { return "/.crosspoint/bookmarks/"; }

std::string BookmarkUtil::getBookmarkPath(const std::string& bookPath) {
  // Create a flat filename under /.crosspoint/bookmarks so books in different
  // folders still get stable, distinct bookmark files.
  std::string bookName = bookPath;
  if (!bookName.empty() && bookName[0] == '/') {
    bookName.erase(0, 1);
  }
  std::replace(bookName.begin(), bookName.end(), '/', '_');
  std::replace(bookName.begin(), bookName.end(), '\\', '_');

  const size_t lastDot = bookName.find_last_of('.');
  if (lastDot != std::string::npos) {
    bookName.erase(lastDot);
  }
  bookName += ".json";
  return getBookmarksDir() + bookName;
}

std::string BookmarkUtil::getBookFusionDeletedPath(const std::string& bookPath) {
  return getBookmarkPath(bookPath) + ".bfdeleted";
}

void BookmarkUtil::recordBookFusionDeletion(const std::string& bookPath, const uint32_t bookFusionId) {
  if (bookFusionId == 0 || bookFusionId == BookmarkEntry::BOOKFUSION_ID_UNKNOWN) return;
  FsFile file = Storage.open(getBookFusionDeletedPath(bookPath).c_str(), O_WRONLY | O_CREAT | O_APPEND);
  // Best effort: a failed append only means the next pull offers it again.
  if (!file ||
      file.write(reinterpret_cast<const uint8_t*>(&bookFusionId), sizeof(bookFusionId)) != sizeof(bookFusionId)) {
    LOG_ERR("BKM", "Failed to record deleted BookFusion bookmark %lu", static_cast<unsigned long>(bookFusionId));
  }
  if (file) file.close();
}

bool BookmarkUtil::loadBookFusionDeletions(const std::string& bookPath, std::vector<uint32_t>& out) {
  out.clear();
  const std::string path = getBookFusionDeletedPath(bookPath);
  if (!Storage.exists(path.c_str())) return true;
  FsFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) {
    LOG_ERR("BKM", "Failed to open %s", path.c_str());
    return false;
  }
  // Whole records only; a torn tail is ignored.
  const size_t count = file.size() / sizeof(uint32_t);
  out.resize(count);
  const int bytes = static_cast<int>(count * sizeof(uint32_t));
  const bool ok = bytes == 0 || file.read(reinterpret_cast<uint8_t*>(out.data()), bytes) == bytes;
  file.close();
  if (!ok) {
    LOG_ERR("BKM", "Failed to read %s", path.c_str());
    out.clear();
  }
  return ok;
}

std::string BookmarkUtil::sanitizeBookmarkSummary(std::string summary) {
  summary.erase(
      std::unique(summary.begin(), summary.end(), [](char a, char b) { return std::isspace(a) && std::isspace(b); }),
      summary.end());
  summary.erase(std::remove(summary.begin(), summary.end(), '\n'), summary.end());
  summary.erase(summary.begin(),
                std::find_if(summary.begin(), summary.end(), [](unsigned char ch) { return !std::isspace(ch); }));
  summary.erase(
      std::find_if(summary.rbegin(), summary.rend(), [](unsigned char ch) { return !std::isspace(ch); }).base(),
      summary.end());

  if (summary.size() > 72) {
    summary.resize(72);
  }
  return summary;
}
