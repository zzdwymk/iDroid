// SPDX-License-Identifier: GPL-3.0-or-later

// ikernel: runs one iOS program from the firmware root with this process as its kernel.
//
//   ikernel --root DIR [--log trap,missing,load,vm,path] [-e KEY=VALUE]... /guest/path [args...]
#include <cstdint>
#include <dirent.h>
#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "battery.h"
#include "darwin.h"
#include "fileport.h"
#include "sensors.h"
#include "gpu.h"
#include "hostlink.h"
#include "identity.h"
#include "torch.h"
#include "wifi.h"
#include "trap.h"
#include "commpage.h"
#include "loader.h"
#include "log.h"
#include "path.h"
#include "signals.h"
#include "threads.h"
#include "ipc.h"
#include "iokit.h"
#include "shm.h"
#include "proc.h"
#include "iokit.h"
#include "iosurface.h"
#include "memobj.h"
#include "vm.h"
#include "virtual_devices.hpp"
#include "virtual_core_devices.hpp"

using namespace idroid;

namespace idroid {
char g_exe_path[1024];
}

namespace {

void usage() {
  fprintf(stderr,
          "usage: ikernel --root DIR [--log trap,missing,load,vm,path] [-e KEY=VALUE]... "
          "[--phone-display WxH@SCALE] [--panel-port N] [--panel WxH[@PPI]] [--touch-rotate DEG] [--refresh HZ] [--gpu SOCKET | --gpu-record FILE] [--gpu-not PROGRAM]... [--gpu-only PROGRAM]... "
          "[--scratch DIR] [--battery-socket PATH] [--torch-socket PATH] [--wifi-socket PATH] "
          "[--perf-traps -31,-33,-38,-3[:LIMIT]] "
          "[--virtual-devices] [--virtual-core-devices --sep-worker PATH] [--software-sep-test] [--allow-test-unlock] "
          "/guest/program [args...]\n");
  exit(2);
}

uint32_t parse_log(const char* s) {
  uint32_t m = 0;
  struct { const char* n; Log l; } kNames[] = {
      {"trap", Log::kTrap}, {"missing", Log::kMissing}, {"load", Log::kLoad},
      {"vm", Log::kVm}, {"path", Log::kPath}, {"enter", Log::kEnter}, {"caller", Log::kCaller},
      {"frames", Log::kFrames}};
  char buf[256];
  snprintf(buf, sizeof buf, "%s", s);
  for (char* tok = strtok(buf, ","); tok; tok = strtok(nullptr, ","))
    for (auto& n : kNames)
      if (strcmp(tok, n.n) == 0) m |= static_cast<uint32_t>(n.l);
  return m;
}

// Until the guest's handlers are in place: a system call the host's own seccomp filter
// rejects (an Android app's processes run under one) would end the process silently.
void host_rejects_syscall(int, siginfo_t* si, void*) {
  char line[96];
  int n = snprintf(line, sizeof line, "ikernel: the host's seccomp filter rejects system call %d\n", si->si_syscall);
  if (write(2, line, static_cast<size_t>(n)) < 0) {}
  _exit(126);
}

}  // namespace

