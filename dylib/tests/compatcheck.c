// The layout probes read instruction words straight out of the client, and everything else
// reaches it through a function pointer an installer sets. Including the unit rather than
// linking points the probes at synthesised instructions and the pointers at stubs. No Steam.
#include <dlfcn.h>
static void *registration_dlsym(void *, const char *);
#define dlsym registration_dlsym
#include "../feats/compat.c"
#undef dlsym
#include "../hooks/hook_compat.c"
#include <sys/wait.h>

#include <stdio.h>

// Silent, because half of these checks drive paths whose whole job is to refuse and log.
int   np_log_level = -1;
FILE *np_log_file  = NULL;

int np_log_first_hit(const void *anchor, unsigned long tag) {
    (void)anchor; (void)tag;
    return 1;
}

const char *np_home_dir(void) {
    return "/nonexistent";
}

static int failures, ready_notifications;

void np_compatsvc_state_changed(void) {
    ready_notifications++;
}

static void check(int ok, const char *what) {
    if (!ok) {
        printf("FAIL %s\n", what);
        failures++;
    }
}

// A64 encodings the probes look for.
#define NOP 0xD503201Fu
static uint32_t ldr32_x0(uint32_t off, uint32_t rt) { return 0xB9400000u | ((off / 4u) << 10) | rt; }
static uint32_t ldr64(uint32_t base, uint32_t off, uint32_t rt) {
    return 0xF9400000u | ((off / 8u) << 10) | (base << 5) | rt;
}
static uint32_t ldrb(uint32_t base, uint32_t off, uint32_t rt) {
    return 0x39400000u | (off << 10) | (base << 5) | rt;
}
static uint32_t mov_x0(uint32_t rd) { return 0xAA0003E0u | rd; }
static uint32_t cbz(int32_t words, uint32_t rt) {
    return 0x34000000u | (((uint32_t)words & 0x7FFFFu) << 5) | rt;
}

// The gate the probe is handed: the appid load, a branch past it, and the install load
// the branch lands near. Laid out in a fresh buffer so one case cannot feed the next.
#define CODE_WORDS 64
#define GATE_IDX   32
static uint32_t code[CODE_WORDS];

static uintptr_t build_gate(uint32_t appid_off, uint32_t install_off) {
    for (int i = 0; i < CODE_WORDS; i++) code[i] = NOP;
    code[GATE_IDX]     = ldr32_x0(appid_off, 3);
    code[GATE_IDX + 1] = cbz(4, 3);                       // lands on GATE_IDX + 5
    code[GATE_IDX + 5] = ldr64(0, install_off, 4);
    return (uintptr_t)&code[GATE_IDX];
}

// The far-end corroboration: two loads through x21 inside the window the probe scans.
static uint32_t oslist_code[CODE_WORDS];

static uintptr_t build_oslist(uint32_t from_off, uint32_t to_off) {
    for (int i = 0; i < CODE_WORDS; i++) oslist_code[i] = NOP;
    oslist_code[GATE_IDX]     = ldr64(21, from_off, 1);
    oslist_code[GATE_IDX + 1] = ldr64(21, to_off, 2);
    return (uintptr_t)&oslist_code[GATE_IDX];
}

