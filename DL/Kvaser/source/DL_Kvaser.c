/*
*********************************************************************************************************
*                                        DL_Kvaser.c
* Description : Kvaser CANlib adapter for the device-independent DL ABI.
*********************************************************************************************************
*/
#include "dl_backend.h"
#include "kvaser_api.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KV_CAPS (DL_CAP_CLASSIC_CAN | DL_CAP_TX_CONFIRM | DL_CAP_RX_EVENT | DL_CAP_LISTEN_ONLY)
#define KV_MAX_CHANNELS 4096

struct kvaser_channel_t {
    int index;                     // CANlib global channel index, zero is valid.
    canHandle handle;              // Native handle, distinct from the index.
    struct DL_ChannelConfig config;
    uint32_t caps;
    int on_bus;
#ifdef _WIN32
    HANDLE rx_event;               // Borrowed CANlib event; never reset or close it.
#endif
};

static dl_status_t kv_result(canStatus rc, uint32_t* status)
{
    *status = (uint32_t)rc;
    if (rc == canOK) return DL_OK;
    if (rc == canERR_NOT_SUPPORTED || rc == canERR_NOT_IMPLEMENTED) return DL_NOT_SUPPORTED;
    if (rc == canERR_NOMEM || rc == canERR_NOHANDLES) return DL_RESOURCE_ERROR;
    if (rc == canERR_NO_ACCESS) return DL_BUSY;
    return DL_DRIVER_ERROR;
}

/* Read the identity and capabilities of a single enumerated channel.
 * Use the device-local port number and hardware serial for profile matching.
 */
static dl_status_t kv_channel_info(int index, struct DL_ChannelInfo* out, uint32_t* status)
{
    uint32_t native_caps = 0, flags = 0, port = 0;
    uint64_t serial = 0;
    char name[256] = {0};
    canStatus rc;
    memset(out, 0, sizeof(*out));
    *status = 0;

    rc = kvaser.get_data(index, canCHANNELDATA_CHANNEL_CAP, &native_caps, sizeof(native_caps));
    if (rc != canOK) return kv_result(rc, status);
    rc = kvaser.get_data(index, canCHANNELDATA_CHANNEL_FLAGS, &flags, sizeof(flags));
    if (rc != canOK) return kv_result(rc, status);
    // Skip ports currently configured for LIN. Virtual CAN ports are retained, if present.
    if (flags & canCHANNEL_IS_LIN) return DL_NOT_SUPPORTED;
    rc = kvaser.get_data(index, canCHANNELDATA_CHAN_NO_ON_CARD, &port, sizeof(port));
    if (rc != canOK) return kv_result(rc, status);
    rc = kvaser.get_data(index, canCHANNELDATA_DEVDESCR_ASCII, name, sizeof(name));
    if (rc != canOK) return kv_result(rc, status);
    name[sizeof(name) - 1] = 0;
    rc = kvaser.get_data(index, canCHANNELDATA_CARD_SERIAL_NO, &serial, sizeof(serial));
    if (rc != canOK && rc != canERR_NOT_IMPLEMENTED && rc != canERR_NOT_SUPPORTED)
        return kv_result(rc, status);
    // DL reserves ID zero; translate the CANlib index to a nonzero opaque ID.
    out->channel_id = (uint64_t)index + 1;
    out->capabilities = DL_CAP_CLASSIC_CAN | DL_CAP_RX_EVENT;
    if (native_caps & canCHANNEL_CAP_TXACKNOWLEDGE) out->capabilities |= DL_CAP_TX_CONFIRM;
    if (native_caps & canCHANNEL_CAP_SILENT_MODE) out->capabilities |= DL_CAP_LISTEN_ONLY;
    if (kvaser.set_params_fd && kvaser.get_params_fd) {
        if (native_caps & canCHANNEL_CAP_CAN_FD) out->capabilities |= DL_CAP_ISO_CAN_FD;
        if (native_caps & canCHANNEL_CAP_CAN_FD_NONISO) out->capabilities |= DL_CAP_NON_ISO_CAN_FD;
    }
    out->channel_condition = flags & (canCHANNEL_IS_OPEN | canCHANNEL_IS_EXCLUSIVE) ?
        DL_CHANNEL_OCCUPIED : DL_CHANNEL_AVAILABLE;
    snprintf(out->device_name, sizeof(out->device_name), "%.*s", (int)sizeof(out->device_name)-1, name);
    snprintf(out->channel_name, sizeof(out->channel_name), "CAN %lu", (unsigned long)port);
    if (rc == canOK && serial)
        snprintf(out->serial_number, sizeof(out->serial_number), "%llu", (unsigned long long)serial);
    return DL_OK;
}

