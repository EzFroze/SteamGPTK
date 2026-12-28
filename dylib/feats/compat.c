// Compatibility tool support
#include "compat.h"
#include "../util/log.h"
#include "../util/file.h"
#include "../util/a64.h"
#include "../util/ptr.h"
#include "../resolver/anchor.h"
#include "../core/macho.h"

#include <dlfcn.h>
#include <mach/mach_vm.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// The client maps Cloud's Windows path roots into the compat prefix only when
// the tool's name contains "proton" so without a match every AutoCloud rule silently
// skips the app.
#define TOOL_DIR_NAME "steamgptk-proton"
#define TOOL_DISPLAY_NAME "SteamGPTK (Wine / GPTK)"

#define COMPAT_MANAGER_ENABLED_OFF  0x7B0
#define COMPAT_TOOL_STRIDE          0x130
#define COMPAT_TOOL_FLAGS_OFF       0x28  // bit 0: tool needs no downloaded app
#define COMPAT_TOOL_FLAG_NO_APP     0x1
#define COMPAT_TOOL_FROM_OSLIST_OFF 0x70
#define COMPAT_TOOL_TO_OSLIST_OFF   0x78

#define COMPAT_MAPPING_PRIORITY_GLOBAL 75
#define COMPAT_MAPPING_PRIORITY_APP    250

static const char TOOL_MANIFEST[] =
    "\"manifest\"\n"
    "{\n"
    "  \"version\" \"2\"\n"
    "  \"commandline\" \"/run %verb%\"\n"
    "}\n";

// Steam's compatibilitytools.d scanner registers a tool when this file is present
// in the tool subdirectory. install_path is "." because the manifest lives inside
// the tool directory. to_oslist is macos
static const char TOOL_DECLARATION[] =
    "\"compatibilitytools\"\n"
    "{\n"
    "  \"compat_tools\"\n"
    "  {\n"
    "    \"" TOOL_DIR_NAME "\"\n"
    "    {\n"
    "      \"install_path\" \".\"\n"
    "      \"display_name\" \"" TOOL_DISPLAY_NAME "\"\n"
    "      \"from_oslist\" \"windows\"\n"
    "      \"to_oslist\" \"macos\"\n"
    "    }\n"
    "  }\n"
    "}\n";

#include "compat_run.h"  // RUN_SCRIPT, generated from compat_run.sh

static int write_file(const char *path, const char *content, int executable) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs(content, f);
    int err = fclose(f);
    if (executable)
        chmod(path, 0755);
    return err ? -1 : 0;
}

static int ensure_dir(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0)
        return S_ISDIR(st.st_mode) ? 0 : -1;
    return mkdir(path, 0755);
}

static int32_t g_tool_shift, g_head_shift;

// LDR Wt,[X0,#imm]. Writes the byte offset and destination register.
static int ldr32_from_x0(uint32_t w, uint32_t *off, uint32_t *rt) {
    if ((w & 0xFFC003E0u) != 0xB9400000u) return 0;
    *rt  = w & 0x1Fu;
    *off = ((w >> 10) & 0xFFFu) * 4u;
    return 1;
}

// LDR Xt,[Xn,#imm] for a named base register.
static int ldr64_from(uint32_t w, uint32_t base, uint32_t *off) {
    if ((w & 0xFFC00000u) != 0xF9400000u) return 0;
    if (((w >> 5) & 0x1Fu) != base) return 0;
    *off = ((w >> 10) & 0xFFFu) * 8u;
    return 1;
}

static int ldr64_from_x0(uint32_t w, uint32_t *off) {
    return ldr64_from(w, 0, off);
}

// LDRB Wt,[Xn,#imm] for a named base register.
static int ldrb_from(uint32_t w, uint32_t base, uint32_t *off) {
    if ((w & 0xFFC00000u) != 0x39400000u) return 0;
    if (((w >> 5) & 0x1Fu) != base) return 0;
    *off = (w >> 10) & 0xFFFu;
    return 1;
}

// MOV Xd,X0, which assembles as ORR Xd,XZR,X0. Writes the destination register.
static int mov_from_x0(uint32_t w, uint32_t *rd) {
    if ((w & 0xFFFFFFE0u) != 0xAA0003E0u) return 0;
    *rd = w & 0x1Fu;
    return 1;
}

// CBZ Wt. Writes the branch target.
static int cbz32(uintptr_t pc, uint32_t w, uint32_t rt, uintptr_t *target) {
    if ((w & 0xFF000000u) != 0x34000000u) return 0;
    if ((w & 0x1Fu) != rt) return 0;
    int32_t imm = (int32_t)((w >> 5) & 0x7FFFFu);
    imm = (imm << 13) >> 13;
    *target = pc + (uintptr_t)(imm * 4);
    return 1;
}

