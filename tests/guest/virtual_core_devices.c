/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room stateless public IOKit client for iDroid-owned test services only.
 * Public function shapes follow documented IOKitLib/dlfcn APIs; the wire below
 * is this project's own C ABI, never a memcpy of a C++ backend model.
 * All key/message/packet bytes are synthetic. No files, Apple authentication,
 * TCC changes, existing keybag operations, real SIM/radio or external traffic. */
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../kernel/virtual_core_devices.hpp"

_Static_assert(sizeof(struct idroid_vc_header) == 8, "header wire");
_Static_assert(sizeof(struct idroid_vc_sep_info) == 80, "SEP info wire");
_Static_assert(sizeof(struct idroid_vc_sep_request) == 432, "SEP request wire");
_Static_assert(sizeof(struct idroid_vc_sep_reply) == 344, "SEP reply wire");
_Static_assert(sizeof(struct idroid_vc_bb_info) == 72, "baseband info wire");
_Static_assert(sizeof(struct idroid_vc_bb_enable) == 32, "baseband enable wire");
_Static_assert(sizeof(struct idroid_vc_bb_test) == 16, "baseband test wire");
_Static_assert(sizeof(struct idroid_vc_bb_at) == 176, "AT wire");
_Static_assert(sizeof(struct idroid_vc_bb_output) == 544, "output wire");
_Static_assert(sizeof(struct idroid_vc_bb_packet) == 608, "packet wire");
_Static_assert(offsetof(struct idroid_vc_sep_request, data) == 88, "no guest owner field");

#ifndef IDROID_VC_IOKIT_PATH
#define IDROID_VC_IOKIT_PATH "/System/Library/Frameworks/IOKit.framework/IOKit"
#endif
#define BAD_ARGUMENT ((int32_t)0xe00002c2)
#define UNSUPPORTED ((int32_t)0xe00002c7)
#define NOT_READY ((int32_t)0xe00002d8)
#define NOT_PRIVILEGED ((int32_t)0xe00002c1)
#define UNDERRUN ((int32_t)0xe00002e7)
#define NO_RESOURCES ((int32_t)0xe00002be)

/* CF matching dictionaries remain opaque; matching consumes their ownership. */
static void *(*service_matching)(const char *);
static uint32_t (*get_matching_service)(uint32_t, void *);
static int32_t (*service_open)(uint32_t, uint32_t, uint32_t, uint32_t *);
static int32_t (*service_close)(uint32_t);
static int32_t (*object_release)(uint32_t);
static int32_t (*call_struct)(uint32_t, uint32_t, const void *, size_t, void *, size_t *);
static int (*public_fork)(void);
static int (*public_waitpid)(int, int *, int);
static void (*public_exit)(int);
static unsigned checks;
#define CHECK(condition, text) do { ++checks; if (!(condition)) { \
    fprintf(stderr, "FAIL virtual_core_devices: %s (check %u)\n", text, checks); return 1; \
} } while (0)
#define HEADER(value) do { (value).header.version = IDROID_VC_VERSION; \
    (value).header.size = (uint32_t)sizeof(value); } while (0)
#define LOAD(function, name) do { void *symbol = dlsym(library, name); \
    CHECK(symbol != NULL, name); memcpy(&(function), &symbol, sizeof(symbol)); } while (0)
#define LOAD_DEFAULT(function, name) do { void *symbol = dlsym(RTLD_DEFAULT, name); \
    CHECK(symbol != NULL, name); memcpy(&(function), &symbol, sizeof(symbol)); } while (0)

static int32_t invoke(uint32_t client, uint32_t selector, const void *input,
                      size_t input_size, void *output, size_t output_size)
{
    size_t actual = output_size;
    int32_t result = call_struct(client, selector, input, input_size, output, &actual);
    if (!result) {
        struct idroid_vc_header header;
        if (actual != output_size || actual < sizeof header) return BAD_ARGUMENT;
        memcpy(&header, output, sizeof header);
        if (header.version != IDROID_VC_VERSION || header.size != actual) return BAD_ARGUMENT;
    }
    return result;
}

static int sep_info_is_software(const struct idroid_vc_sep_info *info)
{
    return info->source == IDROID_VC_SOURCE_SIMULATED && !info->hardware_protected &&
        !info->apple_credentials && info->max_data == 256 && info->max_keys > 0 &&
        !memcmp(info->source_label, "SOFTWARE_SIMULATED", 18) && info->source_label[18] == 0;
}

static int reply_is_bounded(const struct idroid_vc_sep_reply *reply)
{
    if (reply->source != IDROID_VC_SOURCE_SIMULATED || reply->length > sizeof reply->data) return 0;
    for (size_t i = reply->length; i < sizeof reply->data; ++i) if (reply->data[i]) return 0;
    return 1;
}

