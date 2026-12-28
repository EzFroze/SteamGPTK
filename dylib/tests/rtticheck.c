// Unit checks for RTTI vtable lookup in dylib/resolver/anchor.c without needing Steam.
#include "../core/macho.h"
#include "../resolver/anchor.h"
#include "../util/log.h"

#include <mach-o/loader.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int   np_log_level = -1;
FILE *np_log_file  = NULL;

int np_looks_like_prologue(uintptr_t addr) {
    (void)addr;
    return 0;
}

static _Alignas(8) unsigned char image[0x4000];
static int cases, failures;

static void reset(void) {
    memset(image, 0, sizeof(image));
    struct mach_header_64 *mh = (void *)image;
    mh->magic = MH_MAGIC_64;
    mh->ncmds = 1;
    struct segment_command_64 *text = (void *)(mh + 1);
    text->cmd = LC_SEGMENT_64;
    text->cmdsize = sizeof(*text);
    strcpy(text->segname, "__TEXT");
    text->vmaddr = text->fileoff = 0;
    text->vmsize = text->filesize = 0x2000;
    mh->sizeofcmds = sizeof(*text);
}

static void data_segment(void) {
    struct mach_header_64 *mh = (void *)image;
    struct segment_command_64 *data = (void *)((unsigned char *)(mh + 1) + mh->sizeofcmds);
    data->cmd = LC_SEGMENT_64;
    data->cmdsize = sizeof(*data);
    strcpy(data->segname, "__DATA_CONST");
    data->vmaddr = data->fileoff = 0x3000;
    data->vmsize = data->filesize = 0x1000;
    mh->ncmds++;
    mh->sizeofcmds += sizeof(*data);
}

static void pointer(size_t off, uintptr_t value) {
    memcpy(image + off, &value, sizeof(value));
}

static void rtti_class(size_t ti, size_t name, uintptr_t mark, size_t vt) {
    uintptr_t base = (uintptr_t)image;
    pointer(ti, base + 0x3F00);
    pointer(ti + 8, (base + name) | mark);
    pointer(vt - 16, 0);
    pointer(vt - 8, base + ti);
    pointer(vt, base + 0x400);
}

static void check_rtti(const char *label, const char *name, uintptr_t expected) {
    uintptr_t base = (uintptr_t)image;
    uintptr_t got = np_rtti_vptr((void *)image, (intptr_t)base, base, 0x2000, name);
    if (got) got -= base;
    cases++;
    if (got == expected) return;
    failures++;
    printf("FAIL %s: expected 0x%lx, got 0x%lx\n", label,
           (unsigned long)expected, (unsigned long)got);
}

int main(void) {
    static const char name[] = "25CSteamControllerXInputOSX";
    const uintptr_t mark = (uintptr_t)1 << 63;

    reset(); data_segment();
    memcpy(image + 0x1C01, name, sizeof(name));
    rtti_class(0x3100, 0x1C01, 0, 0x3210);
    check_rtti("type name after a NUL", name, 0x3210);
    image[0x1C00] = '(';
    check_rtti("type name packed after other bytes", name, 0x3210);

    reset(); data_segment();
    memcpy(image + 0x1C01, name, sizeof(name));
    rtti_class(0x3100, 0x1C01, mark, 0x3210);
    check_rtti("type name marked as not unique across images", name, 0x3210);

    reset(); data_segment();
    memcpy(image + 0x1C00, "P", 1);
    memcpy(image + 0x1C01, name, sizeof(name));
    rtti_class(0x3300, 0x1C00, 0, 0x3410);
    memcpy(image + 0x1D01, name, sizeof(name));
    rtti_class(0x3100, 0x1D01, 0, 0x3210);
    check_rtti("a longer name ending in it", name, 0x3210);

    reset(); data_segment();
    memcpy(image + 0x1C01, name, sizeof(name));
    memcpy(image + 0x1D01, name, sizeof(name));
    rtti_class(0x3100, 0x1C01, 0, 0x3210);
    rtti_class(0x3300, 0x1D01, 0, 0x3410);
    check_rtti("two copies that reach two vtables", name, 0);

    reset(); data_segment();
    memcpy(image + 0x1C01, name, sizeof(name));
    check_rtti("a name no typeinfo points at", name, 0);

    reset(); data_segment();
    memcpy(image + 0x1C01, name, sizeof(name));
    rtti_class(0x3100, 0x1C01, 0, 0x3210);
    pointer(0x3100, 0);
    check_rtti("a typeinfo with no vtable pointer of its own", name, 0);

    static const char pad[] = "4CPad";
    reset(); data_segment();
    for (int k = 0; k < 9; k++) memcpy(image + 0x1C00 + k * sizeof(pad), pad, sizeof(pad));
    rtti_class(0x3100, 0x1C00 + 8 * sizeof(pad), 0, 0x3210);
    check_rtti("nine copies, the last one real", pad, 0x3210);

    reset(); data_segment();
    for (int k = 0; k < 65; k++) memcpy(image + 0x1C00 + k * sizeof(pad), pad, sizeof(pad));
    rtti_class(0x3100, 0x1C00, 0, 0x3210);
    check_rtti("more copies than are looked at", pad, 0);

    if (failures) {
        printf("==> rtti: %d of %d cases failed\n", failures, cases);
        return 1;
    }
    printf("==> rtti: %d cases passed\n", cases);
    return 0;
}
