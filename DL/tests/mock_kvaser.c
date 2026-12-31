/* CANlib mock shared by the DL lifecycle and ISO-TP integration tests. */
#include "kvaser_api.h"
#include "mock_bus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define QUEUE 256
struct message {
    long id;
    unsigned int length, flags;
    uint8_t data[64];
};
struct mock_port {
    int open, on_bus, fd, txack;
    unsigned int output;
    long rate, fd_rate;
    unsigned int t1, t2, fd_t1, fd_t2;
    unsigned long state;
    struct message queue[QUEUE];
    unsigned int head, count;
    dl_event_t event;
};
static struct mock_port ports[2];
static dl_lock_t lock = DL_LOCK_STATIC;
static int loaded, connected, echo, busy;
static unsigned int opens, closes;
static canStatus fail_open, fail_close, fail_ioctl;
static unsigned int fail_ioctl_code, extra_flags, extra_caps;
static int lin_port, count_override = -1;
static unsigned int last_write_flags, last_write_bytes;

static struct mock_port* port(canHandle h)
{
    return h >= 0 && h < 2 && ports[h].open ? &ports[h] : NULL;
}

static void push(struct mock_port* p, const struct message* m)
{
    if (p->count == QUEUE) p->state |= canSTAT_SW_OVERRUN;
    else {
        p->queue[(p->head + p->count) % QUEUE] = *m;
        ++p->count;
    }
    if (p->event) dl_event_signal(p->event);
}

void mock_reset(void)
{
    dl_lock(&lock);
    assert(!ports[0].open && !ports[1].open);
    memset(ports, 0, sizeof(ports));
    connected = busy = 0; echo = 1;
    opens = closes = 0; fail_open = fail_close = fail_ioctl = canOK;
    fail_ioctl_code = extra_flags = extra_caps = 0;
    lin_port = -1; count_override = -1;
    last_write_flags = last_write_bytes = 0;
    dl_unlock(&lock);
}
void mock_connect(int enabled) { dl_lock(&lock); connected = enabled; dl_unlock(&lock); }
void mock_set_echo(int enabled) { dl_lock(&lock); echo = enabled; dl_unlock(&lock); }
void mock_set_busy(int enabled) { dl_lock(&lock); busy = enabled; dl_unlock(&lock); }
void mock_set_fault(unsigned bus)
{
    assert(bus < 2); dl_lock(&lock); ports[bus].state |= canSTAT_BUS_OFF;
    if (ports[bus].event) dl_event_signal(ports[bus].event);
    dl_unlock(&lock);
}
void mock_inject(unsigned bus, const struct tp_can_frame_t* frame, int tx_done)
{
    static const unsigned int sizes[] = {0,1,2,3,4,5,6,7,8,12,16,20,24,32,48,64};
    struct message m = {0};
    assert(bus < 2 && frame->dlc < 16);
    m.id = frame->id.id; m.length = sizes[frame->dlc];
    m.flags = (frame->id.is_extended ? canMSG_EXT : canMSG_STD) |
        (frame->id.is_fd ? canFDMSG_FDF : 0) | (frame->id.is_remote ? canMSG_RTR : 0) |
        (tx_done ? canMSG_TXACK : 0);
    memcpy(m.data, frame->data, m.length);
    dl_lock(&lock); push(&ports[bus], &m); dl_unlock(&lock);
}
unsigned mock_open_count(void) { unsigned n; dl_lock(&lock); n = opens; dl_unlock(&lock); return n; }
unsigned mock_close_count(void) { unsigned n; dl_lock(&lock); n = closes; dl_unlock(&lock); return n; }

/* Extra controls for backend-specific edge cases. */
void kv_mock_fail_open(canStatus rc) { fail_open = rc; }
void kv_mock_fail_close(canStatus rc) { fail_close = rc; }
void kv_mock_fail_ioctl(unsigned int code, canStatus rc) { fail_ioctl_code = code; fail_ioctl = rc; }
void kv_mock_set_lin(int index) { lin_port = index; }
void kv_mock_set_count(int n) { count_override = n; }
void kv_mock_set_flags(unsigned int flags) { extra_flags = flags; }
void kv_mock_set_caps(unsigned int caps) { extra_caps = caps; }
unsigned int kv_mock_write_flags(void) { return last_write_flags; }
unsigned int kv_mock_write_bytes(void) { return last_write_bytes; }
void kv_mock_inject_raw(unsigned bus, unsigned int flags, unsigned int length)
{
    struct message m = {0}; assert(bus < 2); m.flags = flags; m.length = length; m.id = 0x601;
    dl_lock(&lock); push(&ports[bus], &m); dl_unlock(&lock);
}