/* CANlib returns global indices; filter non-CAN ports without changing their indices. */
static dl_status_t kv_enumerate(const struct DL_DeviceSelector* selector, struct DL_ChannelInfo* out,
    uint32_t capacity, uint32_t* count, uint32_t* status)
{
    int n = 0, check = 0, i;
    uint32_t used = 0;
    canStatus rc;
    if (selector) return DL_NOT_SUPPORTED;
    if (kvaser_load()) return kv_result(canERR_DRIVERLOAD, status);
    rc = kvaser.get_count(&n);
    if (rc != canOK) return kv_result(rc, status);
    if (n < 0 || n > KV_MAX_CHANNELS) return DL_RESOURCE_ERROR;
    for (i = 0; i < n; ++i) {
        struct DL_ChannelInfo info;
        dl_status_t result = kv_channel_info(i, &info, status);
        if (result == DL_NOT_SUPPORTED && *status == 0) continue;
        if (result != DL_OK) return result;
        if (out && used < capacity) out[used] = info;
        ++used;
    }
    rc = kvaser.get_count(&check);
    if (rc != canOK) return kv_result(rc, status);
    if (n != check) return DL_BUSY;
    *count = used;
    return out && capacity < used ? DL_BUFFER_TOO_SMALL : DL_OK;
}

static dl_status_t kv_open(uint64_t id, void** context, uint32_t* status)
{
    struct kvaser_channel_t* c;
    struct DL_ChannelInfo info;
    dl_status_t result;
    canStatus rc;
    int n = 0;
    if (!id || id > (uint64_t)INT_MAX + 1) return DL_INVALID_PARAM;
    --id;
    if (kvaser_load()) return kv_result(canERR_DRIVERLOAD, status);
    rc = kvaser.get_count(&n);
    if (rc != canOK) return kv_result(rc, status);
    if (n < 0 || n > KV_MAX_CHANNELS) return DL_RESOURCE_ERROR;
    if (id >= (uint64_t)n) return DL_INVALID_PARAM;
    result = kv_channel_info((int)id, &info, status);
    if (result != DL_OK) return result;
    if (info.channel_condition == DL_CHANNEL_OCCUPIED) return DL_BUSY;
    c = calloc(1, sizeof(*c));
    if (!c) return DL_RESOURCE_ERROR;
    c->index = (int)id;
    c->caps = info.capabilities;
    c->handle = canINVALID_HANDLE;  // Open in init when the CAN mode is known.
    *context = c;
    return DL_OK;
}

/* Choose exact bitrates and sample points within the common timing tolerance.
 * CANlib computes the prescaler from the supplied frequency and segments.
 * Verify the actual driver configuration instead of assuming it accepted it.
 */
static int kv_timing_matches(long rate, unsigned int t1, unsigned int t2,
    uint32_t wanted_rate, uint16_t wanted_sample)
{
    uint64_t tq = 1ull + t1 + t2, sample;
    if (rate != (long)wanted_rate || !t1 || !t2) return 0;
    sample = ((1ull + t1) * 1000 + tq / 2) / tq;
    return sample + 10 >= wanted_sample && sample <= (uint64_t)wanted_sample + 10;
}

static uint32_t kv_clock(int index, uint32_t fallback)
{
    kvClockInfo info = {0};
    double hz;
    int power;
    if (kvaser.get_data(index, canCHANNELDATA_CLOCK_INFO, &info, sizeof(info)) != canOK ||
        info.version != 1 || info.numerator <= 0 || info.denominator <= 0 ||
        info.power_of_ten < -9 || info.power_of_ten > 9) return fallback;
    hz = (double)info.numerator / info.denominator;
    for (power = info.power_of_ten; power > 0; --power) hz *= 10;
    for (power = info.power_of_ten; power < 0; ++power) hz /= 10;
    return hz >= 1 && hz < UINT32_MAX ? (uint32_t)(hz + 0.5) : fallback;
}

