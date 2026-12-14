// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only diagnostic: process UID and descriptor links, never descriptor data,
// memory, stack, keys, ptrace, signals, or modification of the running system.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <unistd.h>

static bool numeric(const char* s) {
    if (!*s) return false;
    for (; *s; ++s) if (*s < '0' || *s > '9') return false;
    return true;
}
static bool own_uid(int pid, unsigned uid) {
    char path[80], line[512];
    snprintf(path, sizeof path, "/proc/%d/status", pid);
    FILE* f = fopen(path, "re");
    if (!f) return false;
    bool matches = false;
    while (fgets(line, sizeof line, f)) {
        unsigned actual = 0;
        if (sscanf(line, "Uid: %u", &actual) == 1) { matches = actual == uid; break; }
    }
    fclose(f);
    return matches;
}
static const char* wanted(const char* path) {
    constexpr char root[] = "/data/user/0/dev.idroid.panel/files/root/";
    constexpr char canonical[] = "/data/data/dev.idroid.panel/files/root/";
    if (strncmp(path, root, sizeof root - 1) &&
        strncmp(path, canonical, sizeof canonical - 1)) return nullptr;
    const char* leaf = strrchr(path, '/');
    if (!leaf) return nullptr;
    ++leaf;
    constexpr const char* names[] = {"AppStore", "appstored", "itunesstored", "amsaccountsd",
        "jetpackassetd", "akd", "appleaccountd", "amsengagementd", "locationd", "bluetoothd",
        "securityd", "CommCenter", "configd", "idroid-dns"};
    for (const char* name : names) if (!strcmp(leaf, name)) return name;
    return nullptr;
}
int main() {
    const unsigned uid = getuid();
    if (uid != 10431) { fprintf(stderr, "unexpected app UID; no inventory\n"); return 2; }
    DIR* proc = opendir("/proc");
    if (!proc) { perror("proc metadata"); return 1; }
    unsigned examined = 0, denied = 0, found = 0;
    puts("{\"scope\":\"same_app_uid_readonly_image_fd_candidates\",\"uid\":10431,\"candidates\":[");
    while (dirent* entry = readdir(proc)) {
        if (!numeric(entry->d_name)) continue;
        const int pid = atoi(entry->d_name);
        if (!own_uid(pid, uid)) continue;
        ++examined;
        char directory[96];
        snprintf(directory, sizeof directory, "/proc/%d/fd", pid);
        DIR* fds = opendir(directory);
        if (!fds) { if (errno == EACCES || errno == EPERM) ++denied; continue; }
        while (dirent* fd = readdir(fds)) {
            if (!numeric(fd->d_name)) continue;
            const int number = atoi(fd->d_name);
            if (number < 2000) continue; // project image/private-fd range; not user data fds
            char link[144], target[4096];
            snprintf(link, sizeof link, "/proc/%d/fd/%d", pid, number);
            const ssize_t length = readlink(link, target, sizeof target - 1);
            if (length < 0) {
                if (errno == EACCES || errno == EPERM) { ++denied; break; }
                continue;
            }
            target[length] = 0;
            if (const char* name = wanted(target)) {
                printf("%s{\"hostPid\":%d,\"imageFd\":%d,\"image\":\"%s\"}",
                       found++ ? ",\n" : "", pid, number, name);
            }
        }
        closedir(fds);
    }
    closedir(proc);
    printf("],\"examinedSameUid\":%u,\"permissionDenied\":%u,\"candidateCount\":%u,"
           "\"limitation\":\"cached image descriptor is not proof of current guest instruction or service readiness\"}\n",
           examined, denied, found);
    return 0;
}
