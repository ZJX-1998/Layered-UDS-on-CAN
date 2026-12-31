/*
*********************************************************************************************************
*                                        ControlCAN device adapter
* Description : Legacy VCI Classic CAN interface; share the physical device using reference counts.
* Notes       : The SDK has no global enumeration or independent TX completion. Explicitly probe devices and require caller selection of the confirmation mode.
*         Only USBCAN1 / USBCAN2 (types 3 / 4) using the documented SJA1000 BTR configuration are supported.
*********************************************************************************************************
*/
#include "controlcan_api.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
// ControlCAN capabilities, including explicit driver-reported transmission confirmation.
#define VCI_CAPS (DL_CAP_CLASSIC_CAN | DL_CAP_DRIVER_REPORTED_TX | DL_CAP_LISTEN_ONLY)
// Maximum ControlCAN device index representable in the common channel ID.
#define VCI_MAX_DEVICE_INDEX 0xffffffu
// Maximum number of ControlCAN frames fetched in one receive operation.
#define VCI_RX_BATCH 64u
// Reference-counted physical ControlCAN device state and serialization lock.
struct vci_device_t {
	int used; // Nonzero when the shared-device registry slot is allocated.
	// type: Native message flags or vendor device type.
	// index: Physical device index or selected test endpoint index.
	// refs: Number of current references to the physical ControlCAN device.
	uint32_t type, index, refs;
	dl_lock_t lock; // Exclusive synchronization object for shared state.
	VCI_BOARD_INFO info; // Native ControlCAN board information.
};
// Per-channel ControlCAN state and batched receive storage.
struct vci_channel_t {
	struct vci_device_t* device; // Shared physical ControlCAN device context.
	uint32_t channel; // Native physical channel identifier or zero-based channel index.
	// initialized: Nonzero when the channel has an initialization cleanup obligation.
	// active: Nonzero when the channel has been activated.
	int initialized, active;
	uint64_t next_error_check; // Next monotonic timestamp for ControlCAN error polling.
	VCI_CAN_OBJ rx[VCI_RX_BATCH]; // Driver receive batch or caller-owned TP receive storage.
	// rx_count: Number of buffered receive frames or recorded receive callbacks.
	// rx_index: Next unread entry in the receive batch.
	// last_error: Most recently sampled native ControlCAN error code.
	uint32_t rx_count, rx_index, last_error;
	int error_known; // Nonzero when an error-state sample is available.
};
//Look up, create and destroy entries only under Common's registry_lock. Serialize driver calls per physical device.
static struct vci_device_t devices[DL_MAX_CHANNELS]; // Reference-counted registry of physical ControlCAN devices.
/*
*********************************************************************************************************
*                                        vci_type_supported
* Description : Check whether a device type uses the supported USBCAN1 or USBCAN2 timing interface.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
* Return      : Nonzero if supported; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static int vci_type_supported(uint32_t type)
{ return type == VCI_USBCAN1 || type == VCI_USBCAN2; }
/*
*********************************************************************************************************
*                                        vci_id
* Description : Encode ControlCAN device type, device index and channel index as a common channel
*               identifier.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               channel : [I] Zero-based native channel index encoded in the low byte.
* Return      : Packed 64-bit identifier.
* Notes       : None.
*********************************************************************************************************
*/
static uint64_t vci_id(uint32_t type, uint32_t index, uint32_t channel)
{ return ((uint64_t)type << 32) | ((uint64_t)index << 8) | channel; }
/*
*********************************************************************************************************
*                                        vci_error
* Description : Query native ControlCAN error information, falling back when the query fails or has no
*               error code.
* Parameters  : d : [I] Shared device context; caller serializes driver access.
*               ch : [I] Zero-based channel index.
*               fallback : [I] Error code returned when native error information is unavailable.
* Return      : Native error code or supplied fallback.
* Notes       : None.
*********************************************************************************************************
*/
static uint32_t vci_error(struct vci_device_t* d, uint32_t ch, uint32_t fallback)
{
	VCI_ERR_INFO info = {0}; // Native ControlCAN error information.
	return vci.error(d->type, d->index, ch, &info) == STATUS_OK && info.ErrCode ? info.ErrCode : fallback;
}
/*
*********************************************************************************************************
*                                        vci_release
* Description : Release a reference to a shared ControlCAN device and close it when the final reference
*               is released.
* Parameters  : d : [I/O] Shared physical ControlCAN device context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; DL_DRIVER_ERROR if close fails.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_release(struct vci_device_t* d, uint32_t* status)
{
	if (d->refs > 1) { d->refs--; return DL_OK; }
	dl_lock(&d->lock);
	if (vci.close(d->type, d->index) != STATUS_OK) {
		*status = vci_error(d, UINT32_MAX, ERR_CMDFAILED);
		dl_unlock(&d->lock); return DL_DRIVER_ERROR;
	}
	dl_unlock(&d->lock); dl_lock_destroy(&d->lock);
	memset(d, 0, sizeof(*d)); return DL_OK;
}
/*
*********************************************************************************************************
*                                        vci_acquire
* Description : Locate or open a shared physical ControlCAN device and retain its reference.
* Parameters  : type : [I] Vendor device type, frame flags or addressing type.
*               index : [I] Zero-based physical device or fixture index.
*               device : [O] Destination for the acquired shared device context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_acquire(uint32_t type, uint32_t index, struct vci_device_t** device, uint32_t* status)
{
	// i: Current loop or array index.
	// slot: Selected registry or insertion index.
	uint32_t i, slot = DL_MAX_CHANNELS;
	struct vci_device_t* d; // Reference-counted physical ControlCAN device context.
	if (!vci_type_supported(type)) return DL_NOT_SUPPORTED;
	if (index > VCI_MAX_DEVICE_INDEX) return DL_INVALID_PARAM;
	if (controlcan_load()) { *status = ERR_LOADKERNELDLL; return DL_DRIVER_ERROR; }
	for (i = 0; i < DL_MAX_CHANNELS; ++i) {
		if (devices[i].used && devices[i].type == type && devices[i].index == index) {
			d = &devices[i];
			if (!d->refs) {
				//A previous probe failed to close; clear the orphaned entry before reopening.
				if (vci_release(d, status) != DL_OK) return DL_DRIVER_ERROR;
				slot = i; break;
			}
			d->refs++; *device = d; return DL_OK;
		}
		if (!devices[i].used && slot == DL_MAX_CHANNELS) slot = i;
	}
	if (slot == DL_MAX_CHANNELS) return DL_RESOURCE_ERROR;
	d = &devices[slot];
	if (dl_lock_init(&d->lock)) return DL_RESOURCE_ERROR;
	d->type = type; d->index = index;
	if (vci.open(type, index, 0) != STATUS_OK) {
		*status = vci_error(d, UINT32_MAX, ERR_DEVICEOPEN);
		dl_lock_destroy(&d->lock); memset(d, 0, sizeof(*d)); return DL_DRIVER_ERROR;
	}
	d->used = 1; d->refs = 1;
	if (vci.board_info(type, index, &d->info) != STATUS_OK || !d->info.can_Num) {
		*status = vci_error(d, UINT32_MAX, ERR_CMDFAILED);
		if (vci_release(d, status) != DL_OK) d->refs = 0; //Shutdown can retry cleanup.
		return DL_DRIVER_ERROR;
	}
	*device = d; return DL_OK;
}
/*
*********************************************************************************************************
*                                        vci_enumerate
* Description : Probe an explicitly selected ControlCAN device and enumerate its physical CAN channels.
* Parameters  : selector : [I] Optional manual vendor device selection.
*               out : [O] Channel records, or NULL to query the count without copying.
*               cap : [I] Number of channel records that the output array can hold.
*               count : [O] Required or returned channel count.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_enumerate(const struct DL_DeviceSelector* selector, struct DL_ChannelInfo* out,
	uint32_t cap, uint32_t* count, uint32_t* status)
{
	struct vci_device_t* d; // Reference-counted physical ControlCAN device context.
	// rc: DL operation status.
	// cleanup: Result of releasing a temporarily acquired physical device.
	dl_status_t rc, cleanup;
	uint32_t i; // Current loop or array index.
	if (!selector) return DL_NOT_SUPPORTED;
	rc = vci_acquire(selector->device_type, selector->device_index, &d, status);
	if (rc != DL_OK) return rc;
	*count = d->info.can_Num;
	if (out && cap < *count) rc = DL_BUFFER_TOO_SMALL;
	else if (out) for (i = 0; i < *count; ++i) {
		memset(&out[i], 0, sizeof(out[i]));
		out[i].channel_id = vci_id(d->type, d->index, i);
		out[i].capabilities = VCI_CAPS;
		out[i].channel_condition = DL_CHANNEL_UNKNOWN;
		snprintf(out[i].device_name, sizeof(out[i].device_name), "%.*s", (int)sizeof(d->info.str_hw_Type), d->info.str_hw_Type);
		snprintf(out[i].channel_name, sizeof(out[i].channel_name), "CAN %u", i + 1);
		snprintf(out[i].serial_number, sizeof(out[i].serial_number), "%.*s", (int)sizeof(d->info.str_Serial_Num), d->info.str_Serial_Num);
	}
	cleanup = vci_release(d, status);
	if (cleanup != DL_OK) { d->refs = 0; return cleanup; }
	return rc;
}
/*
*********************************************************************************************************
*                                        vci_open
* Description : Decode a common channel ID, acquire the shared device and allocate a per-channel
*               context.
* Parameters  : id : [I] Backend-defined physical channel identifier.
*               context : [O] Destination for the newly allocated backend context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_open(uint64_t id, void** context, uint32_t* status)
{
	struct vci_channel_t* c = calloc(1, sizeof(*c)); // ControlCAN backend context for the selected physical channel.
	dl_status_t rc; // DL operation status.
	if (!c) return DL_RESOURCE_ERROR;
	rc = vci_acquire((uint32_t)(id >> 32), (uint32_t)((id >> 8) & VCI_MAX_DEVICE_INDEX), &c->device, status);
	if (rc != DL_OK) { free(c); return rc; }
	c->channel = (uint32_t)(id & 0xffu);
	if (c->channel >= c->device->info.can_Num) {
		if (vci_release(c->device, status) != DL_OK) { c->device->refs = 0; free(c); return DL_DRIVER_ERROR; }
		free(c); return DL_INVALID_PARAM;
	}
	*context = c; return DL_OK;
}
/*
*********************************************************************************************************
*                                        vci_init
* Description : Configure Classic CAN bit timing and acceptance filter for the chosen channel.
* Parameters  : context : [I/O] Opaque backend or application context.
*               config : [I] Requested channel configuration.
*               event : [I] Worker wake event handle.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL initialization error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_init(void* context, const struct DL_ChannelConfig* config, dl_event_t event, uint32_t* status)
{
	struct vci_channel_t* c = context; // ControlCAN backend context for the selected physical channel.
	struct vci_device_t* d = c->device; // Reference-counted physical ControlCAN device context.
	VCI_INIT_CONFIG init = {0}; // Native CAN initialization configuration or mock initialization state.
	// btr: Classic CAN BTR register encoding.
	// actual: Actual calculated sample point in permille.
	uint16_t btr, actual;
	DWORD rc; // Status returned by the current API or native operation.
	(void)event;
	if (dl_calc_classic(config->arbitration_bitrate, config->arbitration_sample_point_permille, &btr, &actual))
		return DL_INVALID_PARAM;
	init.AccMask = UINT32_MAX; init.Filter = 1;
	init.Timing0 = (BYTE)(btr >> 8); init.Timing1 = (BYTE)btr;
	init.Mode = config->listen_only ? 1 : 0;
	dl_lock(&d->lock);
	//Retain the reset cleanup obligation even when InitCAN reports an error.
	c->initialized = 1;
	rc = vci.init(d->type, d->index, c->channel, &init);
	if (rc != STATUS_OK) *status = vci_error(d, c->channel, ERR_CMDFAILED);
	dl_unlock(&d->lock);
	return rc == STATUS_OK ? DL_OK : DL_DRIVER_ERROR;
}
/*
*********************************************************************************************************
*                                        vci_start
* Description : Clear queued frames and activate the selected ControlCAN channel.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; DL_DRIVER_ERROR on failure.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_start(void* context, uint32_t* status)
{
	struct vci_channel_t* c = context; // ControlCAN backend context for the selected physical channel.
	struct vci_device_t* d = c->device; // Reference-counted physical ControlCAN device context.
	DWORD rc; // Status returned by the current API or native operation.
	dl_lock(&d->lock);
	rc = vci.clear(d->type, d->index, c->channel);
	if (rc == STATUS_OK) rc = vci.start(d->type, d->index, c->channel);
	if (rc != STATUS_OK) *status = vci_error(d, c->channel, ERR_CMDFAILED);
	else c->active = 1;
	dl_unlock(&d->lock);
	return rc == STATUS_OK ? DL_OK : DL_DRIVER_ERROR;
}
/*
*********************************************************************************************************
*                                        vci_stop
* Description : Reset the selected ControlCAN channel and clear its receive state.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success or if already stopped; DL_DRIVER_ERROR otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_stop(void* context, uint32_t* status)
{
	struct vci_channel_t* c = context; // ControlCAN backend context for the selected physical channel.
	struct vci_device_t* d = c->device; // Reference-counted physical ControlCAN device context.
	DWORD rc; // Status returned by the current API or native operation.
	if (!c->initialized) return DL_OK;
	dl_lock(&d->lock);
	rc = vci.reset(d->type, d->index, c->channel);
	if (rc != STATUS_OK) *status = vci_error(d, c->channel, ERR_CMDFAILED);
	else { c->initialized = c->active = 0; c->rx_count = c->rx_index = 0; }
	dl_unlock(&d->lock);
	return rc == STATUS_OK ? DL_OK : DL_DRIVER_ERROR;
}
/*
*********************************************************************************************************
*                                        vci_close
* Description : Stop the channel, release its shared device reference and free its context on success.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; DL_DRIVER_ERROR on failure.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_close(void* context, uint32_t* status)
{
	struct vci_channel_t* c = context; // ControlCAN backend context for the selected physical channel.
	dl_status_t rc; // DL operation status.
	if (vci_stop(c, status) != DL_OK && c->device->refs > 1) return DL_DRIVER_ERROR;
	//Allow CloseDevice to release the last physical channel even if Reset fails.
	rc = vci_release(c->device, status);
	if (rc == DL_OK) free(c);
	return rc;
}
/*
*********************************************************************************************************
*                                        vci_shutdown
* Description : Retry cleanup of orphaned device entries and unload the ControlCAN API.
* Parameters  : None.
* Return      : DL_OK on success; DL_DRIVER_ERROR if resources remain or close fails.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_shutdown(void)
{
	// i: Current loop or array index.
	// status: Native driver status, queried channel status or current error code.
	uint32_t i, status = 0;
	for (i = 0; i < DL_MAX_CHANNELS; ++i)
		if (devices[i].used && (devices[i].refs || vci_release(&devices[i], &status) != DL_OK)) return DL_DRIVER_ERROR;
	controlcan_unload(); return DL_OK;
}
/*
*********************************************************************************************************
*                                        vci_write
* Description : Submit one Classic CAN frame via ControlCAN before the deadline.
* Parameters  : context : [I/O] Opaque backend or application context.
*               f : [I] CAN frame associated with the operation.
*               deadline : [I] Absolute submission deadline in microseconds.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_TX_REPORTED on driver-reported success; DL_TX_EXPIRED or DL_TX_ERROR otherwise.
* Notes       : The SDK does not provide an independent transmit-completion event.
*********************************************************************************************************
*/
static dl_tx_result_t vci_write(void* context, const struct tp_can_frame_t* f, uint64_t deadline, uint32_t* status)
{
	struct vci_channel_t* c = context; // ControlCAN backend context for the selected physical channel.
	struct vci_device_t* d = c->device; // Reference-counted physical ControlCAN device context.
	VCI_CAN_OBJ m = {0}; // Native ControlCAN Classic CAN frame.
	ULONG sent; // Driver-reported count of submitted frames.
	uint64_t now; // Current monotonic clock sample in microseconds.
	m.ID = f->id.id; m.ExternFlag = f->id.is_extended; m.DataLen = f->dlc;
	m.SendType = 1; //Use single-shot transmission to avoid prolonged driver retransmission; the returned count is not an independent TX completion.
	memcpy(m.Data, f->data, f->dlc);
	dl_lock(&d->lock);
	now = dl_clock_us();
	if (!now || now > deadline) { dl_unlock(&d->lock); return now ? DL_TX_EXPIRED : DL_TX_ERROR; }
	sent = vci.transmit(d->type, d->index, c->channel, &m, 1);
	if (sent != 1) *status = vci_error(d, c->channel, ERR_CMDFAILED);
	dl_unlock(&d->lock);
	return sent == 1 ? DL_TX_REPORTED : DL_TX_ERROR;
}
/*
*********************************************************************************************************
*                                        vci_classify
* Description : Translate ControlCAN error bits to a common receive-event kind.
* Parameters  : status : [I] Native driver status or error code.
* Return      : Common receive-event classification.
* Notes       : None.
*********************************************************************************************************
*/
static dl_rx_kind_t vci_classify(uint32_t status)
{
	if (status & (ERR_CAN_OVERFLOW | ERR_CAN_BUFFER_OVERFLOW | ERR_BUFFEROVERFLOW)) return DL_RX_OVERRUN;
	if (status & ~(ERR_CAN_ERRALARM | ERR_CAN_PASSIVE | ERR_CAN_LOSE | ERR_CAN_BUSERR)) return DL_RX_FATAL;
	return status ? DL_RX_WARNING : DL_RX_EMPTY;
}
/*
*********************************************************************************************************
*                                        vci_read
* Description : Periodically sample native errors and fetch queued received CAN frames in batches.
* Parameters  : context : [I/O] Opaque backend or application context.
*               e : [O] Destination for the translated receive/confirmation event.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void vci_read(void* context, struct dl_rx_event_t* e)
{
	struct vci_channel_t* c = context; // ControlCAN backend context for the selected physical channel.
	struct vci_device_t* d = c->device; // Reference-counted physical ControlCAN device context.
	uint64_t now = dl_clock_us(); // Current monotonic clock sample in microseconds.
	if (now >= c->next_error_check || !now) {
		VCI_ERR_INFO info = {0}; // Native ControlCAN error information.
		c->next_error_check = now + 10000;
		dl_lock(&d->lock);
		if (vci.error(d->type, d->index, c->channel, &info) != STATUS_OK) {
			e->status = ERR_CMDFAILED; e->kind = DL_RX_FATAL;
		} else {
			e->status = info.ErrCode; e->kind = vci_classify(e->status);
		}
		c->last_error = e->status; c->error_known = 1;
		dl_unlock(&d->lock);
		if (e->kind != DL_RX_EMPTY) return;
	}
	if (c->rx_index == c->rx_count) {
		ULONG n; // Number of native frames returned by the batch receive call.
		dl_lock(&d->lock);
		n = vci.receive(d->type, d->index, c->channel, c->rx, VCI_RX_BATCH, 0);
		if (n > VCI_RX_BATCH) {
			e->status = vci_error(d, c->channel, ERR_CMDFAILED);
			c->last_error = e->status; c->error_known = 1;
			e->kind = vci_classify(e->status);
			if (e->kind != DL_RX_OVERRUN) e->kind = DL_RX_FATAL;
		}
		dl_unlock(&d->lock);
		if (n > VCI_RX_BATCH) return;
		c->rx_count = (uint32_t)n; c->rx_index = 0;
	}
	if (c->rx_index < c->rx_count) {
		const VCI_CAN_OBJ* m = &c->rx[c->rx_index++]; // Native ControlCAN Classic CAN frame.
		e->kind = DL_RX_FRAME; e->frame.id.id = m->ID;
		e->frame.id.is_extended = m->ExternFlag; e->frame.id.is_remote = m->RemoteFlag;
		e->frame.dlc = m->DataLen <= 8 ? m->DataLen : 0xff;
		if (m->DataLen <= 8) memcpy(e->frame.data, m->Data, m->DataLen);
	}
}
/*
*********************************************************************************************************
*                                        vci_wait
* Description : Wait for the wake event for at most one millisecond to support polling-only reception.
* Parameters  : context : [I] Opaque backend or application context.
*               event : [I] Worker wake event handle.
*               ms : [I] Relative duration in milliseconds.
* Return      : Zero on wake or timeout; nonzero on failure.
* Notes       : None.
*********************************************************************************************************
*/
static int vci_wait(void* context, dl_event_t event, uint32_t ms)
{ (void)context; return dl_event_wait(event, ms > 1 ? 1 : ms); }
/*
*********************************************************************************************************
*                                        vci_status
* Description : Report available cached ControlCAN error and bus state without consuming driver error
*               information.
* Parameters  : context : [I] Opaque backend or application context.
*               status : [I/O] Channel status record to supplement with available native bus state.
* Return      : DL_OK, DL_NOT_READY or DL_DRIVER_ERROR.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_status(void* context, struct DL_ChannelStatus* status)
{
	struct vci_channel_t* c = context; // ControlCAN backend context for the selected physical channel.
	//Do not consume the driver's last error state; the absence of an error record does not prove ERROR_ACTIVE.
	if (!c->active || !c->error_known) return DL_NOT_READY;
	status->driver_status = c->last_error;
	if (c->last_error & ERR_CAN_BUSOFF) status->bus_state = DL_BUS_OFF;
	else if (c->last_error & ERR_CAN_PASSIVE) status->bus_state = DL_BUS_PASSIVE;
	else if (c->last_error & ERR_CAN_ERRALARM) status->bus_state = DL_BUS_WARNING;
	return vci_classify(c->last_error) == DL_RX_FATAL || vci_classify(c->last_error) == DL_RX_OVERRUN ? DL_DRIVER_ERROR : DL_OK;
}
/*
*********************************************************************************************************
*                                        vci_error_text
* Description : Format a native ControlCAN error code and descriptive reason.
* Parameters  : status : [I] Native driver status or error code.
*               text : [O] Destination text buffer.
*               capacity : [I] Text buffer capacity in bytes.
* Return      : DL_OK on success; DL_BUFFER_TOO_SMALL if the text cannot fit.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vci_error_text(uint32_t status, char* text, size_t capacity)
{
	int n; // Formatted error-string length returned by snprintf.
	const char* reason /* Descriptive error reason selected from native error flags. */ = (status & ERR_CAN_BUSOFF) ? "bus off" :
		(status & (ERR_CAN_OVERFLOW | ERR_CAN_BUFFER_OVERFLOW | ERR_BUFFEROVERFLOW)) ? "overrun" :
		(status & ERR_DEVICENOTEXIST) ? "device not found" :
		(status & ERR_LOADKERNELDLL) ? "driver load failed" :
		(status & ERR_DEVICEOPENED) ? "device already open" :
		(status & ERR_DEVICEOPEN) ? "device open failed" :
		status ? "driver error (see ControlCAN.h)" : "OK";
	n = snprintf(text, capacity, "ControlCAN 0x%08X: %s", status, reason);
	return n < 0 || (size_t)n >= capacity ? DL_BUFFER_TOO_SMALL : DL_OK;
}
const struct dl_backend_t dl_backend /* Backend function table and advertised device capabilities. */ = {
	{VCI_CAPS | DL_CAP_MANUAL_ENUM, "ControlCAN"},
	vci_enumerate, vci_open, vci_init, vci_start, vci_stop, vci_close, vci_shutdown,
	vci_write, vci_read, vci_wait, vci_status, vci_error_text
};