// The oslist gate compares both oslist strings, so its two loads sit at the far
// end of the struct and corroborate a shift derived at the near end. The base
// register is whatever the compiler picked, so a build that stops using the one
// seen here yields nothing and the shift stands on the near-end pair alone.
// Returns the number of offsets written.
static int probe_oslist_offsets(uintptr_t oslist_gate, uint32_t base,
                                uint32_t *from_off, uint32_t *to_off) {
    if (!oslist_gate) return 0;

    uint32_t seen[2];
    int n = 0;
    for (uintptr_t pc = oslist_gate - 0x40; pc <= oslist_gate + 0x20; pc += 4) {
        uint32_t off;
        if (!ldr64_from(*(const uint32_t *)pc, base, &off)) continue;
        if (n > 0 && seen[0] == off) continue;
        if (n > 1 && seen[1] == off) continue;
        if (n == 2) return 0;
        seen[n++] = off;
    }
    if (n != 2) return 0;

    // to_oslist sits above from_oslist in the struct, whichever order the
    // comparison happens to load them in.
    *to_off   = seen[0] > seen[1] ? seen[0] : seen[1];
    *from_off = seen[0] > seen[1] ? seen[1] : seen[0];
    return 2;
}

int np_compat_probe_tool_layout(uintptr_t appid_gate, uintptr_t oslist_gate) {
    if (!appid_gate) return 0;

    uint32_t appid_off, rt;
    if (!ldr32_from_x0(*(const uint32_t *)appid_gate, &appid_off, &rt)) {
        NP_WARN("np_compat_probe_tool_layout: 0x%lx is not the appid load",
                (unsigned long)appid_gate);
        return 0;
    }

    uintptr_t local_path;
    if (!cbz32(appid_gate + 4, *(const uint32_t *)(appid_gate + 4), rt, &local_path)) {
        NP_WARN("np_compat_probe_tool_layout: no appid branch after 0x%lx",
                (unsigned long)appid_gate);
        return 0;
    }

    // The install field is the first thing the local path wants, within a few
    // instructions of the branch landing.
    uint32_t install_off = 0;
    for (uintptr_t pc = local_path; pc < local_path + 0x20; pc += 4) {
        if (ldr64_from_x0(*(const uint32_t *)pc, &install_off)) break;
    }
    if (!install_off) {
        NP_WARN("np_compat_probe_tool_layout: no install load at 0x%lx",
                (unsigned long)local_path);
        return 0;
    }

    int32_t by_appid   = (int32_t)appid_off   - COMPAT_TOOL_APPID_OFF;
    int32_t by_install = (int32_t)install_off - COMPAT_TOOL_INSTALL_OFF;
    if (by_appid != by_install) {
        NP_ERR("np_compat_probe_tool_layout: appid moved %+d but install moved %+d; "
               "the tool layout no longer shifts as one block",
               by_appid, by_install);
        return 0;
    }

    // COMPAT_TOOL_TO_OSLIST_OFF is the highest field written into a registration,
    // so agreement there means the shift holds across every field in use rather
    // than only the two it was read from.
    uint32_t from_off = 0, to_off = 0;
    if (probe_oslist_offsets(oslist_gate, 21, &from_off, &to_off) == 2) {
        int32_t by_from = (int32_t)from_off - COMPAT_TOOL_FROM_OSLIST_OFF;
        int32_t by_to   = (int32_t)to_off   - COMPAT_TOOL_TO_OSLIST_OFF;
        if (by_from != by_appid || by_to != by_appid) {
            NP_ERR("np_compat_probe_tool_layout: near fields moved %+d but oslist "
                   "moved %+d/%+d; the tool layout no longer shifts as one block",
                   by_appid, by_from, by_to);
            return 0;
        }
        NP_DBG("np_compat_probe_tool_layout: oslist offsets 0x%x/0x%x agree on %+d",
               from_off, to_off, by_appid);
    }

    if (by_appid < 0 || by_appid > 64 || by_appid % 8) {
        NP_ERR("np_compat_probe_tool_layout: unsupported tool growth of %d bytes", by_appid);
        return 0;
    }
    g_tool_shift = by_appid;
    if (g_tool_shift)
        NP_LOG("np_compat_probe_tool_layout: tool fields from install onward are "
               "%+d from the baseline (appid 0x%x, install 0x%x)",
               g_tool_shift, appid_off, install_off);
    return 1;
}

// The manager is a much larger object than a tool entry and grows in the middle,
// so a single distance does not describe it the way one does for the tool tail:
// the tool array and its count sit below the growth and do not move, while the
// enabled flag sits above it and does. Reading the flag's own offset back keeps
// the two independent.
static uint32_t g_enabled_off = COMPAT_MANAGER_ENABLED_OFF;

