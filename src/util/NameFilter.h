#pragma once

#include <cstddef>
#include <string>
#include <string_view>

// Case-insensitive substring match for the Library / Files search filter.
// ASCII letters fold to lower case and '_' reads as a space (file names often
// stand in underscores for spaces); every other byte, UTF-8 included, must
// match exactly. No allocation: both sides are walked in place.
namespace NameFilter {

// The keyboard caps the query here.
constexpr size_t MAX_QUERY_CHARS = 48;

inline char fold(const char c) {
  if (c >= 'A' && c <= 'Z') return static_cast<char>(c - 'A' + 'a');
  if (c == '_') return ' ';
  return c;
}

inline bool contains(const std::string_view haystack, const std::string_view needle) {
  if (needle.empty()) return true;
  if (needle.size() > haystack.size()) return false;
  const size_t last = haystack.size() - needle.size();
  for (size_t i = 0; i <= last; i++) {
    size_t j = 0;
    while (j < needle.size() && fold(haystack[i + j]) == fold(needle[j])) j++;
    if (j == needle.size()) return true;
  }
  return false;
}

// The query with surrounding spaces removed; empty means "no filter".
inline std::string trimmed(const std::string& query) {
  const size_t start = query.find_first_not_of(' ');
  if (start == std::string::npos) return {};
  const size_t end = query.find_last_not_of(' ');
  return query.substr(start, end - start + 1);
}

}  // namespace NameFilter
