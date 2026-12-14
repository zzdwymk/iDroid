// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <cstdint>

namespace idroid::memobj {

// Only prove that a canonical /proc/maps prefix ends at or below addr. Everything else
// goes through the full parser, including the extra numeric forms accepted by sscanf.
inline constexpr bool maps_line_ends_before(const char* line, uint64_t addr) {
  if (!line) return false;
  const char* p = line;
  unsigned lo_digits = 0;
  while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')) {
    if (++lo_digits > 16) return false;
    ++p;
  }
  if (lo_digits == 0 || *p != '-') return false;
  ++p;

  uint64_t hi = 0;
  unsigned hi_digits = 0;
  for (;;) {
    unsigned digit;
    if (*p >= '0' && *p <= '9') digit = static_cast<unsigned>(*p - '0');
    else if (*p >= 'a' && *p <= 'f') digit = static_cast<unsigned>(*p - 'a' + 10);
    else break;
    // At most 16 nibbles fit in uint64_t; reject before a shift could discard bits.
    if (++hi_digits > 16) return false;
    hi = (hi << 4) | digit;
    ++p;
  }
  return hi_digits != 0 && *p == ' ' && hi <= addr;
}

}  // namespace idroid::memobj