/* No owner/PID/principal is sent. A fresh child connection uses its native
 * identity, and cannot consume the parent's opaque handle or admin operations.
 * Explicit optional mode because this additionally validates fork/Mach behavior. */
static int child_owner_check(const uint8_t handle[64])
{
    const uint32_t *task = (const uint32_t *)dlsym(RTLD_DEFAULT, "mach_task_self_");
    CHECK(task && *task, "child task port");
    void *match = service_matching(IDROID_VC_SEP_SERVICE);
    CHECK(match, "child matching dictionary");
    uint32_t service = get_matching_service(0, match), client = 0;
    CHECK(service && service_open(service, *task, 0, &client) == 0 && client, "child opens own connection");
    CHECK(object_release(service) == 0, "child releases service");
    struct idroid_vc_sep_request request = {0};
    struct idroid_vc_sep_reply reply = {0};
    HEADER(request);
    request.access_class = 3;
    memcpy(request.handle, handle, 64);
    CHECK(invoke(client, IDROID_VC_SEP_P256_PUBLIC, &request, sizeof request, &reply, sizeof reply) ==
          NOT_PRIVILEGED, "native child cannot use parent handle");
    struct idroid_vc_header header = {IDROID_VC_VERSION, sizeof header};
    struct idroid_vc_sep_info info = {0};
    CHECK(invoke(client, IDROID_VC_SEP_RESET, &header, sizeof header, &info, sizeof info) ==
          NOT_PRIVILEGED, "native child cannot reset creator lifecycle");
    CHECK(service_close(client) == 0, "child closes own connection");
    return 0;
}

/* Public, in-memory Security.framework verification independently of the worker.
 * CF callback records remain opaque system objects. No keychain/token/attestation. */
static int security_verify(const uint8_t public_key[65], const uint8_t *signature,
                           size_t signature_size, const uint8_t *message, size_t message_size)
{
    void *library = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
                           RTLD_NOW | RTLD_LOCAL);
    CHECK(library, "load actual public CoreFoundation for P256 verification");
    void *cf_library = library;
    const void *(*data_create)(const void *, const uint8_t *, long);
    const void *(*number_create)(const void *, long, const void *);
    const void *(*dictionary_create)(const void *, const void **, const void **, long,
                                     const void *, const void *);
    void (*cf_release)(const void *);
    LOAD(data_create, "CFDataCreate");
    LOAD(number_create, "CFNumberCreate");
    LOAD(dictionary_create, "CFDictionaryCreate");
    LOAD(cf_release, "CFRelease");
    const void *key_callbacks = dlsym(library, "kCFTypeDictionaryKeyCallBacks");
    const void *value_callbacks = dlsym(library, "kCFTypeDictionaryValueCallBacks");
    CHECK(key_callbacks && value_callbacks, "public opaque CF dictionary callback tables");
    library = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_NOW | RTLD_LOCAL);
    CHECK(library, "load actual public Security framework");
    const void *(*key_create)(const void *, const void *, const void **);
    unsigned char (*key_verify)(const void *, const void *, const void *, const void *, const void **);
    LOAD(key_create, "SecKeyCreateWithData");
    LOAD(key_verify, "SecKeyVerifySignature");
    const char *names[] = {"kSecAttrKeyType", "kSecAttrKeyClass", "kSecAttrKeySizeInBits",
                          "kSecAttrKeyTypeECSECPrimeRandom", "kSecAttrKeyClassPublic",
                          "kSecKeyAlgorithmECDSASignatureMessageX962SHA256"};
    const void *constants[6] = {0};
    for (unsigned i = 0; i < 6; ++i) {
        const void *const *exported = (const void *const *)dlsym(library, names[i]);
        CHECK(exported && *exported, "public Security key/algorithm constant");
        constants[i] = *exported;
    }
    const int32_t bits = 256;
    const void *number = number_create(NULL, 3 /* public kCFNumberSInt32Type */, &bits);
    CHECK(number, "create public P256 key-size CFNumber");
    const void *keys[] = {constants[0], constants[1], constants[2]};
    const void *values[] = {constants[3], constants[4], number};
    const void *attributes = dictionary_create(NULL, keys, values, 3, key_callbacks, value_callbacks);
    const void *data = data_create(NULL, public_key, 65);
    const void *msg = data_create(NULL, message, (long)message_size);
    const void *sig = data_create(NULL, signature, (long)signature_size);
    CHECK(attributes && data && msg && sig, "create bounded in-memory public key/message/signature objects");
    const void *key = key_create(data, attributes, NULL);
    CHECK(key, "public SecKeyCreateWithData accepts real SEC1 P256 point");
    CHECK(key_verify(key, constants[5], msg, sig, NULL),
          "real iOS Security independently verifies SHA256 X962 signature");
    uint8_t changed[180] = {0};
    CHECK(message_size > 0 && message_size <= sizeof changed, "public signature negative message bounded");
    memcpy(changed, message, message_size);
    changed[0] ^= 1;
    const void *bad_msg = data_create(NULL, changed, (long)message_size);
    CHECK(bad_msg && !key_verify(key, constants[5], bad_msg, sig, NULL),
          "real iOS Security rejects changed message");
    cf_release(bad_msg); cf_release(key); cf_release(sig); cf_release(msg);
    cf_release(data); cf_release(attributes); cf_release(number);
    CHECK(dlclose(library) == 0 && dlclose(cf_library) == 0, "close public verification frameworks");
    return 0;
}