int np_compat_probe_enabled_off(uintptr_t bis_enabled) {
    if (!bis_enabled) return 0;

    // this arrives in X0 and is parked in a callee-saved register before the
    // profiling call clobbers it, so the flag is read through that register.
    uint32_t base = 0;
    int have_base = 0;
    for (uintptr_t pc = bis_enabled; pc < bis_enabled + 0x40; pc += 4) {
        if (mov_from_x0(*(const uint32_t *)pc, &base)) { have_base = 1; break; }
    }
    if (!have_base) {
        NP_WARN("np_compat_probe_enabled_off: this is never parked in a register "
                "at 0x%lx", (unsigned long)bis_enabled);
        return 0;
    }

    // The flag is the first thing the body tests, ahead of any other byte read
    // through that register.
    uint32_t off = 0;
    int found = 0;
    for (uintptr_t pc = bis_enabled; pc < bis_enabled + 0x80; pc += 4) {
        if (ldrb_from(*(const uint32_t *)pc, base, &off)) { found = 1; break; }
    }
    if (!found) {
        NP_WARN("np_compat_probe_enabled_off: no flag load through x%u at 0x%lx",
                base, (unsigned long)bis_enabled);
        return 0;
    }

    // A tiny offset would mean the match landed on some unrelated early byte
    // read rather than on the flag, which sits far into the object.
    if (off < 0x100) {
        NP_ERR("np_compat_probe_enabled_off: 0x%x is too low to be the enabled "
               "flag; refusing to write it", off);
        return 0;
    }

    if (off != g_enabled_off)
        NP_LOG("np_compat_probe_enabled_off: enabled flag at 0x%x, %+d from the "
               "baseline", off, (int32_t)off - COMPAT_MANAGER_ENABLED_OFF);
    g_enabled_off = off;
    return 1;
}

uint32_t np_compat_enabled_off(void) {
    return g_enabled_off;
}

uint32_t np_compat_tool_off(uint32_t reference_off) {
    if (reference_off < COMPAT_TOOL_GATE_FLAGS_OFF) return reference_off;
    if (reference_off < COMPAT_TOOL_INSTALL_OFF) return reference_off + g_head_shift;
    return (uint32_t)((int32_t)reference_off + g_tool_shift);
}

// LDR Xt,[Xn,#imm] or LDR Xt,[Xn,#imm]!. Writes the base register and the offset.
static int ldr64_any(uint32_t w, uint32_t *base, int32_t *off) {
    if ((w & 0xFFC00000u) == 0xF9400000u) {
        *base = (w >> 5) & 0x1Fu;
        *off = (int32_t)(((w >> 10) & 0xFFFu) * 8u);
        return 1;
    }
    if ((w & 0xFFE00C00u) == 0xF8400C00u) {
        int32_t imm = (int32_t)((w >> 12) & 0x1FFu);
        *base = (w >> 5) & 0x1Fu;
        *off = imm & 0x100 ? imm - 0x200 : imm;
        return 1;
    }
    return 0;
}

// Follow the registration function's tool argument up to its first name read.
// The release and beta layouts put that read at different offsets (cfad0ba).
int np_compat_probe_head_shift(const uint32_t *code, size_t words) {
    if (!code) return 0;

    uint32_t holds = 1u << 1;
    for (size_t i = 0; i < words && i < 64; i++) {
        uint32_t w = code[i], base;
        int32_t off;
        if ((w & 0xFFE0FFE0u) == 0xAA0003E0u) {
            uint32_t rd = w & 0x1Fu, rm = (w >> 16) & 0x1Fu;
            holds = (holds & ~(1u << rd)) | ((holds >> rm & 1u) << rd);
            continue;
        }
        if ((w & 0xFC000000u) == 0x94000000u || (w & 0xFFFFFC1Fu) == 0xD63F0000u) {
            holds &= ~0x7FFFFu;
            continue;
        }
        if ((w & 0x7F800000u) == 0x52800000u || (w & 0x7F800000u) == 0x12800000u) {
            holds &= ~(1u << (w & 0x1Fu));
            continue;
        }
        if (!ldr64_any(w, &base, &off) || !(holds >> base & 1u)) continue;

        int32_t shift = off - COMPAT_TOOL_NAME_OFF;
        if (shift < 0 || shift % 8 || shift > g_tool_shift) {
            NP_ERR("np_compat_probe_head_shift: the name loads from +0x%x, which leaves the "
                   "head %+d against a tail of %+d", (unsigned)off, shift, g_tool_shift);
            return 0;
        }
        g_head_shift = shift;
        if (shift)
            NP_LOG("np_compat_probe_head_shift: tool fields from +0x%x to install are %+d "
                   "from the baseline (name 0x%x)", COMPAT_TOOL_GATE_FLAGS_OFF, shift, (unsigned)off);
        return 1;
    }
    NP_WARN("np_compat_probe_head_shift: no name load from the tool in 0x%lx",
            (unsigned long)code);
    return 0;
}

size_t np_compat_tool_stride(void) {
    return (size_t)((int32_t)COMPAT_TOOL_STRIDE + g_tool_shift);
}

// The compatibility tool needs to go in the folder Steam normally (on Linux)
// scans for compatibility tools. So the tool is shoved into
// ~/Library/Application Support/Steam/compatibilitytools.d and
// STEAM_EXTRA_COMPAT_TOOLS_PATHS points there.
void np_compat_export_tools_path(void) {
    const char *home = np_home_dir();
    if (!home) return;
    if (getenv("STEAM_EXTRA_COMPAT_TOOLS_PATHS")) return;

    char tools_dir[512];
    snprintf(tools_dir, sizeof(tools_dir),
             "%s/Library/Application Support/Steam/compatibilitytools.d", home);

    setenv("STEAM_EXTRA_COMPAT_TOOLS_PATHS", tools_dir, 1);
    NP_LOG("np_compat_export_tools_path: set STEAM_EXTRA_COMPAT_TOOLS_PATHS=%s",
           tools_dir);
}

