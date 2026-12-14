// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef IDROID_DNS_START_H
#define IDROID_DNS_START_H

// Called initially and by the serial retry timer. A failed attempt never
// publishes configd keys, and successful startup is performed only once.
static inline int idroid_dns_try_start(int* ready, int (*serve)(void), void (*publish)(void)) {
  if (*ready) return 1;
  if (!serve()) return 0;
  *ready = 1;
  publish();
  return 1;
}

#endif
