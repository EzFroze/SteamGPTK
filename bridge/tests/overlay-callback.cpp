// Exercise the rebuilt Unix library's real dispatch entry, without Steam or Wine startup.
#define NOMINMAX
#include "unix_private.h"
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <initializer_list>

static int active = -1;
extern "C" __attribute__((visibility("default"))) void np_overlay_shim_set_active(int value)
{
    active = value;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    auto calls = (const unixlib_entry_t *)dlsym(library, "__wine_unix_call_funcs");
    if (!calls) return 1;
    for (int value : {1, 0})
    {
        uint8_t payload[16] = {};
        uint8_t converted[16] = {};
        payload[0] = value;
        auto *message = new u_CallbackMsg_t{};
        message->m_iCallback = 0x14b;
        message->m_pubParam = payload;
        message->m_cubParam = sizeof(payload);
        w_CallbackMsg_t windows{};
        windows.m_iCallback = 0x14b;
        windows.m_pubParam = converted;
        windows.m_cubParam = sizeof(converted);
        steamclient_callback_message_receive_params params{(uint64_t)message, &windows};
        if (calls[unix_steamclient_callback_message_receive](&params) || active != value)
        {
            fprintf(stderr, "overlay callback %d did not reach shim (active=%d)\n", value, active);
            return 1;
        }
    }
    puts("Unix Steam bridge dispatch forwards overlay open and close to the shim");
    return 0;
}