int np_compat_ensure_tool_manifest(void) {
    const char *home = np_home_dir();
    if (!home) return -1;

    char tools_dir[512];
    snprintf(tools_dir, sizeof(tools_dir),
             "%s/Library/Application Support/Steam/compatibilitytools.d", home);

    if (ensure_dir(tools_dir) != 0) {
        NP_WARN("np_compat_ensure_tool_manifest: cannot create %s", tools_dir);
        return -1;
    }

    char tool_dir[512];
    snprintf(tool_dir, sizeof(tool_dir), "%s/%s", tools_dir, TOOL_DIR_NAME);

    if (ensure_dir(tool_dir) != 0) {
        NP_WARN("np_compat_ensure_tool_manifest: cannot create %s", tool_dir);
        return -1;
    }

    char path[512];
    int wrote = 0;

    // Rewritten every launch so field changes take effect. A rescan replaces it in
    // place rather than adding a second copy.
    snprintf(path, sizeof(path), "%s/compatibilitytool.vdf", tool_dir);
    if (write_file(path, TOOL_DECLARATION, 0) == 0) wrote++;
    else NP_WARN("np_compat_ensure_tool_manifest: failed to write %s", path);

    snprintf(path, sizeof(path), "%s/toolmanifest.vdf", tool_dir);
    if (access(path, F_OK) != 0) {
        if (write_file(path, TOOL_MANIFEST, 0) == 0) wrote++;
        else NP_WARN("np_compat_ensure_tool_manifest: failed to write %s", path);
    }

    // The run script is the shim this project owns and updates, so rewrite it
    // every launch rather than leaving a stale copy behind.
    snprintf(path, sizeof(path), "%s/run", tool_dir);
    if (write_file(path, RUN_SCRIPT, 1) == 0) wrote++;
    else NP_WARN("np_compat_ensure_tool_manifest: failed to write %s", path);

    if (wrote > 0)
        NP_LOG("np_compat_ensure_tool_manifest: wrote %d file(s) to %s", wrote, tool_dir);

    return 0;
}

const char *np_compat_tool_dir(void) {
    static char dir[512];
    static int resolved = 0;

    if (resolved)
        return dir[0] ? dir : NULL;

    resolved = 1;

    const char *home = np_home_dir();
    if (!home) {
        dir[0] = '\0';
        return NULL;
    }

    snprintf(dir, sizeof(dir),
             "%s/Library/Application Support/Steam/compatibilitytools.d/%s",
             home, TOOL_DIR_NAME);
    return dir;
}

const char *np_compat_tool_commandline(void) {
    return "/run %verb%";
}

static bool g_tool_layout_known, g_flag_known;
static uintptr_t g_manager_type;

void np_compat_set_client_layout(bool tools, bool enabled, uintptr_t manager_type) {
    g_tool_layout_known = tools;
    g_flag_known = enabled;
    g_manager_type = manager_type;
}

bool np_compat_tool_layout_known(void) { return g_tool_layout_known; }

bool np_compat_is_manager(const void *self) {
    return self && g_manager_type && *(const uintptr_t *)self == g_manager_type;
}

void np_compat_force_enable(void *compat_mgr) {
    if (!compat_mgr || !g_flag_known) return;

    uint8_t *base = (uint8_t *)compat_mgr;
    uint32_t off = np_compat_enabled_off();
    uint8_t prev = base[off];
    base[off] = 1;

    // Steam polls compat state frequently. Only log the one transition.
    if (!prev)
        NP_LOG("np_compat_force_enable: compat layer force-enabled (this+0x%X: 0 -> 1)",
               off);
}

#define MANAGER_TYPE "14CCompatManager"

static uint64_t enabled_getter(void *compat_mgr) {
    static const char once = 0;
    if (np_log_first_hit(&once, 0))
        NP_LOG("np_compat_bind_manager: first enabled query, the flag was %u",
               ((const uint8_t *)compat_mgr)[np_compat_enabled_off()]);
    np_compat_force_enable(compat_mgr);
    return 1;
}

// LDRB W0,[X0,#flag] then RET.
static int is_enabled_getter(uintptr_t fn) {
    const uint32_t *w = (const uint32_t *)fn;
    return w[0] == (0x39400000u | (np_compat_enabled_off() << 10)) && w[1] == 0xD65F03C0u;
}

