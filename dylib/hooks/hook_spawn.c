// Filters the client's DYLD_INSERT_LIBRARIES before launching child processes.
#include "hooks.h"
#include "../util/file.h"
#include "../util/log.h"

#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int   DobbyHook(void *address, void *replace_call, void **origin_call);
extern void *DobbySymbolResolver(const char *image_name, const char *symbol_name);

typedef int (*fn_execve)(const char *path, char *const argv[], char *const envp[]);
typedef int (*fn_posix_spawn)(pid_t *pid, const char *path,
                             const posix_spawn_file_actions_t *fa,
                             const posix_spawnattr_t *attr,
                             char *const argv[], char *const envp[]);

static fn_execve      orig_execve;
static fn_posix_spawn orig_posix_spawn;
static fn_posix_spawn orig_posix_spawnp;

#define NP_INSERT_KEY     "DYLD_INSERT_LIBRARIES="
#define NP_INSERT_KEY_LEN (sizeof(NP_INSERT_KEY) - 1)

// The client re-exec and the CEF Steam Helper use the full client insert.
static int np_target_keeps_insert(const char *path) {
    if (!path)
        return 1;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return strcmp(base, "steam_osx") == 0
        || strcmp(base, "Steam Helper") == 0;
}

static int np_game_id(const char *entry) {
    const char *id;
    if (strncmp(entry, "SteamAppId=", sizeof("SteamAppId=") - 1) == 0)
        id = entry + sizeof("SteamAppId=") - 1;
    else if (strncmp(entry, "SteamGameId=", sizeof("SteamGameId=") - 1) == 0)
        id = entry + sizeof("SteamGameId=") - 1;
    else
        return 0;
    return id[0] >= '1' && id[0] <= '9' && id[strspn(id, "0123456789")] == '\0';
}

static int np_is_overlay(const char *path, size_t len, const char *home) {
    static const char app[] = "/Applications/Steam.app/Contents/MacOS/";
    static const char inner[] = "/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/";
    size_t dir = sizeof(app) - 1;
    if (len <= dir || memcmp(path, app, dir) != 0) {
        size_t home_len = home ? strlen(home) : 0;
        dir = home_len + sizeof(inner) - 1;
        if (!home_len || len <= dir || memcmp(path, home, home_len) != 0 ||
            memcmp(path + home_len, inner, sizeof(inner) - 1) != 0)
            return 0;
    }
    const char *name = path + dir;
    size_t name_len = len - dir;
    return (name_len == sizeof("steamloader.dylib") - 1 &&
            memcmp(name, "steamloader.dylib", name_len) == 0)
        || (name_len == sizeof("gameoverlayrenderer.dylib") - 1 &&
            memcmp(name, "gameoverlayrenderer.dylib", name_len) == 0);
}

// Copy only the overlay components Steam already supplied, preserving their order.
static size_t np_copy_overlay(char *dst, const char *value, const char *home) {
    size_t used = 0;
    while (*value) {
        size_t len = strcspn(value, ":");
        if (np_is_overlay(value, len, home)) {
            if (used) {
                dst[used++] = ':';
            } else {
                memcpy(dst, NP_INSERT_KEY, NP_INSERT_KEY_LEN);
                used = NP_INSERT_KEY_LEN;
            }
            memcpy(dst + used, value, len);
            used += len;
        }
        value += len;
        if (*value)
            value++;
    }
    if (used)
        dst[used++] = '\0';
    return used;
}

