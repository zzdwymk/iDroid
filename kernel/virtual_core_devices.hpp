// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// iDroid-owned test ABI, not an Apple SEP/CommCenter ABI. Little-endian, natural
// 8-byte alignment, fixed widths, no pointers/owners/PIDs. Exact sizes required;
// reserved fields and all unused array bytes must be zero in requests.
#include <stdint.h>
#define IDROID_VC_VERSION 1u
#define IDROID_VC_SOURCE_SIMULATED 1u
#define IDROID_VC_SEP_SERVICE "iDroidSoftwareSEP"
#define IDROID_VC_BASEBAND_SERVICE "iDroidVirtualBaseband"
#define IDROID_VC_MAX_DATA 256u
#define IDROID_VC_MAX_WRAPPED 264u
#define IDROID_VC_MAX_AT 160u
#define IDROID_VC_MAX_PACKET 576u
enum idroid_vc_sep_method {
    IDROID_VC_SEP_INFO = 0, IDROID_VC_SEP_BOOT = 1, IDROID_VC_SEP_OFF = 2,
    IDROID_VC_SEP_LOCK = 3, IDROID_VC_SEP_TEST_UNLOCK = 4, IDROID_VC_SEP_RESET = 5,
    IDROID_VC_SEP_WRAP = 6, IDROID_VC_SEP_UNWRAP = 7,
    IDROID_VC_SEP_P256_GENERATE = 8, IDROID_VC_SEP_P256_PUBLIC = 9,
    IDROID_VC_SEP_P256_SIGN = 10, IDROID_VC_SEP_P256_VERIFY = 11,
    IDROID_VC_SEP_DESTROY = 13 // selector 12 is reserved, unsupported in v1
};
enum idroid_vc_baseband_method {
    IDROID_VC_BB_INFO = 0, IDROID_VC_BB_ENABLE = 1, IDROID_VC_BB_STOP = 2,
    IDROID_VC_BB_RESET = 3, IDROID_VC_BB_AT_SUBMIT = 4, IDROID_VC_BB_OUTPUT_POLL = 5,
    IDROID_VC_BB_TEST_SIM = 6, IDROID_VC_BB_TEST_REGISTRATION = 7,
    IDROID_VC_BB_PACKET_SUBMIT = 8, IDROID_VC_BB_PACKET_POLL = 9
};
struct idroid_vc_header { uint32_t version, size; };
// Control operations use only header and return info. Boot starts LOCKED; only
// the native creator can OFF/RESET/TEST_UNLOCK. Test-unlock is explicit testing,
// never a passcode/biometric authentication claim.
struct idroid_vc_sep_info {
    struct idroid_vc_header header;
    uint32_t source, powered, locked, first_unlock;
    uint32_t test_unlock_authorized, hardware_protected, apple_credentials, max_data;
    uint64_t generation;
    uint32_t key_count, max_keys;
    char source_label[24];
};
// access_class is 1..3 (WhenUnlocked, AfterFirstUnlock, Always), domain is a
// nonzero RFC3394 domain only for wrap/unwrap. handle is 64 lowercase ASCII hex
// bytes for owned key operations. Generate has no handle. Verify uses a handle
// and signature DER, not an external public key; owner is always kernel-derived.
struct idroid_vc_sep_request {
    struct idroid_vc_header header;
    uint32_t access_class, domain, data_length, signature_length;
    uint8_t handle[64], data[IDROID_VC_MAX_WRAPPED], signature[80];
};
struct idroid_vc_sep_reply {
    struct idroid_vc_header header;
    uint32_t source, length;
    uint8_t handle[64], data[IDROID_VC_MAX_WRAPPED];
};
// Generate returns handle plus SEC1 public key, sign returns SHA256-message DER
// signature, verify returns one byte 0/1 (message <=180, DER <=72). No private keys.
struct idroid_vc_bb_info {
    struct idroid_vc_header header;
    uint32_t source, enabled, cfun, test_sim, registered, attached;
    uint64_t session;
    uint32_t output_queued, packet_queued, context1_active, context2_active;
    char source_label[16];
};
struct idroid_vc_bb_enable {
    struct idroid_vc_header header;
    uint32_t source, test_sim, icmp_echo, mtu;
    uint8_t local[4], peer[4];
};
struct idroid_vc_bb_test {
    struct idroid_vc_header header;
    uint32_t source, value; // explicitly 0/1 SIM or registration test input
};
struct idroid_vc_bb_at {
    struct idroid_vc_header header;
    uint32_t source, length;
    char bytes[IDROID_VC_MAX_AT];
};
struct idroid_vc_bb_output {
    struct idroid_vc_header header;
    uint32_t source, kind; // 0=response, 1=URC
    uint64_t session;
    uint32_t length, reserved;
    char bytes[512];
};
struct idroid_vc_bb_packet {
    struct idroid_vc_header header;
    uint32_t source, cid;
    uint64_t session;
    uint32_t length, reserved;
    uint8_t bytes[IDROID_VC_MAX_PACKET];
};
#ifdef __cplusplus
#include <cstddef>
#include <span>
#include <string_view>
namespace idroid::virtual_core_devices {
// Once after shm::init, before threads/forks. Explicit absolute native executable
// path required. Returns false on failed exec/handshake; never fakes SEP success.
bool init(bool enabled, const char* worker_path, bool software_sep_test = false,
          bool allow_test_unlock = false);
bool present();
bool owns(std::string_view service);
int32_t open(std::string_view service, uint32_t type);
int32_t method(std::string_view service, uint32_t selector,
               std::span<const uint8_t> input, std::span<uint8_t> output);
bool compatibility_enabled();
int32_t compatibility_wrap(bool unwrap, uint32_t domain,
                           std::span<const uint8_t> input, std::span<uint8_t> output);
inline constexpr size_t kMaxInput = sizeof(idroid_vc_bb_packet);
inline constexpr size_t kMaxOutput = sizeof(idroid_vc_bb_packet);
static_assert(sizeof(idroid_vc_header) == 8);
static_assert(sizeof(idroid_vc_sep_info) == 80);
static_assert(sizeof(idroid_vc_sep_request) == 432);
static_assert(sizeof(idroid_vc_sep_reply) == 344);
static_assert(sizeof(idroid_vc_bb_info) == 72);
static_assert(sizeof(idroid_vc_bb_enable) == 32);
static_assert(sizeof(idroid_vc_bb_at) == 176);
static_assert(sizeof(idroid_vc_bb_output) == 544);
static_assert(sizeof(idroid_vc_bb_packet) == 608);
}
#endif