static int test_p256(uint32_t client, int owner_fork, uint8_t stale_handle[64])
{
    struct idroid_vc_sep_request request = {0};
    struct idroid_vc_sep_reply key = {0}, reply = {0};
    HEADER(request);
    request.access_class = 3;
    CHECK(invoke(client, IDROID_VC_SEP_P256_GENERATE, &request, sizeof request, &key, sizeof key) == 0 &&
          reply_is_bounded(&key) && key.length == 65 && key.data[0] == 4, "P256 generates real SEC1 public point");
    for (size_t i = 0; i < sizeof key.handle; ++i)
        CHECK((key.handle[i] >= '0' && key.handle[i] <= '9') ||
              (key.handle[i] >= 'a' && key.handle[i] <= 'f'), "opaque handle is lowercase hex");
    memcpy(request.handle, key.handle, sizeof key.handle);
    CHECK(invoke(client, IDROID_VC_SEP_P256_PUBLIC, &request, sizeof request, &reply, sizeof reply) == 0 &&
          reply_is_bounded(&reply) && reply.length == 65 && !memcmp(reply.data, key.data, 65),
          "P256 public operation returns same owned point");
    const char message[] = "iDroid SOFTWARE_SIMULATED local signature test";
    request.data_length = sizeof message - 1;
    memcpy(request.data, message, request.data_length);
    CHECK(invoke(client, IDROID_VC_SEP_P256_SIGN, &request, sizeof request, &reply, sizeof reply) == 0 &&
          reply_is_bounded(&reply) && reply.length >= 8 && reply.length <= 72 && reply.data[0] == 0x30,
          "P256 sign returns bounded actual DER signature");
    CHECK(security_verify(key.data, reply.data, reply.length, request.data, request.data_length) == 0,
          "independent public Security P256 verify flow");
    request.signature_length = reply.length;
    memcpy(request.signature, reply.data, reply.length);
    CHECK(invoke(client, IDROID_VC_SEP_P256_VERIFY, &request, sizeof request, &reply, sizeof reply) == 0 &&
          reply_is_bounded(&reply) && reply.length == 1 && reply.data[0] == 1,
          "owned P256 verifies actual message and signature");
    request.data[0] ^= 1;
    CHECK(invoke(client, IDROID_VC_SEP_P256_VERIFY, &request, sizeof request, &reply, sizeof reply) == 0 &&
          reply_is_bounded(&reply) && reply.length == 1 && reply.data[0] == 0,
          "changed message cryptographically fails, not an identity verdict");
    if (owner_fork) {
        int child = public_fork();
        CHECK(child >= 0, "public fork for native owner isolation");
        if (!child) { int status = child_owner_check(key.handle); public_exit(status); return 1; }
        int status = -1;
        CHECK(public_waitpid(child, &status, 0) == child && status == 0, "child rejects parent's native owner");
    }
    memset(&request, 0, sizeof request);
    HEADER(request);
    request.access_class = 3;
    memcpy(request.handle, key.handle, sizeof key.handle);
    CHECK(invoke(client, IDROID_VC_SEP_DESTROY, &request, sizeof request, &reply, sizeof reply) == 0 &&
          reply_is_bounded(&reply) && reply.length == 0, "destroy owned P256 key");
    CHECK(invoke(client, IDROID_VC_SEP_P256_PUBLIC, &request, sizeof request, &reply, sizeof reply) != 0,
          "destroyed opaque handle rejects reuse");
    memset(&request, 0, sizeof request);
    HEADER(request);
    request.access_class = 3;
    CHECK(invoke(client, IDROID_VC_SEP_P256_GENERATE, &request, sizeof request, &key, sizeof key) == 0 &&
          reply_is_bounded(&key) && key.length == 65, "generate live handle for reset staleness test");
    memcpy(stale_handle, key.handle, 64);
    return 0;
}

