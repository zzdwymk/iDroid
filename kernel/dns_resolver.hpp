// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Android dnsproxyd's getaddrinfo wire interface (DnsProxyListener.cpp in AOSP),
// not the build host's getaddrinfo ABI. Only bionic's NODATA/NONAME are negative
// answers; transport, protocol and resolver failures must not look like NODATA.
#include <arpa/inet.h>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sys/socket.h>

namespace idroid::dns {

inline int read_exact(int fd, void* data, size_t size) {
  auto* p = static_cast<uint8_t*>(data);
  while (size) {
    ssize_t n = recv(fd, p, size, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      return errno;
    }
    if (!n) return EIO;  // EOF before a complete frame, not an empty answer
    p += n;
    size -= static_cast<size_t>(n);
  }
  return 0;
}

inline int send_exact(int fd, const void* data, size_t size) {
  const auto* p = static_cast<const uint8_t*>(data);
  while (size) {
    ssize_t n = send(fd, p, size, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) continue;
      return errno;
    }
    if (!n) return EIO;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return 0;
}

inline int android_error(int32_t error) {
  // bionic netdb.h: positive EAI values, even when tests run on glibc.
  switch (error) {
    case 7: return 0;       // EAI_NODATA
    case 8: return ENOENT;  // EAI_NONAME: name not known
    case 6: return ENOMEM;  // EAI_MEMORY
    case 2: case 4: case 11: return EAGAIN;  // AGAIN / FAIL / SYSTEM
    default: return EIO;    // unknown errors are never successful empty results
  }
}

// Reader returns 0 after filling the entire requested buffer, otherwise errno.
// Do not publish even a partial list until its zero terminator has been read.
// In particular, reaching output capacity is not evidence that the reply ended.
template <class Reader>
int read_android(Reader&& read, uint8_t* out, size_t cap, size_t* len) {
  *len = 0;
  char status[4]{};
  int error = read(status, sizeof status);
  if (error) return error;
  if (!memcmp(status, "401", 4)) {
    int32_t eai = 0;
    // sendBinaryMsg writes the error in native order, unlike the result fields.
    if ((error = read(&eai, sizeof eai))) return error;
    return android_error(eai);
  }
  if (memcmp(status, "222", 4)) return EIO;
  size_t used = 0;
  for (unsigned records = 0; records <= 256; ++records) {
    uint32_t present = 0;
    if ((error = read(&present, sizeof present))) return error;
    if (!present) {
      *len = used;
      return 0;
    }
    if (ntohl(present) != 1 || records == 256) return EIO;
    uint32_t header[5]{}, canon_len = 0;
    sockaddr_in addr{};
    if ((error = read(header, sizeof header))) return error;
    if (ntohl(header[1]) != AF_INET || ntohl(header[2]) != SOCK_STREAM ||
        ntohl(header[3]) != IPPROTO_TCP || ntohl(header[4]) != sizeof addr) return EIO;
    if ((error = read(&addr, sizeof addr)) || (error = read(&canon_len, sizeof canon_len))) return error;
    if (addr.sin_family != AF_INET || canon_len) return EIO;  // AI_CANONNAME was not requested
    if (cap < 4) return ENOMEM;
    if (used + 4 <= cap) {
      memcpy(out + used, &addr.sin_addr, 4);
      used += 4;
    }
  }
  return EIO;
}

inline uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }

// Skip an RFC 1035 name, validating compressed targets (including cycles).
inline bool skip_name(const uint8_t* p, size_t size, size_t* offset) {
  size_t at = *offset, end = 0, expanded = 0;
  for (unsigned hops = 0; hops < 128 && at < size; ++hops) {
    uint8_t n = p[at++];
    if (!n) {
      *offset = end ? end : at;
      return expanded <= 254;
    }
    if ((n & 0xc0) == 0xc0) {
      if (at >= size) return false;
      size_t target = static_cast<size_t>((n & 0x3f) << 8 | p[at++]);
      if (target < 12 || target >= size) return false;
      if (!end) end = at;
      at = target;
    } else {
      if (n > 63 || n > size - at || (expanded += n + 1) > 254) return false;
      at += n;
    }
  }
  return false;
}

// A reply to our uncompressed A/IN question. Return NOERROR/NODATA only after
// validating every declared RR; NXDOMAIN is ENOENT, SERVFAIL/REFUSED/TC EAGAIN.
inline int parse_dns(const uint8_t* query, size_t qlen, const uint8_t* p, size_t size,
                     uint8_t* out, size_t cap, size_t* len) {
  *len = 0;
  if (qlen < 17 || size < qlen || memcmp(query, p, 2) || (p[2] & 0xf8) != 0x80 ||
      be16(p + 4) != 1) return EIO;
  size_t at = 12;
  while (at < qlen - 4) {
    uint8_t n = query[at];
    if (p[at++] != n || n > 63 || n > qlen - 4 - at) return EIO;
    if (!n) break;
    for (size_t i = 0; i < n; ++i) {
      auto lower = [](uint8_t c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
      if (lower(p[at + i]) != lower(query[at + i])) return EIO;
    }
    at += n;
  }
  if (at != qlen - 4 || memcmp(query + at, p + at, 4)) return EIO;
  if (p[2] & 2) return EAGAIN;
  unsigned rcode = p[3] & 15;
  if (rcode && rcode != 3) return EAGAIN;
  at = qlen;
  size_t used = 0;
  unsigned answers = be16(p + 6), records = answers + be16(p + 8) + be16(p + 10);
  for (unsigned i = 0; i < records; ++i) {
    if (!skip_name(p, size, &at) || size - at < 10) return EIO;
    unsigned type = be16(p + at), rrclass = be16(p + at + 2), rdlen = be16(p + at + 8);
    at += 10;
    if (rdlen > size - at || (type == 1 && rdlen != 4)) return EIO;
    if (!rcode && i < answers && type == 1 && rrclass == 1) {
      if (cap < 4) return ENOMEM;
      if (used + 4 <= cap) {
        memcpy(out + used, p + at, 4);
        used += 4;
      }
    }
    at += rdlen;
  }
  if (at != size) return EIO;
  if (rcode == 3) return ENOENT;
  *len = used;
  return 0;
}

}  // namespace idroid::dns