static void probe_cases(void) {
    g_tool_shift = 0;
    check(np_compat_probe_tool_layout(build_gate(0x60, 0x58), 0) == 1,
          "the reference layout probes clean");
    check(g_tool_shift == 0, "the reference layout reports no shift");
    check(np_compat_tool_stride() == COMPAT_TOOL_STRIDE, "an unshifted entry keeps its stride");

    g_tool_shift = 0;
    check(np_compat_probe_tool_layout(build_gate(0x68, 0x60), 0) == 1,
          "a client that grew the entry by 8 probes clean");
    check(np_compat_tool_off(COMPAT_TOOL_APPID_OFF) == 0x68, "appid follows the shift");
    check(np_compat_tool_off(COMPAT_TOOL_INSTALL_OFF) == 0x60, "install follows the shift");
    check(np_compat_tool_off(COMPAT_TOOL_GATE_FLAGS_OFF) == COMPAT_TOOL_GATE_FLAGS_OFF,
          "a field ahead of the insertion point does not follow the shift");
    check(np_compat_tool_stride() == COMPAT_TOOL_STRIDE + 8, "the entry widens by what it moved");

    // A shift already established has to survive a probe that cannot agree with itself,
    // because a half-written layout is worse than the one being replaced.
    g_tool_shift = 8;
    check(np_compat_probe_tool_layout(build_gate(0x68, 0x58), 0) == 0,
          "appid and install disagreeing about the shift is refused");
    check(g_tool_shift == 8, "a refused probe leaves the shift alone");

    g_tool_shift = 0;
    check(np_compat_probe_tool_layout(0, 0) == 0, "no gate is refused");

    for (int i = 0; i < CODE_WORDS; i++) code[i] = NOP;
    check(np_compat_probe_tool_layout((uintptr_t)&code[GATE_IDX], 0) == 0,
          "a gate that is not the appid load is refused");

    uintptr_t gate = build_gate(0x60, 0x58);
    code[GATE_IDX + 1] = NOP;
    check(np_compat_probe_tool_layout(gate, 0) == 0, "an appid load with no branch after it is refused");

    gate = build_gate(0x60, 0x58);
    code[GATE_IDX + 5] = NOP;
    check(np_compat_probe_tool_layout(gate, 0) == 0, "a branch landing on no install load is refused");
}

static void oslist_cases(void) {
    g_tool_shift = 0;
    check(np_compat_probe_tool_layout(build_gate(0x68, 0x60), build_oslist(0x78, 0x80)) == 1,
          "the far end agreeing on the shift probes clean");
    check(g_tool_shift == 8, "agreement at both ends keeps the shift");

    g_tool_shift = 0;
    check(np_compat_probe_tool_layout(build_gate(0x68, 0x60), build_oslist(0x70, 0x78)) == 0,
          "the near fields moving and the oslist not is refused");
    check(g_tool_shift == 0, "a far-end disagreement writes no shift");

    // Whichever order the comparison loads them in, the higher offset is to_oslist.
    g_tool_shift = 0;
    check(np_compat_probe_tool_layout(build_gate(0x68, 0x60), build_oslist(0x80, 0x78)) == 1,
          "the oslist pair is read by offset rather than by load order");
}

static const uint32_t yld_release[] = {
    0xd10243ff, 0xa9036ffc, 0xa90467fa, 0xa9055ff8, 0xa90657f6, 0xa9074ff4, 0xa9087bfd, 0x910203fd,
    0xaa0103f4, 0xaa0003f3, 0xf0007fe8, 0xf9401508, 0xb9400108, 0x340000e8, 0x900077c0, 0x91140c00,
    0x9100a3e2, 0x52800081, 0x9430d72a, 0x14000002, 0xd2800000, 0xaa1403f5, 0xf8440ea8, 0xf90017e0,
};
static const uint32_t yld_beta[] = {
    0xd10243ff, 0xa9036ffc, 0xa90467fa, 0xa9055ff8, 0xa90657f6, 0xa9074ff4, 0xa9087bfd, 0x910203fd,
    0xaa0103f4, 0xaa0003f3, 0xb0008208, 0xf9429d08, 0xb9400108, 0x340000e8, 0xd00079a0, 0x913b3400,
    0x9100a3e2, 0x52800081, 0x9431a16b, 0x14000002, 0xd2800000, 0xaa1403f5, 0xf8448ea8, 0xf90017e0,
};
static void head_shift_cases(void) {
    g_tool_shift = 8;
    g_head_shift = 0;
    check(np_compat_probe_head_shift(yld_release, 24) == 1 && g_head_shift == 0,
          "a client with the name at +0x40 keeps the head in place");
    check(np_compat_tool_off(COMPAT_TOOL_NAME_OFF) == 0x40, "the name stays at +0x40");

    g_tool_shift = 16;
    check(np_compat_probe_head_shift(yld_beta, 24) == 1 && g_head_shift == 8,
          "a client that loads the name from +0x48 moves the head by 8");
    check(np_compat_tool_off(COMPAT_TOOL_NAME_OFF) == 0x48, "the name follows the head");
    check(np_compat_tool_off(COMPAT_TOOL_GATE_FLAGS_OFF) == 0x2c, "the gate flags follow the head");
    check(np_compat_tool_off(COMPAT_TOOL_FLAGS_OFF) == 0x30, "the no-app flag follows the head");
    check(np_compat_tool_off(COMPAT_TOOL_PRIORITY_OFF) == 0x40, "the priority follows the head");
    check(np_compat_tool_off(COMPAT_TOOL_DISPLAY_OFF) == 0x58, "the display name follows the head");
    check(np_compat_tool_off(COMPAT_TOOL_INSTALL_OFF) == 0x68, "install keeps the tail shift");
    check(np_compat_tool_off(0x20) == 0x20, "a field ahead of the head stays");

    g_tool_shift = 0;
    g_head_shift = 0;
    check(np_compat_probe_head_shift(yld_beta, 24) == 0 && g_head_shift == 0,
          "a head that moved further than the tail is refused");

    g_tool_shift = 16;
    check(np_compat_probe_head_shift(yld_beta, 21) == 0 && g_head_shift == 0,
          "no name load is refused");
    check(np_compat_probe_head_shift(NULL, 0) == 0, "no function is refused");
    g_tool_shift = 0;
}