static int test_sep(uint32_t client, int test_unlock, int p256, int owner_fork)
{
    struct idroid_vc_header header = {IDROID_VC_VERSION, sizeof header};
    struct idroid_vc_sep_info info = {0};
    CHECK(invoke(client, IDROID_VC_SEP_INFO, &header, sizeof header, &info, sizeof info) == 0 &&
          sep_info_is_software(&info) && !info.powered && info.locked && !info.first_unlock &&
          !info.key_count && info.test_unlock_authorized == (uint32_t)test_unlock,
          "SEP starts OFF/locked, explicit software/no Apple credentials");
    CHECK(invoke(client, 999, &header, sizeof header, &info, sizeof info) == UNSUPPORTED,
          "SEP unknown selector unsupported");
    header.version = 2;
    CHECK(invoke(client, IDROID_VC_SEP_INFO, &header, sizeof header, &info, sizeof info) == BAD_ARGUMENT,
          "SEP rejects unknown wire version");
    header.version = IDROID_VC_VERSION;
    CHECK(invoke(client, IDROID_VC_SEP_INFO, &header, sizeof header, &info, sizeof info - 1) == BAD_ARGUMENT,
          "SEP rejects short output");
    struct idroid_vc_sep_request request = {0};
    struct idroid_vc_sep_reply reply = {0};
    HEADER(request);
    request.access_class = 3;
    request.domain = 7;
    request.data_length = 32;
    for (unsigned i = 0; i < 32; ++i) request.data[i] = (uint8_t)(i * 7 + 1);
    CHECK(invoke(client, IDROID_VC_SEP_WRAP, &request, sizeof request, &reply, sizeof reply) == NOT_READY,
          "OFF SEP cannot wrap");
    CHECK(invoke(client, IDROID_VC_SEP_BOOT, &header, sizeof header, &info, sizeof info) == 0 &&
          sep_info_is_software(&info) && info.powered && info.locked && !info.first_unlock,
          "explicit boot starts locked");
    uint64_t generation = info.generation;
    CHECK(invoke(client, IDROID_VC_SEP_BOOT, &header, sizeof header, &info, sizeof info) == 0 &&
          info.generation == generation && info.locked, "repeat boot does not reset or unlock");
    request.access_class = 1;
    CHECK(invoke(client, IDROID_VC_SEP_WRAP, &request, sizeof request, &reply, sizeof reply) == NOT_READY,
          "WhenUnlocked class rejects fresh locked lifecycle");
    if (test_unlock) {
        CHECK(invoke(client, IDROID_VC_SEP_TEST_UNLOCK, &header, sizeof header, &info, sizeof info) == 0 &&
              sep_info_is_software(&info) && !info.locked && info.first_unlock,
              "creator-authorized explicit TEST unlock, no person authentication");
        CHECK(invoke(client, IDROID_VC_SEP_WRAP, &request, sizeof request, &reply, sizeof reply) == 0 &&
              reply_is_bounded(&reply) && reply.length == 40, "WhenUnlocked wrap after explicit test unlock");
        CHECK(invoke(client, IDROID_VC_SEP_LOCK, &header, sizeof header, &info, sizeof info) == 0 &&
              info.locked && info.first_unlock, "lock preserves first test-unlock state");
        CHECK(invoke(client, IDROID_VC_SEP_WRAP, &request, sizeof request, &reply, sizeof reply) == NOT_READY,
              "lock blocks WhenUnlocked class again");
        request.access_class = 2;
        CHECK(invoke(client, IDROID_VC_SEP_WRAP, &request, sizeof request, &reply, sizeof reply) == 0 &&
              reply_is_bounded(&reply) && reply.length == 40, "AfterFirstUnlock usable after relock");
    } else {
        CHECK(invoke(client, IDROID_VC_SEP_TEST_UNLOCK, &header, sizeof header, &info, sizeof info) ==
              NOT_PRIVILEGED, "test unlock rejected without worker authorization");
    }
    CHECK(invoke(client, IDROID_VC_SEP_LOCK, &header, sizeof header, &info, sizeof info) == 0 &&
          sep_info_is_software(&info) && info.powered && info.locked &&
          info.first_unlock == (uint32_t)test_unlock && info.generation == generation,
          "explicit lock preserves correct authorized lifecycle");
    request.access_class = 3;
    request.data[32] = 1;
    CHECK(invoke(client, IDROID_VC_SEP_WRAP, &request, sizeof request, &reply, sizeof reply) == BAD_ARGUMENT,
          "SEP rejects nonzero unused request bytes");
    request.data[32] = 0;
    CHECK(invoke(client, IDROID_VC_SEP_WRAP, &request, sizeof request, &reply, sizeof reply) == 0 &&
          reply_is_bounded(&reply) && reply.length == 40, "RFC3394 wraps synthetic key32 to exactly40");
    uint8_t wrapped[40], original[32];
    memcpy(wrapped, reply.data, sizeof wrapped);
    memcpy(original, request.data, sizeof original);
    memset(request.data, 0, sizeof request.data);
    request.data_length = sizeof wrapped;
    memcpy(request.data, wrapped, sizeof wrapped);
    CHECK(invoke(client, IDROID_VC_SEP_UNWRAP, &request, sizeof request, &reply, sizeof reply) == 0 &&
          reply_is_bounded(&reply) && reply.length == 32 && !memcmp(reply.data, original, sizeof original),
          "RFC3394 unwrap returns identical synthetic bytes");
    request.domain = 6;
    CHECK(invoke(client, IDROID_VC_SEP_UNWRAP, &request, sizeof request, &reply, sizeof reply) == BAD_ARGUMENT,
          "wrong opaque domain6 fails integrity");
    request.domain = 7;
    request.data[17] ^= 1;
    CHECK(invoke(client, IDROID_VC_SEP_UNWRAP, &request, sizeof request, &reply, sizeof reply) == BAD_ARGUMENT,
          "tampered wrapped bytes fail integrity");
    request.data[17] ^= 1;
    uint8_t stale_handle[64] = {0};
    if (p256) CHECK(test_p256(client, owner_fork, stale_handle) == 0, "P256 functional flow");
    CHECK(invoke(client, IDROID_VC_SEP_RESET, &header, sizeof header, &info, sizeof info) == 0 &&
          sep_info_is_software(&info) && info.powered && info.locked && !info.first_unlock &&
          info.generation > generation && !info.key_count, "reset rotates lifecycle and clears keys/test unlock");
    CHECK(invoke(client, IDROID_VC_SEP_UNWRAP, &request, sizeof request, &reply, sizeof reply) == BAD_ARGUMENT,
          "pre-reset RFC3394 blob fails integrity (headerless, not a stale error oracle)");
    if (p256) {
        memset(&request, 0, sizeof request);
        HEADER(request);
        request.access_class = 3;
        memcpy(request.handle, stale_handle, sizeof stale_handle);
        CHECK(invoke(client, IDROID_VC_SEP_P256_PUBLIC, &request, sizeof request, &reply, sizeof reply) ==
              BAD_ARGUMENT, "pre-reset P256 opaque handle is stale and unusable");
    }
    CHECK(invoke(client, IDROID_VC_SEP_OFF, &header, sizeof header, &info, sizeof info) == 0 &&
          sep_info_is_software(&info) && !info.powered && info.locked && !info.key_count,
          "explicit OFF destroys ephemeral model state");
    return 0;
}