static int write_slot(uintptr_t *slot, uintptr_t value) {
    vm_address_t addr = (vm_address_t)slot;
    vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (vm_region_64(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                     (vm_region_info_t)&info, &count, &object) != KERN_SUCCESS)
        return 0;
    size_t page_size = (size_t)getpagesize();
    void *page = (void *)((uintptr_t)slot & ~(uintptr_t)(page_size - 1));
    if (mprotect(page, page_size, PROT_READ | PROT_WRITE) != 0)
        return 0;
    *slot = value;
    if (!(info.protection & VM_PROT_WRITE))
        mprotect(page, page_size, PROT_READ);
    return 1;
}

int np_compat_bind_manager(const struct mach_header_64 *mh, intptr_t slide,
                           uintptr_t bis_enabled) {
    uintptr_t text = 0;
    size_t text_sz = 0;
    if (!g_flag_known || !mh || !bis_enabled ||
        np_get_section_containing(mh, slide, bis_enabled, &text, &text_sz) != 0)
        return 0;
    uintptr_t vptr = np_rtti_vptr(mh, slide, text, text_sz, MANAGER_TYPE);
    if (!vptr) {
        NP_WARN("np_compat_bind_manager: no %s vtable", MANAGER_TYPE);
        return 0;
    }
    g_manager_type = vptr;

    // Post-logon calls slot 0 once and skips the compat pass on a 0.
    uintptr_t *slot = (uintptr_t *)vptr;
    uintptr_t fn = *slot;
    if (fn < text || text_sz < 2 * sizeof(uint32_t) ||
        fn - text > text_sz - 2 * sizeof(uint32_t) || !is_enabled_getter(fn)) {
        NP_WARN("np_compat_bind_manager: the first virtual at 0x%lx does not read the "
                "enabled flag at 0x%x, leaving it alone", (unsigned long)fn,
                np_compat_enabled_off());
        return 0;
    }
    if (!write_slot(slot, (uintptr_t)enabled_getter)) {
        NP_WARN("np_compat_bind_manager: the vtable at 0x%lx cannot be written",
                (unsigned long)vptr);
        return 0;
    }
    NP_LOG("np_compat_bind_manager: enabled query answered here from now on "
           "(vtable 0x%lx, flag 0x%x)", (unsigned long)vptr, np_compat_enabled_off());
    return 1;
}

typedef uint32_t (*fn_GetValidPlatforms)(void *compat_mgr, uint32_t appid);
static fn_GetValidPlatforms g_get_valid_platforms;

void np_compat_set_valid_platforms_fn(uintptr_t get_valid_platforms) {
    g_get_valid_platforms = (fn_GetValidPlatforms)get_valid_platforms;
}

uint32_t np_compat_valid_platforms(void *compat_mgr, uint32_t appid) {
    if (!g_get_valid_platforms || !compat_mgr)
        return 0;
    return g_get_valid_platforms(compat_mgr, appid);
}

typedef uint32_t (*fn_HasOSDepot)(void *depots, void *app, const char *os);
typedef void     (*fn_AddOS)(void *app, const char *os);

static struct {
    fn_HasOSDepot has_depot;
    fn_AddOS      add_os;
    uint32_t      mgr_reg, app_reg, appid_reg, bits_reg, depots_ptr_off, depots_off;
} g_join;

