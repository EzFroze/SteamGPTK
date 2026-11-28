// The decision is in two static functions, so the unit under test is included rather
// than linked. What matters is which child keeps the insert and which entries survive
// the strip, neither of which needs Dobby or a live client.
#include "../hooks/hook_spawn.c"

#include <stdio.h>

#define CLIENT "/Users/x/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/"
#define LOADER CLIENT "steamloader.dylib"
#define RENDERER CLIENT "gameoverlayrenderer.dylib"
#define APP_RENDERER "/Applications/Steam.app/Contents/MacOS/gameoverlayrenderer.dylib"
#define FORK "/Applications/Steam.app/Contents/MacOS/steamgptk.dylib"

int   np_log_level = 0;
FILE *np_log_file  = NULL;

int DobbyHook(void *address, void *replace_call, void **origin_call) {
    (void)address; (void)replace_call; (void)origin_call;
    return -1;
}

void *DobbySymbolResolver(const char *image_name, const char *symbol_name) {
    (void)image_name; (void)symbol_name;
    return NULL;
}

int np_hooks_env_lists_label(const char *var, const char *label) {
    (void)var; (void)label;
    return 0;
}

static int failures;

static void check(int ok, const char *what) {
    if (!ok) {
        printf("FAIL %s\n", what);
        failures++;
    }
}

static void keeps(const char *path, int want, const char *what) {
    check(np_target_keeps_insert(path) == want, what);
}

// Entries of `got`, in order, against a NULL-terminated expectation.
static void survives(char *const envp[], const char *const want[], const char *what) {
    char **got = np_filter_inserts(envp);
    if (!want) {
        check(got == NULL, what);
        free(got);
        return;
    }
    char *const *entries = got ? got : envp;
    int i = 0;
    for (; want[i] && entries[i]; i++) {
        if (strcmp(want[i], entries[i]) != 0)
            break;
    }
    check(want[i] == NULL && entries[i] == NULL, what);
    free(got);
}