static void enabled_cases(void) {
    g_enabled_off = COMPAT_MANAGER_ENABLED_OFF;

    for (int i = 0; i < CODE_WORDS; i++) code[i] = NOP;
    code[0] = mov_x0(21);
    code[1] = ldrb(21, 0x7C0, 8);
    check(np_compat_probe_enabled_off((uintptr_t)code) == 1, "the enabled flag probes clean");
    check(np_compat_enabled_off() == 0x7C0, "the probed flag offset is what gets reported");

    g_enabled_off = COMPAT_MANAGER_ENABLED_OFF;
    for (int i = 0; i < CODE_WORDS; i++) code[i] = NOP;
    code[0] = mov_x0(21);
    code[1] = ldrb(21, 0x20, 8);
    check(np_compat_probe_enabled_off((uintptr_t)code) == 0,
          "a byte read too early in the object is not taken for the flag");
    check(np_compat_enabled_off() == COMPAT_MANAGER_ENABLED_OFF,
          "a refused flag probe leaves the baseline in place");

    for (int i = 0; i < CODE_WORDS; i++) code[i] = NOP;
    code[0] = ldrb(21, 0x7C0, 8);
    check(np_compat_probe_enabled_off((uintptr_t)code) == 0,
          "a body that never parks this in a register is refused");

    check(np_compat_probe_enabled_off(0) == 0, "no function is refused");
}

// A manager holding `count` entries, the one at `named_slot` carrying the tool name.
static _Alignas(8) uint8_t manager[0x900];
static _Alignas(8) uint8_t entries[COMPAT_MANAGER_TOOLS_MAX * (COMPAT_TOOL_STRIDE + 64)];

static void *build_manager(uint32_t count, int named_slot) {
    memset(manager, 0, sizeof manager);
    memset(entries, 0, sizeof entries);
    *(uint8_t **)(manager + COMPAT_MANAGER_TOOL_ARRAY_OFF) = entries;
    *(uint32_t *)(manager + COMPAT_MANAGER_TOOL_COUNT_OFF) = count;
    if (named_slot >= 0) {
        uint8_t *entry = entries + (size_t)named_slot * np_compat_tool_stride();
        *(const char **)(entry + np_compat_tool_off(COMPAT_TOOL_NAME_OFF)) = TOOL_DIR_NAME;
    }
    return manager;
}