void CANLIBAPI canInitializeLibrary(void) { loaded = 1; }
canStatus CANLIBAPI canUnloadLibrary(void)
{
    if (ports[0].open || ports[1].open) return canERR_NO_ACCESS;
    loaded = 0; return canOK;
}
canStatus CANLIBAPI canGetNumberOfChannels(int* n)
{
    if (!loaded) return canERR_NOTINITIALIZED;
    *n = count_override >= 0 ? count_override : 2; return canOK;
}
canStatus CANLIBAPI canGetChannelData(int index, int item, void* out, size_t size)
{
    if (index < 0 || index >= 2) return canERR_NOTFOUND;
    switch (item) {
    case canCHANNELDATA_CHANNEL_CAP: {
        uint32_t caps = canCHANNEL_CAP_EXTENDED_CAN | canCHANNEL_CAP_TXACKNOWLEDGE |
            canCHANNEL_CAP_CAN_FD | canCHANNEL_CAP_CAN_FD_NONISO | canCHANNEL_CAP_SILENT_MODE;
        if (extra_caps) caps = extra_caps;
        assert(size == sizeof(caps)); memcpy(out, &caps, sizeof(caps)); return canOK;
    }
    case canCHANNELDATA_CHANNEL_FLAGS: {
        uint32_t flags = extra_flags | (index == lin_port ? canCHANNEL_IS_LIN : 0) |
            (ports[index].open ? canCHANNEL_IS_OPEN : 0);
        assert(size == sizeof(flags)); memcpy(out, &flags, sizeof(flags)); return canOK;
    }
    case canCHANNELDATA_CHAN_NO_ON_CARD: {
        uint32_t n = (uint32_t)index;
        assert(size == sizeof(n)); memcpy(out, &n, sizeof(n)); return canOK;
    }
    case canCHANNELDATA_CARD_SERIAL_NO: {
        uint64_t serial = UINT64_C(12345678901);
        assert(size == sizeof(serial)); memcpy(out, &serial, sizeof(serial)); return canOK;
    }
    case canCHANNELDATA_DEVDESCR_ASCII:
        snprintf(out, size, "Mock Kvaser"); return canOK;
    case canCHANNELDATA_CLOCK_INFO: {
        kvClockInfo info = {1, 80, 1, 6, 100};
        assert(size == sizeof(info)); memcpy(out, &info, sizeof(info)); return canOK;
    }
    default: return canERR_NOT_IMPLEMENTED;
    }
}
canHandle CANLIBAPI canOpenChannel(int index, int flags)
{
    struct mock_port* p;
    if (fail_open != canOK) return fail_open;
    if (index < 0 || index >= 2 || ports[index].open) return canERR_NO_ACCESS;
    assert(flags & canOPEN_EXCLUSIVE);
    p = &ports[index];
    memset(p, 0, sizeof(*p));
    if (dl_event_create(&p->event)) return canERR_NOMEM;
    p->open = 1; p->fd = flags & (canOPEN_CAN_FD | canOPEN_CAN_FD_NONISO);
    p->state = canSTAT_ERROR_ACTIVE; ++opens;
    return index;  // Native handle zero must be accepted.
}
canStatus CANLIBAPI canClose(canHandle h)
{
    struct mock_port* p = port(h);
    if (!p) return canERR_INVHANDLE;
    if (fail_close != canOK) return fail_close;
    assert(!p->on_bus);
    dl_event_destroy(p->event);
    memset(p, 0, sizeof(*p)); ++closes; return canOK;
}
canStatus CANLIBAPI canSetBusParams(canHandle h, long rate, unsigned int t1, unsigned int t2,
    unsigned int sjw, unsigned int samples, unsigned int sync)
{
    struct mock_port* p = port(h);
    (void)sjw; (void)samples; (void)sync;
    if (!p) return canERR_INVHANDLE;
    p->rate = rate; p->t1 = t1; p->t2 = t2; return canOK;
}
canStatus CANLIBAPI canGetBusParams(canHandle h, long* rate, unsigned int* t1, unsigned int* t2,
    unsigned int* sjw, unsigned int* samples, unsigned int* sync)
{
    struct mock_port* p = port(h);
    if (!p) return canERR_INVHANDLE;
    *rate = p->rate; *t1 = p->t1; *t2 = p->t2; *sjw = *samples = 1; *sync = 0; return canOK;
}
canStatus CANLIBAPI canSetBusParamsFd(canHandle h, long rate, unsigned int t1, unsigned int t2, unsigned int sjw)
{
    struct mock_port* p = port(h);
    (void)sjw;
    if (!p || !p->fd) return canERR_PARAM;
    p->fd_rate = rate; p->fd_t1 = t1; p->fd_t2 = t2; return canOK;
}
canStatus CANLIBAPI canGetBusParamsFd(canHandle h, long* rate, unsigned int* t1, unsigned int* t2, unsigned int* sjw)
{
    struct mock_port* p = port(h);
    if (!p || !p->fd) return canERR_PARAM;
    *rate = p->fd_rate; *t1 = p->fd_t1; *t2 = p->fd_t2; *sjw = 1; return canOK;
}
canStatus CANLIBAPI canSetBusOutputControl(canHandle h, unsigned int mode)
{
    struct mock_port* p = port(h);
    if (!p) return canERR_INVHANDLE;
    p->output = mode; return canOK;
}
canStatus CANLIBAPI canIoCtl(canHandle h, unsigned int code, void* buf, unsigned int size)
{
    struct mock_port* p = port(h);
    if (!p) return canERR_INVHANDLE;
    if (code == fail_ioctl_code && fail_ioctl != canOK) return fail_ioctl;
    switch (code) {
    case canIOCTL_SET_REPORT_ACCESS_ERRORS: assert(size == 1 && *(unsigned char*)buf == 1); break;
    case canIOCTL_SET_TXACK: assert(size == 4); p->txack = !!*(uint32_t*)buf; break;
    case canIOCTL_FLUSH_RX_BUFFER: p->head = p->count = 0; break;
    case canIOCTL_FLUSH_TX_BUFFER: break;
    case canIOCTL_GET_EVENTHANDLE:
        assert(size == sizeof(p->event)); memcpy(buf, &p->event, size); break;
    default: return canERR_NOT_IMPLEMENTED;
    }
    return canOK;
}
canStatus CANLIBAPI canBusOn(canHandle h)
{
    struct mock_port* p = port(h);
    if (!p) return canERR_INVHANDLE;
    p->on_bus = 1; return canOK;
}
canStatus CANLIBAPI canBusOff(canHandle h)
{
    struct mock_port* p = port(h);
    if (!p) return canERR_INVHANDLE;
    p->on_bus = 0; return canOK;
}
canStatus CANLIBAPI canWrite(canHandle h, long id, void* bytes, unsigned int length, unsigned int flags)
{
    struct mock_port* p;
    struct message m = {0};
    canStatus rc = canOK;
    dl_lock(&lock);
    p = port(h);
    if (!p || !p->on_bus || p->output == canDRIVER_SILENT || length > 64) rc = canERR_PARAM;
    else if (busy) rc = canERR_TXBUFOFL;
    else {
        last_write_flags = flags; last_write_bytes = length;
        m.id = id; m.length = length; m.flags = flags; memcpy(m.data, bytes, length);
        if (connected && ports[1-h].on_bus) push(&ports[1-h], &m);
        if (p->txack && echo) { m.flags |= canMSG_TXACK; push(p, &m); }
    }
    dl_unlock(&lock); return rc;
}
canStatus CANLIBAPI canRead(canHandle h, long* id, void* bytes, unsigned int* length,
    unsigned int* flags, unsigned long* time)
{
    struct mock_port* p; canStatus rc = canOK;
    dl_lock(&lock); p = port(h);
    if (!p) rc = canERR_INVHANDLE;
    else if (p->state & canSTAT_BUS_OFF) rc = canERR_NOMSG;
    else if (!p->count) rc = canERR_NOMSG;
    else {
        struct message* m = &p->queue[p->head];
        *id = m->id; *length = m->length; *flags = m->flags; *time = 0;
        memcpy(bytes, m->data, m->length <= 64 ? m->length : 64);
        p->head = (p->head + 1) % QUEUE; --p->count;
    }
    dl_unlock(&lock); return rc;
}
canStatus CANLIBAPI canReadStatus(canHandle h, unsigned long* flags)
{
    struct mock_port* p; canStatus rc = canOK;
    dl_lock(&lock); p = port(h);
    if (!p) rc = canERR_INVHANDLE;
    else *flags = p->state;
    dl_unlock(&lock); return rc;
}
canStatus CANLIBAPI canGetErrorText(canStatus status, char* text, unsigned int size)
{
    snprintf(text, size, "CANlib mock status %d", (int)status); return canOK;
}