static int bb_info_is_simulated(const struct idroid_vc_bb_info *info)
{
    return info->source == IDROID_VC_SOURCE_SIMULATED && !memcmp(info->source_label, "SIMULATED", 10);
}

static int poll_output(uint32_t client, struct idroid_vc_bb_output *output)
{
    struct idroid_vc_header header = {IDROID_VC_VERSION, sizeof header};
    return invoke(client, IDROID_VC_BB_OUTPUT_POLL, &header, sizeof header, output, sizeof *output);
}

static int at_transaction(uint32_t client, const char *command, const char *expected, int32_t result)
{
    struct idroid_vc_bb_at input = {0};
    struct idroid_vc_bb_output output = {0};
    HEADER(input);
    input.source = IDROID_VC_SOURCE_SIMULATED;
    input.length = (uint32_t)strlen(command);
    CHECK(input.length <= sizeof input.bytes, "AT helper bounded input");
    memcpy(input.bytes, command, input.length);
    CHECK(invoke(client, IDROID_VC_BB_AT_SUBMIT, &input, sizeof input, &input.header, sizeof input.header) == result,
          "AT transaction returns actual expected status");
    CHECK(poll_output(client, &output) == 0 && output.source == IDROID_VC_SOURCE_SIMULATED &&
          output.kind == 0 && output.length > 0 && output.length <= sizeof output.bytes &&
          output.session != 0 && !output.reserved, "AT poll preserves response/source/session");
    char text[513] = {0};
    memcpy(text, output.bytes, output.length);
    CHECK(strstr(text, expected) != NULL, "AT response contains expected actual bytes");
    return 0;
}

static uint16_t checksum(const uint8_t *bytes, size_t length)
{
    uint32_t sum = 0;
    size_t i = 0;
    for (; i + 1 < length; i += 2) sum += ((uint32_t)bytes[i] << 8) | bytes[i + 1];
    if (i < length) sum += (uint32_t)bytes[i] << 8;
    while (sum >> 16) sum = (sum & 65535u) + (sum >> 16);
    return (uint16_t)~sum;
}

static void put16(uint8_t *bytes, size_t at, uint16_t value)
{
    bytes[at] = (uint8_t)(value >> 8);
    bytes[at + 1] = (uint8_t)value;
}