int main(void) {
    if (setenv("HOME", "/Users/x", 1) != 0) return 1;
    // The client's own re-exec is the one child that has to keep the insert, because the
    // hooks install in that process and an exec does not get LSEnvironment.
    keeps("/Applications/Steam.app/Contents/MacOS/steam_osx", 1, "an absolute steam_osx keeps it");
    keeps("/Users/x/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/steam_osx",
          1, "the AppBundle copy of steam_osx keeps it");
    keeps("steam_osx", 1, "a bare steam_osx keeps it");
    keeps(NULL, 1, "an unnamed target keeps it");

    // Everything else is what dyld was killing.
    keeps("/bin/sh", 0, "sh loses it");
    keeps("/bin/bash", 0, "bash loses it");
    keeps("/usr/sbin/lsof", 0, "lsof loses it");
    keeps("/bin/launchctl", 0, "launchctl loses it");
    keeps("/Applications/Steam.app/Contents/MacOS/Steam Helper", 1,
          "the helper keeps it for the webpatch interpose");
    // A prefix match on the directory would hand the insert to every one of these.
    keeps("/Applications/Steam.app/Contents/MacOS/steam_osx_helper", 0,
          "a name starting with steam_osx loses it");

    survives(NULL, NULL, "a null environment is left alone");

    char *plain[] = { (char *)"PATH=/bin", (char *)"HOME=/Users/x", NULL };
    survives(plain, NULL, "an environment without the insert is not copied");

    char *with[] = { (char *)"PATH=/bin",
                     (char *)"DYLD_INSERT_LIBRARIES=/Applications/Steam.app/Contents/MacOS/steamgptk.dylib",
                     (char *)"HOME=/Users/x", NULL };
    const char *without[] = { "PATH=/bin", "HOME=/Users/x", NULL };
    survives(with, without, "the insert is taken out and the rest kept in order");

    char *only[] = { (char *)"DYLD_INSERT_LIBRARIES=/x.dylib", NULL };
    const char *empty[] = { NULL };
    survives(only, empty, "an environment of nothing but the insert comes back empty");

    // The compat tool's run script reads STEAM_DYLD_INSERT_LIBRARIES to build the overlay's
    // insert. A match that was not anchored at the start would eat it and take the overlay
    // out of every game launch.
    char *shim[] = { (char *)"STEAM_DYLD_INSERT_LIBRARIES=/overlay.dylib", NULL };
    survives(shim, NULL, "the overlay's own variable is not the insert");

    // The key has to carry its '=' or a longer name sharing the prefix goes too.
    char *longer[] = { (char *)"DYLD_INSERT_LIBRARIES_EXTRA=/x.dylib", NULL };
    survives(longer, NULL, "a longer name sharing the prefix is not the insert");

    char *twice[] = { (char *)"DYLD_INSERT_LIBRARIES=/a.dylib",
                      (char *)"PATH=/bin",
                      (char *)"DYLD_INSERT_LIBRARIES=/b.dylib", NULL };
    const char *once[] = { "PATH=/bin", NULL };
    survives(twice, once, "every copy of the insert is taken out");

    char *native[] = { "SteamAppId=620",
                       "DYLD_INSERT_LIBRARIES=" FORK ":" LOADER ":" FORK ":" RENDERER ":" FORK,
                       "PATH=/bin", NULL };
    const char *native_want[] = { "SteamAppId=620", "DYLD_INSERT_LIBRARIES=" LOADER ":" RENDERER,
                                  "PATH=/bin", NULL };
    survives(native, native_want, "native games keep Valve's overlay in the original order");

    char *shortcut[] = { "DYLD_INSERT_LIBRARIES=:" RENDERER ":" LOADER ":",
                         "SteamGameId=9223372036888330240", NULL };
    const char *shortcut_want[] = { "DYLD_INSERT_LIBRARIES=" RENDERER ":" LOADER,
                                    "SteamGameId=9223372036888330240", NULL };
    survives(shortcut, shortcut_want, "Steam shortcuts keep the native overlay");

    char *separate[] = { "SteamAppId=620", "DYLD_INSERT_LIBRARIES=" LOADER ":" FORK,
                         "DYLD_INSERT_LIBRARIES=" FORK ":" APP_RENDERER, NULL };
    const char *separate_want[] = { "SteamAppId=620", "DYLD_INSERT_LIBRARIES=" LOADER,
                                    "DYLD_INSERT_LIBRARIES=" APP_RENDERER, NULL };
    survives(separate, separate_want, "separate insert entries retain their own overlay components");

    char *unrelated[] = { "DYLD_INSERT_LIBRARIES=" LOADER ":" RENDERER, NULL };
    survives(unrelated, empty, "an ordinary child loses the insert even if it contains the overlay");

    char *other[] = { "SteamAppId=620", "DYLD_INSERT_LIBRARIES=" LOADER ".bak:steamloader.dylib:"
                      "/tmp/Steam.app/Contents/MacOS/steamloader.dylib:" FORK ":/tmp/another.dylib", NULL };
    const char *id_only[] = { "SteamAppId=620", NULL };
    survives(other, id_only, "unrelated libraries and relative names are removed from native launches");

    char *compat[] = { "DYLD_INSERT_LIBRARIES=" LOADER ":" FORK ":" RENDERER,
                       "SteamAppId=220", "STEAM_DYLD_INSERT_LIBRARIES=" LOADER ":" RENDERER,
                       "STEAM_COMPAT_DATA_PATH=/library/compatdata/220", NULL };
    const char *compat_want[] = { "SteamAppId=220", "STEAM_DYLD_INSERT_LIBRARIES=" LOADER ":" RENDERER,
                                  "STEAM_COMPAT_DATA_PATH=/library/compatdata/220", NULL };
    survives(compat, compat_want, "the compat launcher retains only its separate Steam overlay input");

    if (failures) {
        printf("==> spawn env: %d check(s) failed\n", failures);
        return 1;
    }
    printf("==> spawn env: native games retain the Steam overlay, compat launches strip the insert\n");
    return 0;
}