static char **np_filter_inserts(char *const envp[]) {
    if (!envp)
        return NULL;

    size_t count = 0, room = 0;
    int game = 0, compat = 0;
    for (; envp[count]; count++) {
        const char *entry = envp[count];
        if (strncmp(entry, NP_INSERT_KEY, NP_INSERT_KEY_LEN) == 0)
            room += strlen(entry) + 1;
        else if (strncmp(entry, "STEAM_COMPAT_DATA_PATH=", sizeof("STEAM_COMPAT_DATA_PATH=") - 1) == 0)
            compat = 1;
        else if (np_game_id(entry))
            game = 1;
    }
    if (!room)
        return NULL;

    // The compat shell builds its overlay separately from STEAM_DYLD_INSERT_LIBRARIES.
    int native_game = game && !compat;
    const char *home = native_game ? np_home_dir() : NULL;
    char **clean = malloc(sizeof(char *) * (count + 1) + (native_game ? room : 0));
    if (!clean) {
        NP_WARN("[spawn] cannot allocate a stripped environment, insert passed through");
        return NULL;
    }

    char *spare = (char *)(clean + count + 1);
    size_t j = 0;
    for (size_t i = 0; i < count; i++) {
        if (strncmp(envp[i], NP_INSERT_KEY, NP_INSERT_KEY_LEN) != 0) {
            clean[j++] = envp[i];
        } else if (native_game) {
            size_t written = np_copy_overlay(spare, envp[i] + NP_INSERT_KEY_LEN, home);
            if (written) {
                clean[j++] = spare;
                spare += written;
            }
        }
    }
    clean[j] = NULL;
    return clean;
}

static int np_hook_execve(const char *path, char *const argv[], char *const envp[]) {
    if (np_target_keeps_insert(path))
        return orig_execve(path, argv, envp);

    char **clean = np_filter_inserts(envp);
    if (!clean)
        return orig_execve(path, argv, envp);

    NP_DBG("[spawn] execve '%s' with filtered inserts", path);
    int rc = orig_execve(path, argv, (char *const *)clean);
    // Only reached when the exec failed, since a successful one replaced this image.
    free(clean);
    return rc;
}

static int np_spawn_filtered(fn_posix_spawn orig, const char *api,
                             pid_t *pid, const char *path,
                             const posix_spawn_file_actions_t *fa,
                             const posix_spawnattr_t *attr,
                             char *const argv[], char *const envp[]) {
    if (np_target_keeps_insert(path))
        return orig(pid, path, fa, attr, argv, envp);

    char **clean = np_filter_inserts(envp);
    if (!clean)
        return orig(pid, path, fa, attr, argv, envp);

    NP_DBG("[spawn] %s '%s' with filtered inserts", api, path);
    int rc = orig(pid, path, fa, attr, argv, (char *const *)clean);
    free(clean);
    return rc;
}

static int np_hook_posix_spawn(pid_t *pid, const char *path,
                               const posix_spawn_file_actions_t *fa,
                               const posix_spawnattr_t *attr,
                               char *const argv[], char *const envp[]) {
    return np_spawn_filtered(orig_posix_spawn, "posix_spawn",
                             pid, path, fa, attr, argv, envp);
}

static int np_hook_posix_spawnp(pid_t *pid, const char *path,
                                const posix_spawn_file_actions_t *fa,
                                const posix_spawnattr_t *attr,
                                char *const argv[], char *const envp[]) {
    return np_spawn_filtered(orig_posix_spawnp, "posix_spawnp",
                             pid, path, fa, attr, argv, envp);
}

static void np_hook_symbol(const char *sym, void *repl, void **orig) {
    void *addr = DobbySymbolResolver("libsystem_kernel.dylib", sym);
    if (!addr)
        addr = DobbySymbolResolver(NULL, sym);
    if (!addr) {
        NP_WARN("[spawn] %s: unresolved, children keep the insert", sym);
        return;
    }

    int rc = DobbyHook(addr, repl, orig);
    if (rc == 0)
        NP_LOG("[spawn] %s: hooked @ %p", sym, addr);
    else
        NP_WARN("[spawn] %s: DobbyHook failed rc=%d, children keep the insert", sym, rc);
}

void np_hooks_spawn_install(void) {
    if (np_hooks_env_lists_label("STEAMGPTK_DISABLE", "spawn")) {
        NP_WARN("[spawn] DISABLED via STEAMGPTK_DISABLE, children keep the insert");
        return;
    }

    np_hook_symbol("execve",       (void *)np_hook_execve,       (void **)&orig_execve);
    np_hook_symbol("posix_spawn",  (void *)np_hook_posix_spawn,  (void **)&orig_posix_spawn);
    np_hook_symbol("posix_spawnp", (void *)np_hook_posix_spawnp, (void **)&orig_posix_spawnp);
}