int main(int argc, char** argv) {
  {
    struct sigaction sa{};
    sa.sa_sigaction = host_rejects_syscall;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSYS, &sa, nullptr);
  }
  const char* root = nullptr;
  const char* display = nullptr;
  const char* gpu_record = nullptr;
  const char* gpu_host = nullptr;
  const char* scratch = nullptr;
  const char* battery_socket = nullptr;
  const char* torch_socket = nullptr;
  const char* wifi_socket = nullptr;
  bool virtual_devices_enabled = false;
  bool virtual_core_devices_enabled = false, software_sep_test = false, allow_test_unlock = false;
  const char* sep_worker = nullptr;
  int first_pid = -1;
  const char* envs[64];
  int nenv = 0;
  envs[nenv++] = "PATH=/usr/bin:/bin:/usr/sbin:/sbin";
  envs[nenv++] = "HOME=/var/root";
  envs[nenv++] = "TMPDIR=/tmp/";
  int i = 1;
  for (; i < argc && argv[i][0] == '-'; ++i) {
    if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
    else if (!strcmp(argv[i], "--log") && i + 1 < argc) g_log_mask |= parse_log(argv[++i]);
    else if (!strcmp(argv[i], "--perf-traps") && i + 1 < argc) {
      if (!trap::configure_perf_traps(argv[++i])) usage();
    }
    else if (!strcmp(argv[i], "-e") && i + 1 < argc && nenv < 62) envs[nenv++] = argv[++i];
    else if ((!strcmp(argv[i], "--guest-env") || !strcmp(argv[i], "--system-env")) && i + 1 < argc &&
             proc::g_nguest_env < 16) {
      proc::g_guest_env_all[proc::g_nguest_env] = argv[i][2] == 's';
      proc::g_guest_env[proc::g_nguest_env++] = argv[++i];
    }
    else if (!strcmp(argv[i], "--probe-after") && i + 1 < argc) g_probe_after = static_cast<uint32_t>(atoi(argv[++i]));
    else if (!strcmp(argv[i], "--poke") && i + 1 < argc) {
      char* end;
      uint64_t addr = strtoull(argv[++i], &end, 16);
      if (*end == '=') poke_add(addr, static_cast<uint32_t>(strtoul(end + 1, nullptr, 16)));
    }
    else if (!strcmp(argv[i], "--probe") && i + 1 < argc) {
      char* end;
      uint64_t addr = strtoull(argv[++i], &end, 16);
      int hits = 1, reg = -1;
      long long off = 0, off2 = INT64_MIN;
      if (*end == ':') hits = static_cast<int>(strtol(end + 1, &end, 10));
      if (*end == ':') reg = static_cast<int>(strtol(end + 1, &end, 10));
      if (*end == ':') off = strtoll(end + 1, &end, 16);
      if (*end == ':') off2 = strtoll(end + 1, &end, 16);
      probe_add(addr, hits, reg, off, off2);
    }
    else if (!strcmp(argv[i], "--pid") && i + 1 < argc) first_pid = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--phone-display") && i + 1 < argc) display = argv[++i];
    else if (!strcmp(argv[i], "--panel-port") && i + 1 < argc) hostlink::g_port = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--panel") && i + 1 < argc) {
      unsigned pw = 0, ph = 0, ppi = 0;
      const int n = sscanf(argv[++i], "%ux%u@%u", &pw, &ph, &ppi);
      if (n >= 2 && pw >= 320 && pw <= 4096 && ph >= 320 && ph <= 4096) {
        iokit::g_panel_width = pw;
        iokit::g_panel_height = ph;
        if (n == 3 && ppi >= 120 && ppi <= 1000) iokit::g_panel_ppi = ppi;
      }
    }
    else if (!strcmp(argv[i], "--battery-socket") && i + 1 < argc) battery_socket = argv[++i];
    else if (!strcmp(argv[i], "--touch-rotate") && i + 1 < argc) {
      const int deg = atoi(argv[++i]);
      if (deg == 0 || deg == 90 || deg == 180 || deg == 270) iokit::g_touch_rotate = deg;
    }
    else if (!strcmp(argv[i], "--torch-socket") && i + 1 < argc) torch_socket = argv[++i];
    else if (!strcmp(argv[i], "--wifi-socket") && i + 1 < argc) wifi_socket = argv[++i];
    else if (!strcmp(argv[i], "--virtual-devices")) virtual_devices_enabled = true;
    else if (!strcmp(argv[i], "--virtual-core-devices")) virtual_core_devices_enabled = true;
    else if (!strcmp(argv[i], "--sep-worker") && i + 1 < argc) sep_worker = argv[++i];
    else if (!strcmp(argv[i], "--software-sep-test")) software_sep_test = true;
    else if (!strcmp(argv[i], "--allow-test-unlock")) allow_test_unlock = true;
    else if (!strcmp(argv[i], "--refresh") && i + 1 < argc) {
      // The panel's refresh rate. The framebuffer here reports no timing, so Core Animation
      // takes its display's beat from its default (60 a second) or from this variable of its
      // render server's environment; its clients learn the rate from the server.
      const int hz = atoi(argv[++i]);
      static char beat[40];
      if (hz >= 10 && hz <= 240) {
        hostlink::g_refresh_hz = hz;
        snprintf(beat, sizeof beat, "CA_HEARTBEAT_RATE=%d", hz);
        proc::g_panel_env = beat;
      }
    }
    else if (!strcmp(argv[i], "--gpu-record") && i + 1 < argc) gpu_record = argv[++i];
    else if (!strcmp(argv[i], "--gpu") && i + 1 < argc) gpu_host = argv[++i];
    else if (!strcmp(argv[i], "--gpu-only") && i + 1 < argc) gpu::allow_only(argv[++i]);
    else if (!strcmp(argv[i], "--gpu-not") && i + 1 < argc) gpu::keep_from(argv[++i]);
    else if (!strcmp(argv[i], "--scratch") && i + 1 < argc) scratch = argv[++i];
    else if (!strcmp(argv[i], "--only") && i + 1 < argc) snprintf(g_log_only, sizeof g_log_only, "%s", argv[++i]);
    else usage();
  }
  if (!root || i >= argc) usage();
  envs[nenv] = nullptr;
  const char* program = argv[i];
  if ((sep_worker || allow_test_unlock) && !virtual_core_devices_enabled) usage();
  if (virtual_core_devices_enabled && (!sep_worker || sep_worker[0] != '/')) usage();
  const char* program_leaf = strrchr(program, '/');
  program_leaf = program_leaf ? program_leaf + 1 : program;
  if (software_sep_test && (!virtual_core_devices_enabled || !sep_worker)) usage();
  if (virtual_core_devices_enabled && !strcmp(program_leaf, "launchd")) {
    fprintf(stderr, "ikernel: virtual core devices are stateless-test-only; initial launchd is forbidden%c", 10);
    return 2;
  }
  snprintf(g_exe_path, sizeof g_exe_path, "%s", program);

  rlimit was, files;
  bool have_limits = fileport::raise_open_files(was, files);
  log_init();
  if (!have_limits) logf("ikernel: cannot read open-file limit");
  else if (files.rlim_cur != was.rlim_cur || files.rlim_cur <= fileport::kPrivate)
    logf("ikernel: open files per process: %llu, was %llu%s",
         static_cast<unsigned long long>(files.rlim_cur), static_cast<unsigned long long>(was.rlim_cur),
         files.rlim_cur <= fileport::kPrivate ? ": too few for fileports" : "");
  if (scratch) path::set_shm_parent(scratch);
  path::set_root(root);
  if (virtual_core_devices_enabled) {
    // Resolve guest symlinks with guest-root semantics, not native realpath's
    // interpretation of an absolute guest symlink. This prevents reasonable
    // accidental aliases, not arbitrary malicious wrappers/native guests.
    char hp[path::kMax], resolved[path::kMax];
    if (!path::resolve(program, true, hp, resolved)) {
      const char* leaf = strrchr(resolved, '/'); leaf = leaf ? leaf + 1 : resolved;
      if (!strcmp(leaf, "launchd")) {
        fprintf(stderr, "ikernel: resolved initial launchd is forbidden for virtual core devices%c", 10);
        return 2;
      }
    }
  }
  if (display) {
    if (!identity::configure_display(display)) usage();
    // 和 --panel 共用显示时序更新，避免缩放后仍上报固件的原始尺寸。
    const auto& phone = identity::get();
    iokit::g_panel_width = phone.panel_width;
    iokit::g_panel_height = phone.panel_height;
    iokit::g_panel_ppi = phone.panel_ppi;
  }
  // Determine System-volume seal policy once from the host-selected guest root and preserve
  // it across all guest fork/exec calls (never derived from guest Mach-O metadata).
  darwin::g_macos_ssv = identity::mac();
  {
    // The volume link's socket, beside the root (the app's files directory): a filesystem
    // socket there is this app's alone, its directory being 0700.
    std::string d(root);
    size_t slash = d.find_last_of('/');
    if (slash != std::string::npos) d.resize(slash);
    hostlink::g_volume_socket = strdup((d + "/volume.sock").c_str());
  }
  {
    // A boot starts with no POSIX shared memory objects.
    const char* cmd = path::shm_dir();
    if (DIR* d = opendir(cmd)) {
      while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        char f[path::kMax + 300];
        snprintf(f, sizeof f, "%s/%s", cmd, e->d_name);
        unlink(f);
      }
      closedir(d);
    }
  }
  shm::init();
  // Native worker is created before the host starts threads or guest forks.
  if (!virtual_core_devices::init(virtual_core_devices_enabled, sep_worker, software_sep_test, allow_test_unlock)) {
    fprintf(stderr, "ikernel: virtual core worker initialization failed%c", 10);
    return 2;
  }
  virtual_devices::init(virtual_devices_enabled);  // shared synthetic state before any fork
  iokit::init_panel_power();
  battery::init();  // before the first fork: every guest process reads the same report
  sensors::init();  // the same for location fixes
  wifi::init();
  if (wifi_socket) wifi::enable();
  iokit::init();
  if (battery_socket && hostlink::serve_battery(battery_socket) && !battery::wait_for_report())
    logf("ikernel: battery link: no initial reading");
  if (wifi_socket && hostlink::serve_wifi(wifi_socket) && !wifi::wait_for_report())
    logf("ikernel: wifi link: no initial reading");
  torch::init();  // before the first fork: shared torch state and requests
  if (torch_socket) hostlink::serve_torch(torch_socket);
  // launchd is pid 1; other first programs (tests) get an ordinary pid, since pid 1
  // makes dyld point stdin/stdout/stderr at /dev/null.
  if (first_pid < 0) first_pid = strcmp(program, "/sbin/launchd") == 0 ? 1 : 100;
  ipc::init(first_pid);
  proc::init_first(first_pid);
  fileport::init();
  memobj::init();
  iosurface::init();
  iokit::init_input();
  // A GPU device recorded on a host: the accelerator Metal finds answers for it.
  if (gpu_host ? !gpu::use_host(gpu_host) : gpu_record && !gpu::use_record(gpu_record)) exit(2);
  // A boot: CoreVideo's rows at the alignment IOSurface's are, before cfprefsd starts.
  if (first_pid == 1) gpu::write_corevideo_alignment();
  vm::reserve_all();
  install_signal_handlers();
  install_seccomp();
  char* gargv[64];
  int gargc = 0;
  for (int k = i; k < argc && gargc < 63; ++k) gargv[gargc++] = argv[k];
  gargv[gargc] = nullptr;
  proc::exec_image(program, gargv, envs);
}
