/* Backend-specific tests: identity, actual CANlib ACKs, format conversion and cleanup. */
#include "dl_backend.h"
#include "kvaser_api.h"
#include "mock_bus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

void kv_mock_fail_open(canStatus);
void kv_mock_fail_close(canStatus);
void kv_mock_fail_ioctl(unsigned int, canStatus);
void kv_mock_set_lin(int);
void kv_mock_set_count(int);
void kv_mock_set_flags(unsigned int);
void kv_mock_set_caps(unsigned int);
unsigned int kv_mock_write_flags(void);
unsigned int kv_mock_write_bytes(void);
void kv_mock_inject_raw(unsigned, unsigned int, unsigned int);

int main(void)
{
    struct DL_ChannelConfig cfg;
    struct DL_ChannelInfo info[2];
    struct DL_DeviceSelector selector = {0};
    struct dl_rx_event_t e;
    struct tp_can_frame_t f = {0};
    struct DL_ChannelStatus channel_status = {0};
    uint32_t n, status;
    void* c = NULL;
    dl_event_t event;
    char text[128];

    mock_reset();
    assert(dl_event_create(&event) == 0);
    assert(DL_EnumerateChannels(&selector, info, 2, &n, &status) == DL_NOT_SUPPORTED);
    kv_mock_set_count(0);
    assert(DL_EnumerateChannels(NULL, NULL, 0, &n, &status) == DL_OK && n == 0);
    kv_mock_set_count(-1);
    assert(DL_EnumerateChannels(NULL, info, 2, &n, &status) == DL_OK && n == 2);
    assert(info[0].channel_id == 1 && info[1].channel_id == 2);
    assert(!strcmp(info[0].device_name, "Mock Kvaser"));
    assert(!strcmp(info[0].channel_name, "CAN 0") && !strcmp(info[1].channel_name, "CAN 1"));
    assert(!strcmp(info[0].serial_number, "12345678901"));
    assert(info[0].channel_condition == DL_CHANNEL_AVAILABLE);
    kv_mock_set_lin(0);
    assert(DL_EnumerateChannels(NULL, info, 2, &n, &status) == DL_OK && n == 1 && info[0].channel_id == 2);
    kv_mock_set_lin(-1);
    kv_mock_set_flags(canCHANNEL_IS_EXCLUSIVE);
    assert(dl_backend.open(1, &c, &status) == DL_BUSY && !c);
    kv_mock_set_flags(0);

    assert(DL_InitDefaults(&cfg) == DL_OK);
    kv_mock_set_caps(canCHANNEL_CAP_EXTENDED_CAN);
    assert(dl_backend.open(1, &c, &status) == DL_OK);
    assert(dl_backend.init(c, &cfg, event, &status) == DL_NOT_SUPPORTED);
    assert(dl_backend.close(c, &status) == DL_OK);
    kv_mock_set_caps(0);
    assert(dl_backend.open(1, &c, &status) == DL_OK);
    kv_mock_fail_open(canERR_NO_ACCESS);
    assert(dl_backend.init(c, &cfg, event, &status) == DL_BUSY);
    assert((int32_t)status == canERR_NO_ACCESS);
    assert(dl_backend.close(c, &status) == DL_OK);
    kv_mock_fail_open(canOK);
    assert(dl_backend.open(1, &c, &status) == DL_OK);
    kv_mock_fail_ioctl(canIOCTL_SET_TXACK, canERR_NOT_IMPLEMENTED);
    assert(dl_backend.init(c, &cfg, event, &status) == DL_NOT_SUPPORTED);
    kv_mock_fail_close(canERR_HARDWARE);
    assert(dl_backend.close(c, &status) == DL_DRIVER_ERROR);
    kv_mock_fail_close(canOK);
    assert(dl_backend.close(c, &status) == DL_OK);
    kv_mock_fail_ioctl(0, canOK);

    assert(dl_backend.open(1, &c, &status) == DL_OK);
    cfg.can_mode = DL_NON_ISO_CAN_FD; cfg.brs = 1;
    assert(dl_backend.init(c, &cfg, event, &status) == DL_OK);
    assert(dl_backend.start(c, &status) == DL_OK);
    assert(dl_backend.status(c, &channel_status) == DL_OK && channel_status.bus_state == DL_BUS_ACTIVE);
    f.id.id = 0x18daf110; f.id.is_extended = 1; f.id.is_fd = 1; f.dlc = 9;
    memset(f.data, 0xa5, 12);
    assert(dl_backend.write(c, &f, dl_clock_us() + 1000000, &status) == DL_TX_PENDING);
    assert(kv_mock_write_bytes() == 12);
    assert(kv_mock_write_flags() == (canMSG_EXT | canFDMSG_FDF | canFDMSG_BRS));
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e);
    assert(e.kind == DL_RX_TX_DONE && e.frame.dlc == 9 && e.frame.id.is_extended && e.frame.id.is_fd);
    assert(!memcmp(e.frame.data, f.data, 12));
    kv_mock_inject_raw(0, canMSG_STD | canMSG_TXRQ, 8);
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e); assert(e.kind == DL_RX_IGNORED);
    kv_mock_inject_raw(0, canMSG_STD | canMSG_LOCAL_TXACK, 8);
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e); assert(e.kind == DL_RX_IGNORED);
    kv_mock_inject_raw(0, canMSG_STD | canMSG_RTR, 8);
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e); assert(e.kind == DL_RX_FRAME && e.frame.id.is_remote);
    kv_mock_inject_raw(0, canMSG_STD | canFDMSG_FDF, 10);
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e); assert(e.kind == DL_RX_FRAME && e.frame.dlc == 0xff);
    kv_mock_inject_raw(0, canMSG_ERROR_FRAME, 0);
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e); assert(e.kind == DL_RX_IGNORED);
    kv_mock_inject_raw(0, canMSGERR_SW_OVERRUN, 0);
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e); assert(e.kind == DL_RX_OVERRUN);
    mock_set_fault(0);
    memset(&e, 0, sizeof(e)); dl_backend.read(c, &e); assert(e.kind == DL_RX_FATAL);
    assert(dl_backend.status(c, &channel_status) == DL_DRIVER_ERROR && channel_status.bus_state == DL_BUS_OFF);
    assert(dl_backend.stop(c, &status) == DL_OK);
    assert(dl_backend.close(c, &status) == DL_OK);
    assert(DL_GetErrorText((uint32_t)canERR_PARAM, text, sizeof(text)) == DL_OK && *text);
    assert(DL_GetErrorText((uint32_t)canERR_PARAM, text, 1) == DL_BUFFER_TOO_SMALL);

    assert(dl_backend.open(1, &c, &status) == DL_OK);
    assert(DL_InitDefaults(&cfg) == DL_OK); cfg.listen_only = 1;
    assert(dl_backend.init(c, &cfg, event, &status) == DL_OK);
    assert(dl_backend.start(c, &status) == DL_OK);
    assert(dl_backend.close(c, &status) == DL_OK);
    assert(dl_backend.shutdown() == DL_OK);
    assert(mock_open_count() == mock_close_count());
    dl_event_destroy(event);
    puts("PASS Kvaser identity, zero native handle, capability/permission rejection, cleanup retry, FD DLC/BRS, echo isolation, overrun, bus-off, listen-only");
    return 0;
}