static int test_baseband(uint32_t client)
{
    struct idroid_vc_header header = {IDROID_VC_VERSION, sizeof header};
    struct idroid_vc_bb_info info = {0};
    CHECK(invoke(client, IDROID_VC_BB_INFO, &header, sizeof header, &info, sizeof info) == 0 &&
          bb_info_is_simulated(&info) && !info.enabled && !info.cfun && !info.test_sim &&
          !info.registered && !info.attached && !info.context1_active, "published baseband initially disabled");
    CHECK(invoke(client, 999, &header, sizeof header, &info, sizeof info) == UNSUPPORTED,
          "baseband unknown selector unsupported");
    header.version = 2;
    CHECK(invoke(client, IDROID_VC_BB_INFO, &header, sizeof header, &info, sizeof info) == BAD_ARGUMENT,
          "baseband rejects unknown wire version");
    header.version = IDROID_VC_VERSION;
    CHECK(invoke(client, IDROID_VC_BB_INFO, &header, sizeof header, &info, sizeof info - 1) == BAD_ARGUMENT,
          "baseband rejects short output");
    struct idroid_vc_bb_packet no_packet = {0};
    CHECK(invoke(client, IDROID_VC_BB_PACKET_POLL, &header, sizeof header, &no_packet, sizeof no_packet) ==
          NOT_READY, "disabled baseband packet poll is not ready");
    struct idroid_vc_bb_enable enable = {0};
    HEADER(enable);
    enable.source = IDROID_VC_SOURCE_SIMULATED;
    enable.icmp_echo = 1;
    enable.mtu = 576;
    const uint8_t local[4] = {192, 0, 2, 2}, peer[4] = {192, 0, 2, 1};
    memcpy(enable.local, local, sizeof local);
    memcpy(enable.peer, peer, sizeof peer);
    enable.source = 0;
    CHECK(invoke(client, IDROID_VC_BB_ENABLE, &enable, sizeof enable, &info, sizeof info) == BAD_ARGUMENT,
          "baseband enable rejects unspecified source");
    enable.source = IDROID_VC_SOURCE_SIMULATED;
    CHECK(invoke(client, IDROID_VC_BB_ENABLE, &enable, sizeof enable, &info, sizeof info) == 0 &&
          bb_info_is_simulated(&info) && info.enabled && !info.test_sim && !info.cfun &&
          !info.registered && !info.attached && info.session, "explicit virtual echo fixture with SIM absent");
    CHECK(at_transaction(client, "AT+CFUN=1", "OK\r\n", 0) == 0, "power local modem");
    CHECK(at_transaction(client, "AT+CPIN?", "ERROR\r\n", NOT_READY) == 0, "absent SIM cannot become ready");
    struct idroid_vc_bb_test test = {0};
    HEADER(test);
    test.source = IDROID_VC_SOURCE_SIMULATED;
    test.value = 1;
    CHECK(invoke(client, IDROID_VC_BB_TEST_SIM, &test, sizeof test, &info, sizeof info) == 0 &&
          bb_info_is_simulated(&info) && info.test_sim && !info.registered && !info.attached,
          "explicit synthetic SIM does not silently register");
    CHECK(at_transaction(client, "AT+CPIN?", "+CPIN: READY\r\n", 0) == 0, "virtual SIM AT readiness");
    CHECK(at_transaction(client, "AT+CGATT=1", "ERROR\r\n", NOT_READY) == 0, "cannot attach before test registration");
    CHECK(at_transaction(client, "AT+CREG=1", "OK\r\n", 0) == 0, "enable CREG URC");
    CHECK(at_transaction(client, "AT+CGREG=1", "OK\r\n", 0) == 0, "enable CGREG URC");
    CHECK(at_transaction(client, "AT+CEREG=1", "OK\r\n", 0) == 0, "enable CEREG URC");
    CHECK(invoke(client, IDROID_VC_BB_TEST_REGISTRATION, &test, sizeof test, &info, sizeof info) == 0 &&
          bb_info_is_simulated(&info) && info.registered && !info.attached, "explicit registration test input");
    for (unsigned i = 0; i < 3; ++i) {
        struct idroid_vc_bb_output output = {0};
        CHECK(poll_output(client, &output) == 0 && output.source == IDROID_VC_SOURCE_SIMULATED &&
              output.kind == 1 && output.session == info.session && output.length <= 512,
              "actual bounded registration URC with source/session");
        char text[513] = {0};
        memcpy(text, output.bytes, output.length);
        CHECK(strstr(text, ": 1\r\n"), "URC reports registered fixture");
    }
    CHECK(at_transaction(client, "AT+CREG?", "+CREG: 1,1\r\n", 0) == 0, "query CREG registered");
    CHECK(at_transaction(client, "AT+CGREG?", "+CGREG: 1,1\r\n", 0) == 0, "query CGREG registered");
    CHECK(at_transaction(client, "AT+CEREG?", "+CEREG: 1,1\r\n", 0) == 0, "query CEREG registered");
    CHECK(at_transaction(client, "AT+COPS?", "iDroidSIMULATED", 0) == 0, "operator explicitly simulated");
    CHECK(at_transaction(client, "AT+CGATT=1", "OK\r\n", 0) == 0, "attach explicit local data link");
    CHECK(at_transaction(client, "AT+CGDCONT=1,\"IP\",\"idroid.simulated\"", "OK\r\n", 0) == 0,
          "define owned synthetic PDP context");
    CHECK(at_transaction(client, "AT+CGACT=1,1", "OK\r\n", 0) == 0, "activate PDP CID1");
    CHECK(at_transaction(client, "AT+CGPADDR=1", "192.0.2.2", 0) == 0, "PDP uses reserved TEST-NET address");
    CHECK(invoke(client, IDROID_VC_BB_INFO, &header, sizeof header, &info, sizeof info) == 0 &&
          bb_info_is_simulated(&info) && info.attached && info.context1_active && !info.context2_active,
          "info confirms functional CID1 state");
    struct idroid_vc_bb_packet packet = {0}, reply = {0};
    HEADER(packet);
    packet.source = IDROID_VC_SOURCE_SIMULATED;
    packet.cid = 1;
    packet.session = info.session;
    packet.length = 37; /* Odd synthetic payload, IPv4 + ICMP echo + SIMULATED. */
    packet.bytes[0] = 0x45;
    put16(packet.bytes, 2, (uint16_t)packet.length);
    put16(packet.bytes, 4, 0x4321);
    packet.bytes[8] = 32;
    packet.bytes[9] = 1;
    memcpy(packet.bytes + 12, local, sizeof local);
    memcpy(packet.bytes + 16, peer, sizeof peer);
    packet.bytes[20] = 8;
    put16(packet.bytes, 24, 0x1234);
    put16(packet.bytes, 26, 1);
    memcpy(packet.bytes + 28, "SIMULATED", 9);
    put16(packet.bytes, 22, checksum(packet.bytes + 20, packet.length - 20));
    put16(packet.bytes, 10, checksum(packet.bytes, 20));
    packet.reserved = 1;
    CHECK(invoke(client, IDROID_VC_BB_PACKET_SUBMIT, &packet, sizeof packet, &header, sizeof header) ==
          BAD_ARGUMENT, "baseband rejects reserved wire bits without queuing data");
    packet.reserved = 0;
    CHECK(invoke(client, IDROID_VC_BB_PACKET_SUBMIT, &packet, sizeof packet, &header, sizeof header) == 0,
          "submit actual synthetic RFC791/792 ICMP echo bytes");
    CHECK(invoke(client, IDROID_VC_BB_PACKET_POLL, &header, sizeof header, &reply, sizeof reply) == 0 &&
          reply.source == IDROID_VC_SOURCE_SIMULATED && reply.cid == 1 && reply.session == packet.session &&
          reply.length == packet.length && !reply.reserved && reply.bytes[20] == 0 && reply.bytes[21] == 0 &&
          !memcmp(reply.bytes + 12, peer, 4) && !memcmp(reply.bytes + 16, local, 4) &&
          !memcmp(reply.bytes + 24, packet.bytes + 24, packet.length - 24) &&
          checksum(reply.bytes, 20) == 0 && checksum(reply.bytes + 20, reply.length - 20) == 0,
          "poll real queued synthetic reply: swapped addresses, checksum, payload, source/session");
    CHECK(invoke(client, IDROID_VC_BB_PACKET_POLL, &header, sizeof header, &reply, sizeof reply) == UNDERRUN,
          "empty packet queue cannot fabricate reply");
    for (unsigned i = 0; i < 8; ++i)
        CHECK(invoke(client, IDROID_VC_BB_PACKET_SUBMIT, &packet, sizeof packet, &header, sizeof header) == 0,
              "fill bounded eight-packet queue");
    CHECK(invoke(client, IDROID_VC_BB_PACKET_SUBMIT, &packet, sizeof packet, &header, sizeof header) ==
          NO_RESOURCES, "full packet queue applies backpressure without consuming input");
    for (unsigned i = 0; i < 8; ++i)
        CHECK(invoke(client, IDROID_VC_BB_PACKET_POLL, &header, sizeof header, &reply, sizeof reply) == 0 &&
              reply.source == IDROID_VC_SOURCE_SIMULATED && reply.cid == 1 &&
              reply.session == packet.session && reply.length == packet.length,
              "drain exactly eight actual queued replies");
    CHECK(invoke(client, IDROID_VC_BB_PACKET_POLL, &header, sizeof header, &reply, sizeof reply) == UNDERRUN,
          "saturation did not overwrite or fabricate a ninth reply");
    packet.bytes[12] = 8; /* Not a permitted source; still a checksum-valid IP packet. */
    put16(packet.bytes, 10, 0);
    put16(packet.bytes, 10, checksum(packet.bytes, 20));
    CHECK(invoke(client, IDROID_VC_BB_PACKET_SUBMIT, &packet, sizeof packet, &header, sizeof header) == BAD_ARGUMENT,
          "reject arbitrary non-TEST-NET packet source, no egress");
    memcpy(packet.bytes + 12, local, sizeof local);
    put16(packet.bytes, 10, 0);
    put16(packet.bytes, 10, checksum(packet.bytes, 20));
    CHECK(at_transaction(client, "AT+CGATT=0", "OK\r\n", 0) == 0, "detach clears PDP data state");
    CHECK(invoke(client, IDROID_VC_BB_INFO, &header, sizeof header, &info, sizeof info) == 0 &&
          !info.attached && !info.context1_active && info.session != packet.session,
          "detach rotates session and deactivates context");
    CHECK(invoke(client, IDROID_VC_BB_PACKET_SUBMIT, &packet, sizeof packet, &header, sizeof header) == BAD_ARGUMENT,
          "stale session rejects old synthetic packet");
    CHECK(invoke(client, IDROID_VC_BB_RESET, &header, sizeof header, &info, sizeof info) == 0 &&
          bb_info_is_simulated(&info) && info.enabled && !info.cfun && !info.test_sim && !info.registered &&
          !info.attached && !info.context1_active && !info.output_queued && !info.packet_queued,
          "reset restores initial SIM-absent fixture and clears queues");
    CHECK(invoke(client, IDROID_VC_BB_STOP, &header, sizeof header, &info, sizeof info) == 0 &&
          bb_info_is_simulated(&info) && !info.enabled && !info.attached,
          "stop clears explicit local modem fixture");
    return 0;
}

