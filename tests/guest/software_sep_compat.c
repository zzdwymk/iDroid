/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room, stateless AppleKeyStore client. Public IOKitLib/dlfcn function
 * shapes and selectors 10/11 follow this project's tests/guest/persona.c:81-98.
 * This tests ONLY iDroid's explicitly selected software test profile or legacy
 * IDKW compatibility. It does not authenticate Apple hardware, open a keybag,
 * call an owned-service Boot/TestUnlock, or touch Keychain/TCC/Data/files/network.
 * Every key byte is synthetic and exists only in this process's stack. */
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef IDROID_AKS_IOKIT_PATH
#define IDROID_AKS_IOKIT_PATH "/System/Library/Frameworks/IOKit.framework/IOKit"
#endif

/* Matching dictionaries and ports remain opaque public API objects. */
static void *(*service_matching)(const char *);
static uint32_t (*get_matching_service)(uint32_t, void *);
static int32_t (*service_open)(uint32_t, uint32_t, uint32_t, uint32_t *);
static int32_t (*service_close)(uint32_t);
static int32_t (*object_release)(uint32_t);
static int32_t (*call_method)(uint32_t, uint32_t, const uint64_t *, uint32_t,
                             const void *, size_t, uint64_t *, uint32_t *, void *, size_t *);
static unsigned checks;

#define CHECK(condition, text) do { ++checks; if (!(condition)) { \
    fprintf(stderr, "FAIL software_sep_compat: %s (check %u)\n", text, checks); return 1; \
} } while (0)
#define LOAD(function, name) do { void *symbol = dlsym(library, name); \
    _Static_assert(sizeof(function) == sizeof(symbol), "public function pointer size"); \
    CHECK(symbol != NULL, name); memcpy(&(function), &symbol, sizeof(symbol)); \
} while (0)

/* Guard bytes lie OUTSIDE each capacity offered to the public method. There is
 * deliberately no assumption about unused bytes inside an offered capacity. */
static int unchanged(const uint8_t *bytes, size_t begin, size_t length)
{
    for (size_t i = begin; i < length; ++i) if (bytes[i] != 0xa5) return 0;
    return 1;
}

static int exposes_plaintext(const uint8_t wrapped[40], const uint8_t key[32])
{
    for (size_t i = 0; i <= 8; ++i) if (!memcmp(wrapped + i, key, 32)) return 1;
    return 0;
}

static int expect_failure(uint32_t client, uint32_t selector, const uint64_t *in,
                          uint32_t scalar_input_count, const void *input, size_t input_size,
                          size_t output_capacity, uint32_t scalar_capacity, const char *label)
{
    uint8_t output[160];
    uint64_t scalars[4] = {0, 0, 0, 0};
    memset(output, 0xa5, sizeof output);
    CHECK(output_capacity <= 128 && scalar_capacity <= 4, "bounded negative fixture");
    size_t actual = output_capacity;
    uint32_t count = scalar_capacity;
    int32_t result = call_method(client, selector, in, scalar_input_count, input, input_size,
                                 scalars, &count, output, &actual);
    CHECK(result != 0, label);
    CHECK(unchanged(output, output_capacity, sizeof output), "negative output capacity guard");
    printf("REFUSED software_sep_compat: %s kr=%#x\n", label, (unsigned)result);
    return 0;
}