// Borrowed from Steam's Linux rule: GetValidPlatforms adds macOS when an app lists only other systems but ships a macOS depot.
uintptr_t np_compat_probe_platform_join(uintptr_t get_valid_platforms) {
    memset(&g_join, 0, sizeof g_join);
    if (!get_valid_platforms) return 0;
    const uintptr_t fn = get_valid_platforms;
    const uint32_t *w = (const uint32_t *)fn;

    int end = 0;
    while (end < 0x100 && w[end] != 0xD65F03C0u) end++;
    if (end == 0x100) {
        NP_WARN("np_compat_probe_platform_join: no RET in 0x%lx", (unsigned long)fn);
        return 0;
    }

    uint32_t appid_reg = 32;
    for (int i = 0; i < 12 && i < end && appid_reg == 32; i++) {
        uint32_t rd, rm;
        if (a64_mov(w[i], &rd, &rm) && rm == 1) appid_reg = rd;
    }

    int found = 0;
    uintptr_t join = 0;
    __typeof__(g_join) pick = {0};
    for (int i = 8; i < end; i++) {
        uint32_t rd = w[i] & 0x1Fu, rn = (w[i] >> 5) & 0x1Fu;
        if ((w[i] & 0xFFFFFC00u) != 0x321D0000u || rn != rd) continue;
        const uintptr_t at = fn + 4u * (uint32_t)(i + 1);

        uintptr_t add_os;
        uint32_t add_arg, app_reg;
        if (!a64_bl(fn + 4u * (uint32_t)(i - 1), w[i - 1], &add_os) ||
            !a64_mov(w[i - 2], &add_arg, &app_reg) || add_arg != 0)
            continue;

        uintptr_t has_depot = 0;
        int depot_bl = 0;
        uint32_t mgr_reg = 32, ptr_off = 0, off = 0;
        for (int j = i - 3; j > 6 && j > i - 24 && !has_depot; j--) {
            uintptr_t target;
            if (!a64_bl(fn + 4u * (uint32_t)j, w[j], &target)) continue;
            uint32_t base = 32, index = 32, app_arg = 32;
            mgr_reg = 32; ptr_off = 0; off = 0;
            for (int k = j - 1; k >= j - 6 && k >= 0; k--) {
                uint32_t a, b, c;
                uintptr_t t;
                if (a64_bl(fn + 4u * (uint32_t)k, w[k], &t)) break;
                if (a64_mov(w[k], &a, &b) && a == 1) app_arg = b;
                else if (a64_add_reg(w[k], &a, &b, &c) && a == 0) { base = b; index = c; }
                else if (a64_movz32(w[k], &a, &b) && a == index) off = b;
                else if (a64_ldr_uimm(w[k], 1, &b, &a, &c) && a == base) { mgr_reg = b; ptr_off = c; }
            }
            if (app_arg == app_reg && mgr_reg != 32 && ptr_off && off) {
                has_depot = target;
                depot_bl = j;
            }
        }
        if (!has_depot) continue;

        uint32_t rt;
        uintptr_t to;
        if (!a64_cbz(fn + 4u * (uint32_t)(depot_bl + 1), w[depot_bl + 1], &rt, &to) ||
            (w[depot_bl + 1] & 0x01000000u) || rt != 0 || to != at)
            continue;
        int skips = 0;
        for (int k = 0; k < depot_bl && !skips; k++) {
            uint32_t r, bit;
            skips = a64_tbz(w[k], &r, &bit) && bit == 3 && a64_tbz_target(fn + 4u * (uint32_t)k, w[k]) == at;
        }
        if (!skips || !a64_callee_saved(mgr_reg) || !a64_callee_saved(app_reg) ||
            !a64_callee_saved(rd))
            continue;

        found++;
        join = at;
        pick.has_depot      = (fn_HasOSDepot)has_depot;
        pick.add_os         = (fn_AddOS)add_os;
        pick.mgr_reg        = mgr_reg;
        pick.app_reg        = app_reg;
        pick.appid_reg      = a64_callee_saved(appid_reg) ? appid_reg : 32;
        pick.bits_reg       = rd;
        pick.depots_ptr_off = ptr_off;
        pick.depots_off     = off;
    }
    if (found != 1) {
        NP_WARN("np_compat_probe_platform_join: %d linux depot block(s) in 0x%lx, leaving macos alone",
                found, (unsigned long)fn);
        return 0;
    }
    g_join = pick;
    NP_LOG("np_compat_probe_platform_join: macos depot check at 0x%lx", (unsigned long)join);
    return join;
}

void np_compat_platform_join(uint64_t *x) {
    if (!g_join.has_depot || !x) return;
    uint32_t bits = (uint32_t)x[g_join.bits_reg];
    if (bits & COMPAT_PLATFORM_MACOS) return;
    uint64_t mgr = x[g_join.mgr_reg];
    void *app = (void *)(uintptr_t)x[g_join.app_reg];
    if (!np_plausible_ptr(mgr) || !app) return;
    uint64_t depots = *(const uint64_t *)(uintptr_t)(mgr + g_join.depots_ptr_off);
    if (!np_plausible_ptr(depots)) return;
    if (!g_join.has_depot((void *)(uintptr_t)(depots + g_join.depots_off), app, "macos")) return;
    g_join.add_os(app, "macos");
    x[g_join.bits_reg] = bits | COMPAT_PLATFORM_MACOS;
    NP_LOG("np_compat_platform_join: app %u ships a macos depot without listing macos, "
           "adding it", g_join.appid_reg < 29 ? (uint32_t)x[g_join.appid_reg] : 0u);
}

typedef void *(*fn_FindToolForTargetApp)(void *compat_mgr, uint32_t appid);
static fn_FindToolForTargetApp g_find_tool_for_app;

void np_compat_set_find_tool_fn(uintptr_t find_tool_for_target_app) {
    g_find_tool_for_app = (fn_FindToolForTargetApp)find_tool_for_target_app;
}

void *np_compat_tool_for_app(void *compat_mgr, uint32_t appid) {
    if (!g_find_tool_for_app || !compat_mgr)
        return NULL;
    return g_find_tool_for_app(compat_mgr, appid);
}

bool np_compat_resolves_no_tool(void *compat_mgr, uint32_t appid) {
    return g_find_tool_for_app && compat_mgr && appid && !g_find_tool_for_app(compat_mgr, appid);
}

// The config argument is a tool-specific string the dropdown has no way to set, and
// the client passes it empty from its own handler.
static fn_FindToolForTargetApp g_chosen_tool;

void np_compat_set_chosen_tool_fn(uintptr_t find_tool_for_target_app) {
    g_chosen_tool = (fn_FindToolForTargetApp)find_tool_for_target_app;
}

void *np_compat_chosen_tool(void *compat_mgr, uint32_t appid) {
    if (!g_chosen_tool || !compat_mgr)
        return NULL;
    return g_chosen_tool(compat_mgr, appid);
}

