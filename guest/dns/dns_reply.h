// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef IDROID_DNS_REPLY_H
#define IDROID_DNS_REPLY_H

// Portable part of the guest bridge, also exercised offline without an Apple SDK.
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { kDnsHeader = 12, kDnsMax = 512, kDnsTtl = 60 };

typedef int (*idroid_dns_resolve)(const char*, size_t, uint32_t*, size_t*, void*);

// DNS-SD public interface values: NoSuchRecord versus Transient. A temporary
// Android failure must not become a cacheable absence in Network.framework.
static inline int idroid_dns_sd_error(int error) {
  return !error || error == ENOENT ? -65554 : -65562;
}

// RFC 1035 query/answer framing. An A/IN request resolves through the supplied
// Android bridge; other types keep the existing IPv4-only NODATA behavior.
// Returns 0 for a packet to ignore, otherwise the response size (out is 512 bytes).
static inline size_t idroid_dns_reply(const uint8_t* p, size_t size, uint8_t* out,
                                     idroid_dns_resolve resolve, void* context) {
  if (size < kDnsHeader || size > kDnsMax || (p[2] & 0x80)) return 0;
  int rcode = 0, count = 0;
  size_t qend = 0, at = kDnsHeader, name_len = 0;
  char name[256];
  if ((p[2] & 0x78) || p[4] || p[5] != 1) rcode = (p[2] & 0x78) ? 4 : 1;
  while (!rcode && at < size && p[at]) {
    size_t label = p[at++];
    if (label > 63 || at + label > size || at + label - kDnsHeader > 254) {
      rcode = 1;
      break;
    }
    // No compressed question and no bytes Android's command parser transforms.
    for (size_t i = 0; i < label; ++i) {
      uint8_t c = p[at + i];
      if (c <= ' ' || c == '.' || c == '"' || c == '\\') { rcode = 1; break; }
    }
    if (rcode) break;
    if (name_len) name[name_len++] = '.';
    memcpy(name + name_len, p + at, label);
    name_len += label;
    at += label;
  }
  if (!rcode && at + 5 > size) rcode = 1;
  if (!rcode && name_len) name[name_len++] = '.';
  if (!rcode) qend = at + 5;
  memcpy(out, p, rcode ? kDnsHeader : qend);
  out[2] = 0x80 | (p[2] & 0x79);
  out[3] = 0x80 | rcode;
  out[4] = 0;
  out[5] = rcode ? 0 : 1;
  memset(out + 6, 0, 6);
  size_t len = rcode ? kDnsHeader : qend;
  uint16_t type = rcode ? 0 : (uint16_t)(p[at + 1] << 8 | p[at + 2]);
  uint16_t qclass = rcode ? 0 : (uint16_t)(p[at + 3] << 8 | p[at + 4]);
  if (!rcode && type == 1 && qclass == 1 && name_len) {
    uint32_t addresses[16];
    size_t bytes = sizeof addresses;
    name[name_len] = 0;
    int error = resolve(name, name_len, addresses, &bytes, context);
    if (error || bytes > sizeof addresses || bytes % 4) {
      // Only an explicit name-not-found is NXDOMAIN. Timeout, lack of a usable
      // resolver, malformed reply and Private DNS failure are all SERVFAIL.
      out[3] = 0x80 | (error == ENOENT ? 3 : 2);
    } else {
      for (size_t i = 0; i < bytes / 4 && len + 16 <= kDnsMax; ++i, ++count) {
        const uint8_t rr[12] = {0xc0, kDnsHeader, 0, 1, 0, 1, 0, 0, 0, kDnsTtl, 0, 4};
        memcpy(out + len, rr, sizeof rr);
        memcpy(out + len + sizeof rr, &addresses[i], 4);
        len += 16;
      }
      if ((size_t)count < bytes / 4) out[2] |= 2;  // TC, never silently lose RRs
    }
  }
  out[7] = (uint8_t)count;
  return len;
}

#endif