int main(int argc, char **argv)
{
    int enabled = 0, test_unlock = 0, p256 = 0, owner_fork = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--expect-enabled")) enabled = 1;
        else if (!strcmp(argv[i], "--expect-disabled")) enabled = 0;
        else if (!strcmp(argv[i], "--expect-test-unlock")) test_unlock = 1;
        else if (!strcmp(argv[i], "--p256")) p256 = 1;
        else if (!strcmp(argv[i], "--owner-fork")) { owner_fork = 1; p256 = 1; }
        else { fprintf(stderr, "usage: virtual_core_devices [--expect-disabled|--expect-enabled [--expect-test-unlock] [--p256] [--owner-fork]]\n"); return 2; }
    }
    CHECK(enabled || (!test_unlock && !p256 && !owner_fork), "optional crypto/fork flags require enabled mode");
    void *library = dlopen(IDROID_VC_IOKIT_PATH, RTLD_NOW | RTLD_LOCAL);
    CHECK(library != NULL, "load actual public IOKit framework");
    LOAD(service_matching, "IOServiceMatching");
    LOAD(get_matching_service, "IOServiceGetMatchingService");
    LOAD(service_open, "IOServiceOpen");
    LOAD(service_close, "IOServiceClose");
    LOAD(object_release, "IOObjectRelease");
    LOAD(call_struct, "IOConnectCallStructMethod");
    if (owner_fork) {
        LOAD_DEFAULT(public_fork, "fork");
        LOAD_DEFAULT(public_waitpid, "waitpid");
        LOAD_DEFAULT(public_exit, "_exit");
    }
    void *sep_match = service_matching(IDROID_VC_SEP_SERVICE);
    void *bb_match = service_matching(IDROID_VC_BASEBAND_SERVICE);
    CHECK(sep_match && bb_match, "create public matching dictionaries");
    uint32_t sep_service = get_matching_service(0, sep_match);
    uint32_t bb_service = get_matching_service(0, bb_match);
    if (!enabled) {
        CHECK(!sep_service && !bb_service, "default publishes neither core test service");
        CHECK(dlclose(library) == 0, "close framework");
        printf("PASS virtual_core_devices DEFAULT: %u checks; owned services absent\n", checks);
        return 0;
    }
    CHECK(sep_service && bb_service, "explicit profile publishes both owned services");
    const uint32_t *task = (const uint32_t *)dlsym(RTLD_DEFAULT, "mach_task_self_");
    CHECK(task && *task, "public Mach task-self port");
    uint32_t sep = 0, bb = 0, rejected = 0;
    CHECK(service_open(sep_service, *task, 1, &rejected) == UNSUPPORTED, "unsupported user-client type");
    CHECK(service_open(sep_service, *task, 0, &sep) == 0 && sep, "open owned software SEP");
    CHECK(service_open(bb_service, *task, 0, &bb) == 0 && bb, "open owned virtual baseband");
    CHECK(object_release(sep_service) == 0 && object_release(bb_service) == 0, "release matching services");
    CHECK(test_sep(sep, test_unlock, p256, owner_fork) == 0, "SEP owned wire flow");
    CHECK(test_baseband(bb) == 0, "baseband owned wire flow");
    CHECK(service_close(sep) == 0 && service_close(bb) == 0, "close owned user clients");
    CHECK(dlclose(library) == 0, "close framework");
    printf("PASS virtual_core_devices SOFTWARE_SIMULATED: %u checks; SEP RFC3394 + baseband AT/PDP/ICMP; test_unlock=%d p256=%d owner_fork=%d; no Apple authentication or real radio\n",
           checks, test_unlock, p256, owner_fork);
    return 0;
}