bool np_compat_would_force(void *compat_mgr, uint32_t appid) {
    if (!compat_mgr || !appid)
        return false;
    uint32_t platforms = np_compat_valid_platforms(compat_mgr, appid);
    return (platforms & COMPAT_PLATFORM_WINDOWS) && !(platforms & COMPAT_PLATFORM_MACOS);
}

typedef void *(*fn_FindMapping)(void *compat_mgr, uint32_t appid);
static fn_FindMapping g_find_mapping;

void np_compat_set_app_mapping_fn(uintptr_t find_mapping) {
    g_find_mapping = (fn_FindMapping)find_mapping;
}

// { const char *name; const char *config; int32_t priority }, owned by the client.
static const char *mapping_name(const void *mapping) {
    const char *const *entry = (const char *const *)mapping;
    if (!entry || !entry[0] || !entry[0][0])
        return NULL;
    return entry[0];
}

const char *np_compat_app_mapping(void *compat_mgr, uint32_t appid) {
    if (!g_find_mapping || !compat_mgr || !appid)
        return NULL;
    return mapping_name(g_find_mapping(compat_mgr, appid));
}

static fn_FindMapping g_get_wildcard;

void np_compat_set_wildcard_fn(uintptr_t get_wildcard_mapping) {
    g_get_wildcard = (fn_FindMapping)get_wildcard_mapping;
}

const char *np_compat_wildcard_mapping(void *compat_mgr, uint32_t appid) {
    if (!g_get_wildcard || !compat_mgr || !appid)
        return NULL;
    return mapping_name(g_get_wildcard(compat_mgr, appid));
}

typedef void (*fn_SetCompatToolMapping)(void *compat_mgr, uint32_t appid,
                                        const char *tool_name, const char *config,
                                        uint32_t priority);
static fn_SetCompatToolMapping g_set_mapping;

void np_compat_set_mapping_fn(uintptr_t set_compat_tool_mapping) {
    g_set_mapping = (fn_SetCompatToolMapping)set_compat_tool_mapping;
}

void np_compat_map_tool(void *compat_mgr, uint32_t appid, const char *tool_name) {
    if (!g_set_mapping || !compat_mgr || !tool_name) {
        NP_ERR("np_compat_map_tool: app %u cannot be mapped to %s", appid,
               tool_name ? tool_name : "no tool");
        return;
    }
    g_set_mapping(compat_mgr, appid, tool_name, "",
                  appid ? COMPAT_MAPPING_PRIORITY_APP
                        : COMPAT_MAPPING_PRIORITY_GLOBAL);
}

typedef void (*fn_YldRegisterTool)(void *compat_mgr, void *tool);
static fn_YldRegisterTool g_yld_register_tool;
typedef void (*fn_PlatFree)(void *ptr);
static fn_PlatFree g_free_tool_path;

void np_compat_set_register_fn(uintptr_t yld_register_tool) {
    g_yld_register_tool = (fn_YldRegisterTool)yld_register_tool;
    g_free_tool_path = (fn_PlatFree)dlsym(RTLD_DEFAULT, "Plat_Free");
    if (!g_free_tool_path)
        NP_WARN("np_compat_set_register_fn: Plat_Free unresolved, temporary tool paths will leak");
}

static void free_tool_paths(uint8_t *tool) {
    // YldRegisterTool writes caller-owned CUtlStrings, using Steam's allocator.
    static const uint32_t offsets[] = {0x98, 0xA0, 0xA8, 0xD0, 0xD8, 0xE0, 0xE8, 0x118};
    if (!g_free_tool_path) return;
    for (size_t i = 0; i < sizeof(offsets) / sizeof(*offsets); i++) {
        void **path = (void **)(tool + np_compat_tool_off(offsets[i]));
        if (*path) g_free_tool_path(*path);
        *path = NULL;
    }
}

static _Atomic(void *) g_manager;
static pthread_mutex_t g_registration_lock = PTHREAD_MUTEX_INITIALIZER;

void *np_compat_manager(void) {
    return atomic_load(&g_manager);
}

static void *find_registered_tool(const uint8_t *array, uint32_t count);

