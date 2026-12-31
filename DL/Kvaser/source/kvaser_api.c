/*
*********************************************************************************************************
*                                        kvaser_api.c
* Description : Load CANlib at runtime without linking a vendor import library.
*********************************************************************************************************
*/
#include "kvaser_api.h"
#include <string.h>

struct kvaser_api_t kvaser;
#if defined(DL_MOCK_DRIVER)
static int loaded;

int kvaser_load(void)
{
    if (loaded) return 0;
    kvaser = (struct kvaser_api_t){
        canInitializeLibrary, canUnloadLibrary, canGetNumberOfChannels, canGetChannelData,
        canOpenChannel, canClose, canSetBusParams, canGetBusParams,
        canSetBusParamsFd, canGetBusParamsFd, canSetBusOutputControl, canIoCtl,
        canBusOn, canBusOff, canWrite, canRead, canReadStatus, canGetErrorText
    };
    kvaser.initialize();
    loaded = 1;
    return 0;
}

canStatus kvaser_unload(void)
{
    canStatus rc;
    if (!loaded) return canOK;
    rc = kvaser.unload();
    if (rc == canOK) { loaded = 0; memset(&kvaser, 0, sizeof(kvaser)); }
    return rc;
}
#elif defined(_WIN32)
static HMODULE module;

int kvaser_load(void)
{
    if (module) return 0;
    // CANlib uses this filename for both Windows architectures.
    module = dl_load_driver(L"canlib32.dll");
    if (!module) return -1;
#define LOAD(field, name) do { \
    FARPROC f = GetProcAddress(module, name); \
    if (!f) goto failed; \
    memcpy(&kvaser.field, &f, sizeof(f)); \
} while (0)
    LOAD(initialize, "canInitializeLibrary");
    LOAD(unload, "canUnloadLibrary");
    LOAD(get_count, "canGetNumberOfChannels");
    LOAD(get_data, "canGetChannelData");
    LOAD(open, "canOpenChannel");
    LOAD(close, "canClose");
    LOAD(set_params, "canSetBusParams");
    LOAD(get_params, "canGetBusParams");
    // Older classic-only runtimes may lack the FD functions.
    {
        FARPROC f = GetProcAddress(module, "canSetBusParamsFd");
        memcpy(&kvaser.set_params_fd, &f, sizeof(f));
        f = GetProcAddress(module, "canGetBusParamsFd");
        memcpy(&kvaser.get_params_fd, &f, sizeof(f));
    }
    LOAD(set_output, "canSetBusOutputControl");
    LOAD(ioctl, "canIoCtl");
    LOAD(bus_on, "canBusOn");
    LOAD(bus_off, "canBusOff");
    LOAD(write, "canWrite");
    LOAD(read, "canRead");
    LOAD(read_status, "canReadStatus");
    LOAD(error_text, "canGetErrorText");
#undef LOAD
    kvaser.initialize();
    return 0;
failed:
    FreeLibrary(module);
    module = NULL;
    memset(&kvaser, 0, sizeof(kvaser));
    return -1;
}

canStatus kvaser_unload(void)
{
    canStatus rc;
    if (!module) return canOK;
    rc = kvaser.unload();
    if (rc != canOK) return rc;
    FreeLibrary(module);
    module = NULL;
    memset(&kvaser, 0, sizeof(kvaser));
    return canOK;
}
#else
#error Kvaser production backend is Windows only
#endif