static dl_status_t kv_init(void* context, const struct DL_ChannelConfig* cfg,
    dl_event_t event, uint32_t* status)
{
    struct kvaser_channel_t* c = context;
    struct dl_bit_timing_t nominal, data;
    int flags = canOPEN_EXCLUSIVE | canOPEN_REQUIRE_INIT_ACCESS | canOPEN_ACCEPT_VIRTUAL;
    int fd = cfg->can_mode != DL_CLASSIC_CAN;
    uint32_t required = cfg->can_mode == DL_ISO_CAN_FD ? DL_CAP_ISO_CAN_FD :
        cfg->can_mode == DL_NON_ISO_CAN_FD ? DL_CAP_NON_ISO_CAN_FD : DL_CAP_CLASSIC_CAN;
    uint32_t clock, txack = cfg->listen_only ? 0u : 1u;
    unsigned char access_errors = 1;
    long rate = 0;
    unsigned int t1 = 0, t2 = 0, sjw = 0, samples = 0, sync = 0;
    canStatus rc;
    (void)event;
    required |= cfg->listen_only ? DL_CAP_LISTEN_ONLY : DL_CAP_TX_CONFIRM;
    if ((c->caps & required) != required) return DL_NOT_SUPPORTED;
    // Classic CAN uses conservative SJA-style segments for older hardware.
    clock = fd ? kv_clock(c->index, 80000000u) : 8000000u;
    if (dl_calc_timing(clock, cfg->arbitration_bitrate, cfg->arbitration_sample_point_permille,
        fd ? 1024u : 64u, fd ? 64u : 16u, fd ? 32u : 8u, &nominal))
        return DL_INVALID_PARAM;
    if (fd && dl_calc_timing(clock, cfg->data_bitrate, cfg->data_sample_point_permille,
        1024, 32, 16, &data)) return DL_INVALID_PARAM;
    if (cfg->can_mode == DL_ISO_CAN_FD) flags |= canOPEN_CAN_FD;
    if (cfg->can_mode == DL_NON_ISO_CAN_FD) flags |= canOPEN_CAN_FD_NONISO;
    c->handle = kvaser.open(c->index, flags);
    if (c->handle < 0) {
        rc = (canStatus)c->handle;
        c->handle = canINVALID_HANDLE;
        return kv_result(rc, status);
    }
    c->config = *cfg;
    // Leave the handle owned by this context on failure; Common will stop/close it.
#define CHECK(call) do { rc = (call); if (rc != canOK) return kv_result(rc, status); } while (0)
    CHECK(kvaser.ioctl(c->handle, canIOCTL_SET_REPORT_ACCESS_ERRORS, &access_errors, sizeof(access_errors)));
    CHECK(kvaser.set_params(c->handle, (long)cfg->arbitration_bitrate, nominal.tseg1, nominal.tseg2, 1, 1, 0));
    CHECK(kvaser.get_params(c->handle, &rate, &t1, &t2, &sjw, &samples, &sync));
    if (!kv_timing_matches(rate, t1, t2, cfg->arbitration_bitrate, cfg->arbitration_sample_point_permille))
        return kv_result(canERR_PARAM, status);
    if (fd) {
        if (cfg->data_bitrate > INT32_MAX) return DL_INVALID_PARAM;
        CHECK(kvaser.set_params_fd(c->handle, (long)cfg->data_bitrate, data.tseg1, data.tseg2, 1));
        CHECK(kvaser.get_params_fd(c->handle, &rate, &t1, &t2, &sjw));
        if (!kv_timing_matches(rate, t1, t2, cfg->data_bitrate, cfg->data_sample_point_permille))
            return kv_result(canERR_PARAM, status);
    }
    CHECK(kvaser.set_output(c->handle, cfg->listen_only ? canDRIVER_SILENT : canDRIVER_NORMAL));
    CHECK(kvaser.ioctl(c->handle, canIOCTL_SET_TXACK, &txack, sizeof(txack)));
    CHECK(kvaser.ioctl(c->handle, canIOCTL_FLUSH_RX_BUFFER, NULL, 0));
    CHECK(kvaser.ioctl(c->handle, canIOCTL_FLUSH_TX_BUFFER, NULL, 0));
#ifdef _WIN32
    CHECK(kvaser.ioctl(c->handle, canIOCTL_GET_EVENTHANDLE, &c->rx_event, sizeof(c->rx_event)));
    if (!c->rx_event || c->rx_event == INVALID_HANDLE_VALUE) return kv_result(canERR_INVHANDLE, status);
#endif
#undef CHECK
    return DL_OK;
}