static int test_client(uint32_t client, int legacy)
{
    uint8_t key[34] = {0}, wrapped[160], back[96];
    uint64_t in[3] = {0 /* synthetic bag handle */, 7 /* original AKS class/domain */, 0};
    uint64_t classes[4] = {0, 0, 0, 0};
    for (unsigned i = 0; i < 32; ++i) key[i] = (uint8_t)(i * 7 + 1);
    memset(wrapped, 0xa5, sizeof wrapped);
    size_t wrapped_size = 128;
    /* The unchanged legacy generic path echoes scalar capacity as count. */
    uint32_t class_count = legacy ? 1 : 4;

    /* This is the FIRST method call. A normal AppleKeyStore caller knows no
     * iDroid-owned control interface; bootstrap is an explicit kernel option. */
    int32_t result = call_method(client, 10, in, 2, key, 32,
                                 classes, &class_count, wrapped, &wrapped_size);
    CHECK(result == 0, "first public wrap succeeds without client Boot");
    CHECK(wrapped_size == 40 && class_count == 1 && classes[0] == 7,
          "wrap capacity128 returns actual40/scalars1/class7");
    CHECK(unchanged(wrapped, 128, sizeof wrapped), "positive wrap capacity guard");
    if (legacy) {
        CHECK(!memcmp(wrapped, "IDKW", 4) && wrapped[4] == 7 && !wrapped[5] &&
              !wrapped[6] && !wrapped[7] && !memcmp(wrapped + 8, key, 32),
              "legacy IDKW stores original class and plaintext; NOT encryption");
    } else {
        CHECK(memcmp(wrapped, "IDKW", 4) != 0, "software output is not legacy IDKW");
        CHECK(!exposes_plaintext(wrapped, key), "software wrapped40 does not contain plaintext key32");
    }
    printf("WRAP software_sep_compat: first-call actual=%zu scalars=%u class=%llu profile=%s\n",
           wrapped_size, class_count, (unsigned long long)classes[0],
           legacy ? "LEGACY_IDKW_COMPAT_ONLY" : "SOFTWARE_SIMULATED");

    memset(back, 0xa5, sizeof back);
    size_t back_size = 64;
    result = call_method(client, 11, in, 2, wrapped, wrapped_size, NULL, NULL, back, &back_size);
    CHECK(result == 0 && back_size == 32 && !memcmp(back, key, 32),
          "public unwrap capacity64 returns actual32 and original synthetic key");
    CHECK(unchanged(back, 64, sizeof back), "positive unwrap capacity guard");

    in[1] = 6;
    CHECK(expect_failure(client, 11, in, 2, wrapped, 40, 64, 4, "wrongclass6") == 0,
          "wrongclass negative flow");
    in[1] = 7;
    if (!legacy) {
        /* Oversized scalar capacity is capacity, not an exact output count. */
        back_size = 64;
        class_count = 4;
        result = call_method(client, 11, in, 2, wrapped, 40,
                             classes, &class_count, back, &back_size);
        CHECK(result == 0 && back_size == 32 && class_count == 0 && !memcmp(back, key, 32),
              "unwrap accepts scalarcapacity4 and returns actual scalarcount0");
        wrapped[17] ^= 1;
        CHECK(expect_failure(client, 11, in, 2, wrapped, 40, 64, 4, "tampered-wrap") == 0,
              "tamper negative flow");
        wrapped[17] ^= 1;
        CHECK(expect_failure(client, 10, in, 2, key, 32, 39, 4, "wrap-capacity39") == 0,
              "small wrap capacity flow");
        CHECK(expect_failure(client, 11, in, 2, wrapped, 40, 31, 4, "unwrap-capacity31") == 0,
              "small unwrap capacity flow");
        CHECK(expect_failure(client, 10, in, 2, key, 32, 128, 0, "wrap-scalarcapacity0") == 0,
              "insufficient scalar capacity flow");
        CHECK(expect_failure(client, 10, in, 2, key, 31, 128, 4, "wrap-length31") == 0,
              "short input flow");
        CHECK(expect_failure(client, 10, in, 2, key, 33, 128, 4, "wrap-length33") == 0,
              "long input flow");
        CHECK(expect_failure(client, 11, in, 2, wrapped, 39, 64, 4, "unwrap-length39") == 0,
              "short wrapped flow");
        CHECK(expect_failure(client, 11, in, 2, wrapped, 41, 64, 4, "unwrap-length41") == 0,
              "long wrapped flow");
        CHECK(expect_failure(client, 10, in, 1, key, 32, 128, 4, "wrap-scalarin1") == 0,
              "short scalar input flow");
        CHECK(expect_failure(client, 10, in, 3, key, 32, 128, 4, "wrap-scalarin3") == 0,
              "long scalar input flow");
    }
    CHECK(service_close(client) == 0, "close public AppleKeyStore connection");
    return 0;
}

int main(int argc, char **argv)
{
    int legacy;
    if (argc == 2 && !strcmp(argv[1], "--expect-software")) legacy = 0;
    else if (argc == 2 && !strcmp(argv[1], "--expect-legacy")) legacy = 1;
    else {
        fprintf(stderr, "usage: software_sep_compat --expect-software | --expect-legacy\n");
        return 2;
    }
    void *library = dlopen(IDROID_AKS_IOKIT_PATH, RTLD_NOW | RTLD_LOCAL);
    CHECK(library != NULL, "load actual public IOKit framework");
    LOAD(service_matching, "IOServiceMatching");
    LOAD(get_matching_service, "IOServiceGetMatchingService");
    LOAD(service_open, "IOServiceOpen");
    LOAD(service_close, "IOServiceClose");
    LOAD(object_release, "IOObjectRelease");
    LOAD(call_method, "IOConnectCallMethod");
    const uint32_t *task = (const uint32_t *)dlsym(RTLD_DEFAULT, "mach_task_self_");
    CHECK(task != NULL && *task != 0, "public current task port");
    void *matching = service_matching("AppleKeyStore");
    CHECK(matching != NULL, "public AppleKeyStore matching dictionary");
    uint32_t service = get_matching_service(0, matching), client = 0;
    CHECK(service != 0, "match original AppleKeyStore service");
    CHECK(service_open(service, *task, 0, &client) == 0 && client != 0,
          "open original AppleKeyStore public user client");
    CHECK(object_release(service) == 0, "release original AppleKeyStore service");
    int status = test_client(client, legacy);
    CHECK(dlclose(library) == 0, "close public IOKit framework");
    if (status) return status;
    printf("PASS software_sep_compat %s: %u checks; publicIOConnectCallMethod; "
           "key32-wrap40-unwrap32; noData; noHardwareSecurity\n",
           legacy ? "LEGACY_IDKW_COMPAT_ONLY" : "SOFTWARE_SIMULATED", checks);
    return 0;
}
