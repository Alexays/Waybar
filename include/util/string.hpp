#pragma once

#include <algorithm>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

const std::string WHITESPACE = " \n\r\t\f\v";

inline std::string ltrim(const std::string& s) {
  size_t begin = s.find_first_not_of(WHITESPACE);
  return (begin == std::string::npos) ? "" : s.substr(begin);
}

inline std::string rtrim(const std::string& s) {
  size_t end = s.find_last_not_of(WHITESPACE);
  return (end == std::string::npos) ? "" : s.substr(0, end + 1);
}

inline std::string trim(const std::string& s) { return rtrim(ltrim(s)); }

inline std::string capitalize(const std::string& str) {
  std::string result = str;
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char c) { return std::toupper(c); });
  return result;
}

inline std::string toLower(const std::string& str) {
  std::string result = str;
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return result;
}

// Replaces the line breaks Pango honours (LF, CR, U+2028, U+2029) with spaces: each one left in
// client-chosen text makes a multi-line label, and the bar with it, one line taller.
inline std::string toSingleLine(std::string s) {
  size_t out = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '\n' || c == '\r') {
      c = ' ';
    } else if (c == '\xe2' && i + 2 < s.size() && s[i + 1] == '\x80' &&
               (s[i + 2] == '\xa8' || s[i + 2] == '\xa9')) {
      c = ' ';
      i += 2;
    }
    s[out++] = c;
  }
  s.resize(out);
  return s;
}

// Finds the last occurrence of `c` that is not nested inside parentheses,
// scanning from the end. Unbalanced brackets are tolerated: a stray '(' never
// pushes the depth below zero, and a stray ')' only shields what precedes it.
// Returns std::string::npos when there is no such occurrence.
inline size_t rfindOutsideParens(std::string_view s, char c) {
  int depth = 0;
  for (size_t i = s.size(); i-- > 0;) {
    if (s[i] == ')') {
      ++depth;
    } else if (s[i] == '(') {
      if (depth > 0) --depth;
    } else if (s[i] == c && depth == 0) {
      return i;
    }
  }
  return std::string::npos;
}

inline std::vector<std::string> split(std::string_view s, std::string_view delimiter,
                                      int max_splits = -1) {
  std::vector<std::string> result;
  size_t pos = 0;
  size_t next_pos = 0;
  while ((next_pos = s.find(delimiter, pos)) != std::string::npos) {
    result.push_back(std::string(s.substr(pos, next_pos - pos)));
    pos = next_pos + delimiter.size();
    if (max_splits > 0 && result.size() == static_cast<size_t>(max_splits)) {
      break;
    }
  }
  result.push_back(std::string(s.substr(pos)));
  return result;
}

// https://gist.github.com/rressi/92af77630faf055934c723ce93ae2495
inline bool wildcard_match(std::string_view pattern, std::string_view text) {
  auto P = static_cast<int>(pattern.size());
  auto T = static_cast<int>(text.size());

  auto p = 0, fallback_p = -1;
  auto t = 0, fallback_t = -1;

  while (t < T) {
    // Wildcard match:
    if (p < P && pattern[p] == '*') {
      fallback_p = p++;  // starting point after failures
      fallback_t = t;    // starting point after failures
    }

    // Simple match:
    else if (p < P && (pattern[p] == '?' || pattern[p] == text[t])) {
      p++;
      t++;
    }

    // Failure, fall back just after last matched '*':
    else if (fallback_p >= 0) {
      p = fallback_p + 1;  // position just after last matched '*'
      t = ++fallback_t;    // re-try to match text from here
    }

    // There were no '*' before, so we fail here:
    else {
      return false;
    }
  }

  // Consume all '*' at the end of pattern:
  while (p < P && pattern[p] == '*') p++;

  return p == P;
}