static dl_status_t kv_start(void* context, uint32_t* status)
{
    struct kvaser_channel_t* c = context;
    canStatus rc;
    if (c->handle == canINVALID_HANDLE) return DL_NOT_READY;
    rc = kvaser.bus_on(c->handle);
    if (rc == canOK) c->on_bus = 1;
    return kv_result(rc, status);
}

static dl_status_t kv_stop(void* context, uint32_t* status)
{
    struct kvaser_channel_t* c = context;
    canStatus rc;
    if (!c->on_bus) return DL_OK;
    rc = kvaser.bus_off(c->handle);
    if (rc == canOK) c->on_bus = 0;
    return kv_result(rc, status);
}

static dl_status_t kv_close(void* context, uint32_t* status)
{
    struct kvaser_channel_t* c = context;
    dl_status_t rc = kv_stop(c, status);
    if (rc != DL_OK) return rc;
    if (c->handle != canINVALID_HANDLE) {
        rc = kv_result(kvaser.close(c->handle), status);
        if (rc != DL_OK) return rc;
    }
    free(c);
    return DL_OK;
}

static dl_status_t kv_shutdown(void)
{
    return kvaser_unload() == canOK ? DL_OK : DL_DRIVER_ERROR;
}

static dl_tx_result_t kv_write(void* context, const struct tp_can_frame_t* f, uint64_t deadline, uint32_t* status)
{
    struct kvaser_channel_t* c = context;
    unsigned int flags = f->id.is_extended ? canMSG_EXT : canMSG_STD;
    uint8_t payload[64];
    unsigned int bytes = dlc_length[f->dlc];
    uint64_t now;
    canStatus rc;
    if (f->id.is_fd) flags |= canFDMSG_FDF | (c->config.brs ? canFDMSG_BRS : 0);
    memcpy(payload, f->data, bytes);
    now = dl_clock_us();
    if (!now) return DL_TX_ERROR;
    if (now > deadline) return DL_TX_EXPIRED;
    rc = kvaser.write(c->handle, (long)f->id.id, payload, bytes, flags);
    *status = (uint32_t)rc;
    if (rc == canOK) return DL_TX_PENDING; // Successful enqueue is not a CAN ACK.
    return rc == canERR_TXBUFOFL ? DL_TX_BUSY : DL_TX_ERROR;
}

/* Poll bus state on an empty queue or error event. Never pass error frames to TP. */
static dl_rx_kind_t kv_bus_event(struct kvaser_channel_t* c, uint32_t* status, dl_rx_kind_t normal)
{
    unsigned long flags = 0;
    canStatus rc = kvaser.read_status(c->handle, &flags);
    if (rc != canOK) { *status = (uint32_t)rc; return DL_RX_FATAL; }
    *status = (uint32_t)flags;
    if (flags & canSTAT_BUS_OFF) return DL_RX_FATAL;
    if (flags & canSTAT_OVERRUN) return DL_RX_OVERRUN;
    if (flags & (canSTAT_ERROR_PASSIVE | canSTAT_ERROR_WARNING)) return DL_RX_WARNING;
    return normal;
}