static void manager_cases(void) {
    g_tool_shift = 0;

    void *mgr = build_manager(3, 1);
    void *want = entries + np_compat_tool_stride();
    check(np_compat_registered_tool(mgr) == want, "the entry registered under the tool name is found");

    check(np_compat_registered_tool(build_manager(3, -1)) == NULL,
          "a manager holding no entry of ours reports none");
    check(np_compat_registered_tool(NULL) == NULL, "no manager reports no entry");

    // A count this large means the offset it was read from moved, so the array it
    // describes is not one to walk.
    check(np_compat_registered_tool(build_manager(COMPAT_MANAGER_TOOLS_MAX + 1, 1)) == NULL,
          "a count past the cap is refused rather than walked");
    check(np_compat_registered_tool(build_manager(COMPAT_MANAGER_TOOLS_MAX, -1)) == NULL,
          "a count at the cap is still walked");

    mgr = build_manager(3, 1);
    *(uint8_t **)((uint8_t *)mgr + COMPAT_MANAGER_TOOL_ARRAY_OFF) = NULL;
    check(np_compat_registered_tool(mgr) == NULL, "a manager with no array is refused");

    mgr = build_manager(2, 0);
    *(uintptr_t *)(entries + np_compat_tool_stride() + COMPAT_TOOL_NAME_OFF) = 17;
    check(np_compat_registered_tool(mgr) == NULL, "an unreadable name invalidates the whole array");
    *(uintptr_t *)(entries + np_compat_tool_stride() + COMPAT_TOOL_NAME_OFF) = 0;
    *(uintptr_t *)(entries + COMPAT_TOOL_DISPLAY_OFF) = 17;
    check(np_compat_registered_tool(mgr) == NULL, "an unreadable display label is refused before enumeration");

    // The walk steps by the live stride, so an entry that grew is still found.
    g_tool_shift = 8;
    mgr = build_manager(3, 2);
    check(np_compat_registered_tool(mgr) == entries + 2 * np_compat_tool_stride(),
          "the walk steps by the live stride rather than the baseline");
    g_tool_shift = 0;
}

static uint32_t stub_platforms_value;
static uint32_t stub_platforms(void *mgr, uint32_t appid) {
    (void)mgr; (void)appid;
    return stub_platforms_value;
}

static const char *stub_mapping_entry[3];
static void *stub_find_mapping(void *mgr, uint32_t appid) {
    (void)mgr; (void)appid;
    return stub_mapping_entry;
}

static uint32_t last_priority;
static uint32_t last_appid;
static void stub_set_mapping(void *mgr, uint32_t appid, const char *tool_name,
                             const char *config, uint32_t priority) {
    (void)mgr; (void)tool_name; (void)config;
    last_appid = appid;
    last_priority = priority;
}

