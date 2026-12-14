// SPDX-License-Identifier: GPL-3.0-or-later

// Portable guest production packet/retry helpers, not an Apple SDK mock build.
#include "../../guest/dns/dns_reply.h"
#include "../../guest/dns/dns_start.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
static int failure, calls;
static size_t returned_bytes;
static int resolve(const char* name, size_t size, uint32_t* addresses, size_t* bytes, void* context) {
  CHECK(context == &calls);
  CHECK(size == 4 && !strcmp(name, "azb."));
  ++calls;
  const uint8_t ip[] = {192, 0, 2, 1};
  memcpy(addresses, ip, 4);
  *bytes = returned_bytes;
  return failure;
}
static void packet_tests(void) {
  uint8_t query[] = {0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0,
                     3, 'a', 'z', 'b', 0, 0, 1, 0, 1};
  uint8_t out[512];
  returned_bytes = 4;
  size_t len = idroid_dns_reply(query, sizeof query, out, resolve, &calls);
  CHECK(len == sizeof query + 16 && out[7] == 1 && !(out[3] & 15));
  CHECK(!memcmp(out + len - 4, (uint8_t[]){192, 0, 2, 1}, 4));
  returned_bytes = 0;
  len = idroid_dns_reply(query, sizeof query, out, resolve, &calls);
  CHECK(len == sizeof query && !out[7] && !(out[3] & 15));  // real NO_DATA
  const int errors[] = {ENOENT, EAGAIN, ETIMEDOUT, EIO, ENOMEM, EACCES};
  for (size_t i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
    failure = errors[i];
    returned_bytes = 4;  // stale/partial output on failure MUST NOT be sent
    len = idroid_dns_reply(query, sizeof query, out, resolve, &calls);
    CHECK(len == sizeof query && !out[7] && (out[3] & 15) == (failure == ENOENT ? 3 : 2));
  }
  failure = 0;
  for (size_t bad = 1; bad <= 65; bad += 64) {
    returned_bytes = bad;
    len = idroid_dns_reply(query, sizeof query, out, resolve, &calls);
    CHECK(len == sizeof query && !out[7] && (out[3] & 15) == 2);
  }
  int before = calls;
  query[18] = 28;
  len = idroid_dns_reply(query, sizeof query, out, resolve, &calls);
  CHECK(len == sizeof query && !out[7] && !(out[3] & 15) && before == calls);
  query[18] = 1;
  const uint8_t bad_labels[] = {'.', 0, '"', '\\', ' ', 0x1f};
  for (size_t i = 0; i < sizeof bad_labels; ++i) {
    query[14] = bad_labels[i];
    len = idroid_dns_reply(query, sizeof query, out, resolve, &calls);
    CHECK(len == 12 && (out[3] & 15) == 1 && !out[5] && calls == before);
  }
  query[14] = 'z';
  query[12] = 0xc0;
  CHECK(idroid_dns_reply(query, sizeof query, out, resolve, &calls) == 12 && (out[3] & 15) == 1);
  query[12] = 3;
  query[2] = 0x81;
  CHECK(!idroid_dns_reply(query, sizeof query, out, resolve, &calls));
  query[2] = 0x09;
  CHECK(idroid_dns_reply(query, sizeof query, out, resolve, &calls) == 12 && (out[3] & 15) == 4);
  query[2] = 1;
  query[5] = 2;
  CHECK(idroid_dns_reply(query, sizeof query, out, resolve, &calls) == 12 && (out[3] & 15) == 1);
  query[5] = 1;
  for (size_t i = 0; i < sizeof query; ++i) {
    len = idroid_dns_reply(query, i, out, resolve, &calls);
    CHECK(i < 12 ? !len : len == 12 && (out[3] & 15) == 1);
  }
  CHECK(idroid_dns_sd_error(0) == -65554);
  CHECK(idroid_dns_sd_error(ENOENT) == -65554);
  CHECK(idroid_dns_sd_error(EAGAIN) == -65562);
  CHECK(idroid_dns_sd_error(ETIMEDOUT) != idroid_dns_sd_error(0));
}

static int attempts, publications;
static int serve(void) { return ++attempts >= 4; }
static void publish(void) { CHECK(attempts == 4); ++publications; }
static void startup_tests(void) {
  int ready = 0;
  for (int i = 0; i < 3; ++i) {
    CHECK(!idroid_dns_try_start(&ready, serve, publish));
    CHECK(!ready && !publications);
  }
  CHECK(idroid_dns_try_start(&ready, serve, publish) && ready && publications == 1);
  CHECK(idroid_dns_try_start(&ready, serve, publish) && attempts == 4 && publications == 1);
}

int main(void) {
  packet_tests();
  startup_tests();
  printf("dnsreplytest: %u checks passed (offline guest helpers)\n", checks);
  return 0;
}