static void kv_read(void* context, struct dl_rx_event_t* e)
{
    struct kvaser_channel_t* c = context;
    struct tp_can_frame_t* f = &e->frame;
    unsigned int bytes = 0, flags = 0;
    unsigned long stamp = 0;
    uint8_t payload[64] = {0};
    long id = 0;
    uint8_t dlc;
    canStatus rc = kvaser.read(c->handle, &id, payload, &bytes, &flags, &stamp);
    e->status = (uint32_t)rc;
    if (rc == canERR_NOMSG) {
        e->kind = kv_bus_event(c, &e->status, DL_RX_EMPTY);
        return;
    }
    if (rc != canOK) { e->kind = DL_RX_FATAL; return; }
    e->status = flags;
    if (flags & canMSGERR_OVERRUN) { e->kind = DL_RX_OVERRUN; return; }
    if (flags & canMSG_TXNACK) { e->kind = DL_RX_FATAL; return; }
    if (flags & (canMSG_ERROR_FRAME | canMSGERR_BUSERR)) {
        e->kind = kv_bus_event(c, &e->status, DL_RX_IGNORED);
        return;
    }
    // Local TXACK belongs to another handle; TXRQ only reports queue submission.
    if (flags & (canMSG_TXRQ | canMSG_LOCAL_TXACK | canMSG_DELAY_MSG)) { e->kind = DL_RX_IGNORED; return; }
    f->id.is_extended = !!(flags & canMSG_EXT);
    f->id.is_remote = !!(flags & canMSG_RTR);
    f->id.is_fd = !!(flags & canFDMSG_FDF);
    f->id.id = (uint32_t)id;
    for (dlc = 0; dlc < 16 && dlc_length[dlc] != bytes; ++dlc) {}
    f->dlc = dlc == 16 || (!f->id.is_fd && bytes > 8) ? 0xff : dlc;
    if (id < 0 || (unsigned long)id > 0x1ffffffful ||
        (!!(flags & canMSG_STD) == !!(flags & canMSG_EXT))) f->dlc = 0xff;
    if (f->dlc != 0xff) memcpy(f->data, payload, bytes);
    e->kind = flags & canMSG_TXACK ? DL_RX_TX_DONE : DL_RX_FRAME;
}

static int kv_wait(void* context, dl_event_t event, uint32_t ms)
{
#ifdef _WIN32
    struct kvaser_channel_t* c = context;
    HANDLE events[2] = {event, c->rx_event};
    DWORD rc = WaitForMultipleObjects(2, events, FALSE, ms);
    return rc == WAIT_OBJECT_0 || rc == WAIT_OBJECT_0 + 1 || rc == WAIT_TIMEOUT ? 0 : -1;
#else
    (void)context;
    return dl_event_wait(event, ms > 1 ? 1 : ms);
#endif
}

static dl_status_t kv_status(void* context, struct DL_ChannelStatus* status)
{
    struct kvaser_channel_t* c = context;
    unsigned long flags = 0;
    canStatus rc;
    if (c->handle == canINVALID_HANDLE || !c->on_bus) return DL_NOT_READY;
    rc = kvaser.read_status(c->handle, &flags);
    if (rc != canOK) return kv_result(rc, &status->driver_status);
    status->driver_status = (uint32_t)flags;
    if (flags & canSTAT_BUS_OFF) status->bus_state = DL_BUS_OFF;
    else if (flags & canSTAT_ERROR_PASSIVE) status->bus_state = DL_BUS_PASSIVE;
    else if (flags & canSTAT_ERROR_WARNING) status->bus_state = DL_BUS_WARNING;
    else if (flags & canSTAT_ERROR_ACTIVE) status->bus_state = DL_BUS_ACTIVE;
    return flags & (canSTAT_BUS_OFF | canSTAT_OVERRUN) ? DL_DRIVER_ERROR : DL_OK;
}

static dl_status_t kv_error_text(uint32_t status, char* text, size_t capacity)
{
    char buffer[256] = {0};
    size_t size;
    if ((int32_t)status > 0) snprintf(buffer, sizeof(buffer), "CANlib flags 0x%08lX", (unsigned long)status);
    else if (kvaser_load() || kvaser.error_text((canStatus)(int32_t)status, buffer, sizeof(buffer)) != canOK) {
        if ((int32_t)status != canERR_DRIVERLOAD) return DL_DRIVER_ERROR;
        snprintf(buffer, sizeof(buffer), "Unable to load canlib32.dll or required CANlib functions");
    }
    buffer[sizeof(buffer) - 1] = 0;
    size = strlen(buffer) + 1;
    if (size > capacity) return DL_BUFFER_TOO_SMALL;
    memcpy(text, buffer, size);
    return DL_OK;
}

const struct dl_backend_t dl_backend = {
    {KV_CAPS | DL_CAP_AUTO_ENUM | DL_CAP_ISO_CAN_FD | DL_CAP_NON_ISO_CAN_FD, "Kvaser"},
    kv_enumerate, kv_open, kv_init, kv_start, kv_stop, kv_close, kv_shutdown,
    kv_write, kv_read, kv_wait, kv_status, kv_error_text
};