static void installed_fn_cases(void) {
    // Nothing installed is the state before the client has given the function up, and
    // every one of these reads as "cannot say" rather than as an answer.
    g_get_valid_platforms = NULL;
    g_find_mapping = NULL;
    check(np_compat_valid_platforms(manager, 7) == 0, "no platforms function reports no platform");
    check(np_compat_would_force(manager, 7) == false, "no platforms function forces nothing");
    check(np_compat_app_mapping(manager, 7) == NULL, "no mapping function reports no mapping");

    np_compat_set_valid_platforms_fn((uintptr_t)stub_platforms);
    stub_platforms_value = COMPAT_PLATFORM_WINDOWS;
    check(np_compat_would_force(manager, 7), "a windows-only app takes the default");

    stub_platforms_value = COMPAT_PLATFORM_WINDOWS | COMPAT_PLATFORM_MACOS;
    check(!np_compat_would_force(manager, 7), "an app with a macOS build is left alone");

    stub_platforms_value = COMPAT_PLATFORM_MACOS;
    check(!np_compat_would_force(manager, 7), "a macOS-only app is left alone");

    stub_platforms_value = COMPAT_PLATFORM_WINDOWS;
    check(!np_compat_would_force(manager, 0), "appid zero is not an app to force");
    check(np_compat_valid_platforms(NULL, 7) == 0, "no manager reports no platform");

    np_compat_set_app_mapping_fn((uintptr_t)stub_find_mapping);
    stub_mapping_entry[0] = "steamgptk-proton";
    check(np_compat_app_mapping(manager, 7) != NULL, "a mapped app reports its entry");
    check(strcmp(np_compat_app_mapping(manager, 7), "steamgptk-proton") == 0,
          "the name in the entry is what comes back");
    check(np_compat_app_mapping(manager, 0) == NULL,
          "appid zero is refused rather than reaching the global entry");

    // An entry naming nothing is how the client holds an app that was taken off tools.
    stub_mapping_entry[0] = "";
    check(np_compat_app_mapping(manager, 7) == NULL, "an empty name reports no mapping");
    stub_mapping_entry[0] = NULL;
    check(np_compat_app_mapping(manager, 7) == NULL, "an entry naming nothing reports no mapping");

    np_compat_set_mapping_fn((uintptr_t)stub_set_mapping);
    last_priority = 0;
    np_compat_map_tool(manager, 7, "steamgptk-proton");
    check(last_appid == 7 && last_priority == COMPAT_MAPPING_PRIORITY_APP,
          "an app mapping outranks the global one");

    last_priority = 0;
    np_compat_map_tool(manager, 0, "steamgptk-proton");
    check(last_appid == 0 && last_priority == COMPAT_MAPPING_PRIORITY_GLOBAL,
          "the global mapping stays under the threshold that skips the platform check");

    last_priority = 0;
    np_compat_map_tool(manager, 7, NULL);
    check(last_priority == 0, "mapping an app to no tool at all reaches the client as nothing");
}

static const uint32_t owned_path_offsets[] = {0x98, 0xA0, 0xA8, 0xD0, 0xD8, 0xE0, 0xE8, 0x118};
static char *temporary_paths[8], *copied_paths[8];
static int freed_paths, register_calls, allocator_missing;

static void steam_free(void *ptr) {
    for (int i = 0; i < 8; i++) {
        if (ptr && temporary_paths[i] == ptr) {
            free(ptr);
            temporary_paths[i] = NULL;
            freed_paths++;
            return;
        }
    }
    check(0, "Steam's allocator receives only an owned path, once");
}

static void *registration_dlsym(void *handle, const char *name) {
    check(handle == RTLD_DEFAULT && !strcmp(name, "Plat_Free"), "resolve the Steam deallocator");
    return allocator_missing ? NULL : (void *)steam_free;
}

static void register_with_paths(void *mgr, void *source) {
    uint32_t head_shift = g_head_shift;
    check(!strcmp(*(const char **)((uint8_t *)source + COMPAT_TOOL_NAME_OFF + head_shift), TOOL_DIR_NAME),
          "registration supplies the free tool name in the client record");
    check(!strcmp(*(const char **)((uint8_t *)source + COMPAT_TOOL_DISPLAY_OFF + head_shift), TOOL_DISPLAY_NAME),
          "registration supplies the free tool display name");
    check(*(uint32_t *)((uint8_t *)source + COMPAT_TOOL_FLAGS_OFF + head_shift) == COMPAT_TOOL_FLAG_NO_APP,
          "a local Wine tool needs no downloaded Steam tool");
    register_calls++;
    *(const char **)(entries + COMPAT_TOOL_NAME_OFF + head_shift) = TOOL_DIR_NAME;
    *(uint32_t *)((uint8_t *)mgr + COMPAT_MANAGER_TOOL_COUNT_OFF) = 1;
    for (int i = 0; i < 8; i++) {
        temporary_paths[i] = strdup("/prefix/steamuser");
        *(char **)((uint8_t *)source + owned_path_offsets[i] + g_tool_shift) = temporary_paths[i];
        // Steam keeps its own copy rather than owning the caller's strings.
        copied_paths[i] = strdup(temporary_paths[i]);
    }
}

