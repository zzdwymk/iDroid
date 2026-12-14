// SPDX-License-Identifier: GPL-3.0-or-later

// Standalone, offline Linux test: no kernel/Apple SDK, DNS server or device.
#include "../../kernel/dns_resolver.hpp"
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <cstdio>
#include <thread>
#include <unistd.h>
#include <vector>

using Bytes = std::vector<uint8_t>;
static std::atomic<unsigned> checks{0};
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

static void append(Bytes& bytes, const void* p, size_t size) {
  const auto* first = static_cast<const uint8_t*>(p);
  bytes.insert(bytes.end(), first, first + size);
}
static void be32(Bytes& bytes, uint32_t value) {
  value = htonl(value);
  append(bytes, &value, sizeof value);
}
static Bytes android_reply(unsigned records = 1, bool terminate = true) {
  Bytes bytes = {'2', '2', '2', 0};
  for (unsigned i = 0; i < records; ++i) {
    be32(bytes, 1);
    for (uint32_t value : {0u, 2u, 1u, 6u, 16u}) be32(bytes, value);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0xc0000201 + i);  // RFC 5737 documentation address
    append(bytes, &addr, sizeof addr);
    be32(bytes, 0);
  }
  if (terminate) be32(bytes, 0);
  return bytes;
}
static int parse_android(const Bytes& bytes, size_t cap, size_t* len, int exhausted = EIO) {
  size_t at = 0;
  uint8_t out[64];
  return idroid::dns::read_android([&](void* p, size_t n) {
    if (n > bytes.size() - at) return exhausted;
    memcpy(p, bytes.data() + at, n);
    at += n;
    return 0;
  }, out, cap, len);
}
static void android_tests() {
  size_t len = 999;
  CHECK(!parse_android(android_reply(), 64, &len) && len == 4);
  CHECK(!parse_android(android_reply(0), 64, &len) && !len);
  CHECK(!parse_android(android_reply(2), 4, &len) && len == 4);
  CHECK(parse_android(android_reply(), 3, &len) == ENOMEM && !len);
  CHECK(parse_android(android_reply(1, false), 4, &len) == EIO && !len);
  CHECK(parse_android(android_reply(1, false), 4, &len, EAGAIN) == EAGAIN && !len);
  CHECK(parse_android(android_reply(257), 64, &len) == EIO && !len);
  Bytes invalid = android_reply();
  invalid[27] = 15;  // addrlen is not sizeof(sockaddr_in)
  CHECK(parse_android(invalid, 64, &len) == EIO && !len);
  invalid = android_reply(); invalid[47] = 1;  // unexpected canonical name
  CHECK(parse_android(invalid, 64, &len) == EIO && !len);
  invalid = {'5', '0', '0', 0};
  CHECK(parse_android(invalid, 64, &len) == EIO && !len);
  invalid = {'2', '2', '2', ' '};
  CHECK(parse_android(invalid, 64, &len) == EIO && !len);
  for (int32_t eai : {2, 4, 6, 7, 8, 11, 255}) {
    Bytes fail = {'4', '0', '1', 0};
    append(fail, &eai, sizeof eai);  // native, NOT big-endian, per sendBinaryMsg
    int expected = eai == 7 ? 0 : eai == 8 ? ENOENT : eai == 6 ? ENOMEM : eai == 255 ? EIO : EAGAIN;
    CHECK(parse_android(fail, 64, &len) == expected && !len);
    fail.pop_back();
    CHECK(parse_android(fail, 64, &len) == EIO && !len);
  }
  Bytes full = android_reply();
  // Every short prefix is a transport failure, including after an A record.
  for (size_t i = 0; i < full.size(); ++i)
    CHECK(parse_android(Bytes(full.begin(), full.begin() + i), 64, &len) == EIO && !len);

  int fd[2];
  CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
  std::thread writer([&] {
    for (uint8_t byte : full) CHECK(!idroid::dns::send_exact(fd[1], &byte, 1));
    close(fd[1]);
  });
  uint8_t out[64];
  CHECK(!idroid::dns::read_android([&](void* p, size_t n) { return idroid::dns::read_exact(fd[0], p, n); },
                                  out, sizeof out, &len) && len == 4);
  CHECK(out[0] == 192 && out[1] == 0 && out[2] == 2 && out[3] == 1);
  close(fd[0]);
  writer.join();

  CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
  timeval timeout{0, 20000};
  CHECK(!setsockopt(fd[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout));
  int error = idroid::dns::read_android([&](void* p, size_t n) { return idroid::dns::read_exact(fd[0], p, n); },
                                       out, sizeof out, &len);
  CHECK((error == EAGAIN || error == EWOULDBLOCK) && !len);
  close(fd[1]);
  CHECK(idroid::dns::read_exact(fd[0], out, 1) == EIO);
  CHECK(idroid::dns::send_exact(fd[0], out, 1) == EPIPE);
  close(fd[0]);
}

static void dns_tests() {
  const Bytes query = {0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0,
                       3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 0, 0, 1, 0, 1};
  Bytes empty = query;
  empty[2] = 0x81; empty[3] = 0x80;
  uint8_t out[64]; size_t len;
  auto parse = [&](const Bytes& response, size_t cap = 64) {
    return idroid::dns::parse_dns(query.data(), query.size(), response.data(), response.size(), out, cap, &len);
  };
  CHECK(!parse(empty) && !len);  // valid NOERROR/NODATA
  Bytes answer = empty;
  answer[7] = 1;
  const uint8_t rr[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 1};
  append(answer, rr, sizeof rr);
  CHECK(!parse(answer) && len == 4 && out[0] == 192);
  CHECK(parse(answer, 3) == ENOMEM && !len);
  Bytes response = empty; response[3] |= 3;
  CHECK(parse(response) == ENOENT && !len);
  for (uint8_t rcode : {1, 2, 4, 5}) {
    response = empty; response[3] |= rcode;
    CHECK(parse(response) == EAGAIN && !len);
  }
  response = answer; response[2] |= 2;
  CHECK(parse(response) == EAGAIN && !len);
  response = answer; response.pop_back();
  CHECK(parse(response) == EIO && !len);
  response = answer; response[0] ^= 1;
  CHECK(parse(response) == EIO && !len);
  response = answer; response[13] = 'W';
  CHECK(!parse(response) && len == 4);
  response = answer; response[13] = 'x';
  CHECK(parse(response) == EIO && !len);
  response = answer; response[query.size() + 1] = static_cast<uint8_t>(query.size());
  CHECK(parse(response) == EIO && !len);  // compressed-name cycle
  response = answer; response[9] = 1;
  CHECK(parse(response) == EIO && !len);  // missing authority record after valid A
  response = empty; response[7] = 1;
  CHECK(parse(response) == EIO && !len);  // empty data is not a valid declared RR
  response = empty; response.push_back(0);
  CHECK(parse(response) == EIO && !len);
  for (size_t i = 0; i < query.size(); ++i)
    CHECK(parse(Bytes(empty.begin(), empty.begin() + i)) == EIO && !len);
}

int main() {
  android_tests();
  dns_tests();
  printf("dnsresolvertest: %u checks passed (offline)\n", checks.load());
}