bool np_compat_register_tool(void *compat_mgr) {
    if (!g_tool_layout_known || !g_flag_known || !compat_mgr || !g_yld_register_tool ||
        np_compat_manager() == compat_mgr)
        return false;

    // Registration can call back into tool resolution. Publish the manager only
    // after its tool list is ready for the library and Properties page to read.
    if (pthread_mutex_trylock(&g_registration_lock) != 0)
        return false;
    if (np_compat_manager() == compat_mgr) {
        pthread_mutex_unlock(&g_registration_lock);
        return false;
    }

    // The compatibilitytools.d scan registers this tool from disk at client startup,
    // so any session that found the manifest there already holds an entry and a
    // second one is a duplicate under the same name. Only the first session after an
    // install, when the manifest did not exist to be scanned, has nothing to find.
    const uint8_t *array;
    uint32_t count;
    if (!np_compat_tool_list(compat_mgr, &array, &count)) {
        NP_LOG_FIRST("compat: the tool list is unreadable, skipping registration");
        pthread_mutex_unlock(&g_registration_lock);
        return false;
    }
    if (find_registered_tool(array, count)) {
        NP_LOG("np_compat_register_tool: %s already registered from disk, "
               "skipping the runtime entry", TOOL_DIR_NAME);
        atomic_store(&g_manager, compat_mgr);
        pthread_mutex_unlock(&g_registration_lock);
        return true;
    }

    // YldRegisterTool copies the entry and its strings. The buffer carries
    // headroom for a client that inserted a field. to_oslist=macos passes the
    // registration gate, from_oslist=windows intersects the app mask so the dropdown
    // keeps it, and appid 0 marks a manager-local tool the resolver routes to the
    // local run script.
    _Alignas(8) uint8_t tool[COMPAT_TOOL_STRIDE + 64];
    memset(tool, 0, sizeof(tool));

    static const char name[]        = TOOL_DIR_NAME;
    static const char display[]     = TOOL_DISPLAY_NAME;
    static const char from_oslist[] = "windows";
    static const char to_oslist[]   = "macos";

    *(uint32_t *)(tool + np_compat_tool_off(COMPAT_TOOL_FLAGS_OFF)) = COMPAT_TOOL_FLAG_NO_APP;
    *(const char **)(tool + np_compat_tool_off(COMPAT_TOOL_NAME_OFF))    = name;
    *(const char **)(tool + np_compat_tool_off(COMPAT_TOOL_DISPLAY_OFF)) = display;
    *(const char **)(tool + np_compat_tool_off(COMPAT_TOOL_INSTALL_OFF)) =
        np_compat_tool_dir();
    *(uint32_t *)(tool + np_compat_tool_off(COMPAT_TOOL_APPID_OFF)) = 0;
    *(const char **)(tool + np_compat_tool_off(COMPAT_TOOL_FROM_OSLIST_OFF)) = from_oslist;
    *(const char **)(tool + np_compat_tool_off(COMPAT_TOOL_TO_OSLIST_OFF))   = to_oslist;

    g_yld_register_tool(compat_mgr, tool);
    free_tool_paths(tool);
    if (!np_compat_registered_tool(compat_mgr)) {
        pthread_mutex_unlock(&g_registration_lock);
        return false;
    }
    atomic_store(&g_manager, compat_mgr);
    pthread_mutex_unlock(&g_registration_lock);
    NP_LOG("np_compat_register_tool: registered %s into manager 0x%llx",
           name, (unsigned long long)(uintptr_t)compat_mgr);
    return true;
}

// Reject a record with an unreadable name before comparing or serializing its strings.
static bool readable_tool_string(const void *slot) {
    uintptr_t address = 0;
    mach_vm_size_t got = 0;
    if (mach_vm_read_overwrite(mach_task_self(), (uintptr_t)slot, sizeof address,
                               (uintptr_t)&address, &got) != KERN_SUCCESS || got != sizeof address)
        return false;
    if (!address) return true;
    char bytes[128];
    const size_t page_size = (size_t)getpagesize();
    for (size_t remaining = 512; remaining;) {
        size_t n = page_size - address % page_size;
        if (n > sizeof bytes) n = sizeof bytes;
        if (n > remaining) n = remaining;
        if (mach_vm_read_overwrite(mach_task_self(), address, n, (uintptr_t)bytes, &got)
            != KERN_SUCCESS || got != n)
            return false;
        if (memchr(bytes, 0, n)) return true;
        address += n;
        remaining -= n;
    }
    return false;
}

bool np_compat_tool_list(const void *compat_mgr, const uint8_t **array, uint32_t *count) {
    if (!g_tool_layout_known || !compat_mgr) return false;
    const uint8_t *base = compat_mgr;
    *array = *(const uint8_t *const *)(base + COMPAT_MANAGER_TOOL_ARRAY_OFF);
    *count = *(const uint32_t *)(base + COMPAT_MANAGER_TOOL_COUNT_OFF);
    if (*count > COMPAT_MANAGER_TOOLS_MAX || (*count && !*array)) return false;
    for (uint32_t i = 0; i < *count; i++) {
        const uint8_t *entry = *array + (size_t)i * np_compat_tool_stride();
        if (!readable_tool_string(entry + np_compat_tool_off(COMPAT_TOOL_NAME_OFF)) ||
            !readable_tool_string(entry + np_compat_tool_off(COMPAT_TOOL_DISPLAY_OFF)))
            return false;
    }
    return true;
}

static void *find_registered_tool(const uint8_t *array, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *entry = array + (size_t)i * np_compat_tool_stride();
        const char *name = *(const char **)(entry + np_compat_tool_off(COMPAT_TOOL_NAME_OFF));
        if (name && strcmp(name, TOOL_DIR_NAME) == 0)
            return (void *)entry;
    }
    return NULL;
}

void *np_compat_registered_tool(void *compat_mgr) {
    const uint8_t *array;
    uint32_t count;
    return np_compat_tool_list(compat_mgr, &array, &count) ? find_registered_tool(array, count) : NULL;
}