static void registration_ownership(void) {
    for (int shift = 0; shift <= 64; shift += 8) {
        for (int missing = 0; missing <= 1; missing++) {
            pid_t child = fork();
            if (child == 0) {
                failures = 0;
                g_tool_shift = shift;
                g_head_shift = shift >= 16 ? 8 : 0;
                allocator_missing = missing;
                build_manager(0, -1);
                np_compat_set_register_fn((uintptr_t)register_with_paths);
                np_compat_register_tool(manager);
                check(register_calls == 1, "register the missing free tool once");
                check(freed_paths == (missing ? 0 : 8), "free each temporary path with Steam's allocator");
                for (int i = 0; i < 8; i++) {
                    check(!strcmp(copied_paths[i], "/prefix/steamuser"), "the manager's path copies survive");
                    free(copied_paths[i]);
                    free(temporary_paths[i]);
                }
                np_compat_register_tool(manager);
                check(register_calls == 1, "repeated compatibility queries do not register again");
                _exit(failures ? 1 : 0);
            }
            int status = 0;
            check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status)
                  && WEXITSTATUS(status) == 0, "registration ownership across client layouts");
        }
    }
}

static void *original_init(void *self, void *arg) {
    (void)self;
    return arg;
}

static void *first_library_lookup(void *self, uint32_t appid) {
    check(np_compat_manager() == self && ((uint8_t *)self)[np_compat_enabled_off()] == 1,
          "the library sees an enabled and registered manager on its first tool lookup");
    return NULL;
}

static void startup_order(void) {
    static uintptr_t real_type, job_type;
    void *mgr = build_manager(1, 0);
    _Alignas(8) uint8_t load_job[sizeof manager] = {0};
    *(uintptr_t *)load_job = (uintptr_t)&job_type;
    *(uintptr_t *)mgr = (uintptr_t)&real_type;
    np_compat_set_client_layout(true, true, (uintptr_t)&real_type);
    g_enabled_off = COMPAT_MANAGER_ENABLED_OFF;
    orig_CCompatManager_Init = (void *)original_init;
    orig_FindToolForTargetApp = (void *)first_library_lookup;
    np_compat_set_register_fn((uintptr_t)register_with_paths);
    np_compat_set_valid_platforms_fn((uintptr_t)stub_platforms);
    stub_platforms_value = COMPAT_PLATFORM_WINDOWS;
    np_compat_set_app_mapping_fn(0);

    // The beta Init signature may be the load job. It has no manager flag.
    check(hook_CCompatManager_Init(load_job, mgr) == mgr && !load_job[g_enabled_off],
          "a load job returns normally and its memory is preserved");
    check(!((uint8_t *)mgr)[g_enabled_off],
          "a native getter preceding any verified manager callback still sees the initial value");
    check(np_compat_manager() == NULL && !ready_notifications,
          "Properties can request the tool list before library initialization");

    check(hook_FindToolForTargetApp(mgr, 220) == entries,
          "a Windows game's first ordinary library lookup resolves the on-disk SteamGPTK manifest");
    check(ready_notifications == 1 && !register_calls,
          "the open selector is invalidated once and the manifest is not duplicated");
    stub_platforms_value |= COMPAT_PLATFORM_MACOS;
    check(hook_FindToolForTargetApp(mgr, 220) == NULL && ready_notifications == 1,
          "a native Mac game keeps its default and the next lookup does not invalidate again");
    ((uint8_t *)mgr)[g_enabled_off] = 0;
    check(hook_CCompatManager_Init(mgr, NULL) == NULL && ((uint8_t *)mgr)[g_enabled_off],
          "manager initialization enables the verified manager itself");
}

int main(void) {
    probe_cases();
    oslist_cases();
    head_shift_cases();
    enabled_cases();
    np_compat_set_client_layout(true, true, 0);
    manager_cases();
    installed_fn_cases();
    registration_ownership();
    startup_order();

    if (failures) {
        printf("==> compat: %d check(s) failed\n", failures);
        return 1;
    }
    printf("==> compat: layout probes hold, the tool array walk is bounded, "
           "installed functions answer\n");
    return 0;
}
