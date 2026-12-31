/*
*********************************************************************************************************
*                                        PEAK device adapter
* Description : PCAN-Basic API, physical channel enumeration, CAN/CAN FD configuration and Echo event translation.
* Notes       : Common handles lifecycle, logical link routing, threads and TP callback pointers.
*********************************************************************************************************
*/
#include "dl_backend.h"
#include "pcan_api.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

// Base PEAK capability flags common to Classic CAN and supported FD channels.
#define PEAK_CAPS (DL_CAP_CLASSIC_CAN | DL_CAP_TX_CONFIRM | DL_CAP_RX_EVENT | DL_CAP_LISTEN_ONLY)
// Per-channel PCAN context and applied configuration.
struct peak_channel_t {
	TPCANHandle channel; // Native physical channel identifier or zero-based channel index.
	struct DL_ChannelConfig config; // CAN channel initialization configuration.
	uint32_t caps; // Reported backend capability flags or capability structure.
	int initialized; // Nonzero when the channel has an initialization cleanup obligation.
};

/*
*********************************************************************************************************
*                                        peak_enumerate
* Description : Query attached PCAN channels and translate their capabilities and conditions.
* Parameters  : selector : [I] Optional manual vendor device selection.
*               out : [O] Channel records, or NULL to query the count without copying.
*               capacity : [I] Number of channel records that the output array can hold.
*               count : [O] Required or returned channel count.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL enumeration error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_enumerate(const struct DL_DeviceSelector* selector, struct DL_ChannelInfo* out,
	uint32_t capacity, uint32_t* count, uint32_t* status)
{
	TPCANChannelInformation* list; // Dynamically allocated or fixed channel information array.
	// n: Initial number of attached PCAN channels.
	// check: Repeated attached-channel count used to detect enumeration changes.
	DWORD n = 0, check = 0;
	uint32_t i; // Current loop or array index.
	if (selector) return DL_NOT_SUPPORTED;
	if (pcan_load()) { *status = PCAN_ERROR_NODRIVER; return DL_DRIVER_ERROR; }
	*status = pcan.get_value(PCAN_NONEBUS, PCAN_ATTACHED_CHANNELS_COUNT, &n, sizeof(n));
	if (*status) return DL_DRIVER_ERROR;
	*count = n;
	if (!n || !out) return DL_OK;
	if (n > 4096) return DL_RESOURCE_ERROR;
	if (capacity < n) return DL_BUFFER_TOO_SMALL;
	list = calloc(n, sizeof(*list));
	if (!list) return DL_RESOURCE_ERROR;
	*status = pcan.get_value(PCAN_NONEBUS, PCAN_ATTACHED_CHANNELS, list, (DWORD)(n * sizeof(*list)));
	if (!*status) *status = pcan.get_value(PCAN_NONEBUS, PCAN_ATTACHED_CHANNELS_COUNT, &check, sizeof(check));
	if (*status) { free(list); return DL_DRIVER_ERROR; }
	if (n != check) { *count = check; free(list); return DL_BUSY; }
	for (i = 0; i < n; ++i) {
		memset(&out[i], 0, sizeof(out[i]));
		out[i].channel_id = list[i].channel_handle;
		out[i].capabilities = PEAK_CAPS | ((list[i].device_features & FEATURE_FD_CAPABLE) ? DL_CAP_ISO_CAN_FD : 0);
		out[i].channel_condition = list[i].channel_condition == PCAN_CHANNEL_AVAILABLE ? DL_CHANNEL_AVAILABLE :
			(list[i].channel_condition & PCAN_CHANNEL_OCCUPIED) ? DL_CHANNEL_OCCUPIED : DL_CHANNEL_UNKNOWN;
		snprintf(out[i].device_name, sizeof(out[i].device_name), "%.*s", (int)sizeof(list[i].device_name), list[i].device_name);
		snprintf(out[i].channel_name, sizeof(out[i].channel_name), "PCAN 0x%04X", (unsigned)list[i].channel_handle);
		//PCAN device_id is configurable and must not be treated as the hardware serial number.
	}
	free(list); return DL_OK;
}
/*
*********************************************************************************************************
*                                        peak_open
* Description : Verify the numeric PCAN handle against enumeration and allocate a backend channel
*               context.
* Parameters  : id : [I] Backend-defined physical channel identifier.
*               context : [O] Destination for the newly allocated backend context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_open(uint64_t id, void** context, uint32_t* status)
{
	struct peak_channel_t* c; // PCAN backend context for the selected physical channel.
	struct DL_ChannelInfo* list; // Channel enumeration output record or array.
	// count: Number of available, queued or processed items.
	// i: Current loop or array index.
	// capacity: Allocated output buffer capacity in elements or bytes as specified by the API.
	uint32_t count, i, capacity;
	dl_status_t rc; // DL operation status.
	if (id > UINT16_MAX) return DL_INVALID_PARAM;
	rc = peak_enumerate(NULL, NULL, 0, &count, status);
	if (rc != DL_OK) return rc;
	if (!count) return DL_INVALID_PARAM;
	if (count > 4096) return DL_RESOURCE_ERROR;
	capacity = count;
	list = calloc(count, sizeof(*list));
	if (!list) return DL_RESOURCE_ERROR;
	rc = peak_enumerate(NULL, list, capacity, &count, status);
	if (rc != DL_OK) { free(list); return rc; }
	for (i = 0; i < count; ++i) if (list[i].channel_id == id) break;
	if (i == count) { free(list); return DL_INVALID_PARAM; }
	c = calloc(1, sizeof(*c));
	if (!c) { free(list); return DL_RESOURCE_ERROR; }
	c->channel = (TPCANHandle)id; c->caps = list[i].capabilities;
	*context = c; free(list); return DL_OK;
}
/*
*********************************************************************************************************
*                                        peak_init
* Description : Configure PCAN Classic CAN or CAN FD timing, receive notifications and verified Echo
*               confirmation.
* Parameters  : context : [I/O] Opaque backend or application context.
*               config : [I] Requested channel configuration.
*               event : [I] Worker wake event handle.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL initialization error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_init(void* context, const struct DL_ChannelConfig* config, dl_event_t event, uint32_t* status)
{
	struct peak_channel_t* c = context; // PCAN backend context for the selected physical channel.
	// btr: Classic CAN BTR register encoding.
	// actual: Actual calculated sample point in permille.
	uint16_t btr = 0, actual;
	char fd[256]; // Buffer for the formatted PCAN CAN FD timing string.
	// on: Native PCAN parameter-enable value.
	// off: Native PCAN parameter-disable value.
	DWORD on = PCAN_PARAMETER_ON, off = PCAN_PARAMETER_OFF;
	DWORD listen = config->listen_only ? on : off; // Native PCAN listen-only parameter value.
	if (config->can_mode == DL_CLASSIC_CAN) {
		if (dl_calc_classic(config->arbitration_bitrate, config->arbitration_sample_point_permille, &btr, &actual))
			return DL_INVALID_PARAM;
	} else if (!(c->caps & DL_CAP_ISO_CAN_FD)) return DL_NOT_SUPPORTED;
	else if (dl_calc_fd(config->arbitration_bitrate, config->arbitration_sample_point_permille,
		config->data_bitrate, config->data_sample_point_permille, fd, sizeof(fd))) return DL_INVALID_PARAM;
	c->config = *config;
	*status = pcan.set_value(c->channel, PCAN_BITRATE_ADAPTING, &off, sizeof(off));
	if (*status && *status != PCAN_ERROR_ILLPARAMTYPE && *status != PCAN_ERROR_ILLOPERATION) return DL_DRIVER_ERROR;
	*status = pcan.set_value(c->channel, PCAN_LISTEN_ONLY, &listen, sizeof(listen));
	if (*status) return DL_DRIVER_ERROR;
	*status = config->can_mode == DL_CLASSIC_CAN ? pcan.initialize(c->channel, btr, 0, 0, 0) :
		pcan.initialize_fd(c->channel, fd);
	if (!*status || *status == PCAN_ERROR_CAUTION) c->initialized = 1;
	if (*status) return DL_DRIVER_ERROR;
	*status = pcan.set_value(c->channel, PCAN_RECEIVE_STATUS, &on, sizeof(on));
	if (*status) return DL_DRIVER_ERROR;
	if (!config->listen_only) {
		*status = pcan.set_value(c->channel, PCAN_ALLOW_ECHO_FRAMES, &on, sizeof(on));
		if (*status) return DL_NOT_SUPPORTED;
	}
	*status = pcan.set_value(c->channel, PCAN_BUSOFF_AUTORESET, &off, sizeof(off));
	if (*status) return DL_DRIVER_ERROR;
	*status = pcan.set_value(c->channel, PCAN_RECEIVE_EVENT, &event, sizeof(event));
	return *status ? DL_DRIVER_ERROR : DL_OK;
}
/*
*********************************************************************************************************
*                                        peak_start
* Description : Check that PCAN initialization has completed; initialization already activates the
*               channel.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK if initialized; DL_NOT_READY otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_start(void* context, uint32_t* status)
{
	struct peak_channel_t* c = context; // PCAN backend context for the selected physical channel.
	(void)status; return c->initialized ? DL_OK : DL_NOT_READY;
}
/*
*********************************************************************************************************
*                                        peak_stop
* Description : Uninitialize the selected PCAN channel without affecting other channels.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success or if already stopped; DL_DRIVER_ERROR on failure.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_stop(void* context, uint32_t* status)
{
	struct peak_channel_t* c = context; // PCAN backend context for the selected physical channel.
	if (!c->initialized) return DL_OK;
	*status = pcan.uninitialize(c->channel);
	if (*status) return DL_DRIVER_ERROR;
	c->initialized = 0; return DL_OK;
}
/*
*********************************************************************************************************
*                                        peak_close
* Description : Stop the PCAN channel and free its context on success.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; DL_DRIVER_ERROR on failure.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_close(void* context, uint32_t* status)
{
	dl_status_t rc = peak_stop(context, status); // DL operation status.
	if (rc == DL_OK) free(context);
	return rc;
}
/*
*********************************************************************************************************
*                                        peak_shutdown
* Description : Clear the PCAN API table and unload the native module.
* Parameters  : None.
* Return      : DL_OK.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_shutdown(void) { pcan_unload(); return DL_OK; }

/*
*********************************************************************************************************
*                                        peak_write
* Description : Encode the portable CAN frame as a PCAN message and submit before the deadline.
* Parameters  : context : [I/O] Opaque backend or application context.
*               f : [I] CAN frame associated with the operation.
*               deadline : [I] Absolute submission deadline in microseconds.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_TX_PENDING on accepted submission, DL_TX_BUSY, DL_TX_EXPIRED or DL_TX_ERROR.
* Notes       : None.
*********************************************************************************************************
*/
static dl_tx_result_t peak_write(void* context, const struct tp_can_frame_t* f, uint64_t deadline, uint32_t* status)
{
	struct peak_channel_t* c = context; // PCAN backend context for the selected physical channel.
	uint8_t type = f->id.is_extended ? PCAN_MESSAGE_EXTENDED : PCAN_MESSAGE_STANDARD; // Native PCAN message-type flag bits.
	uint64_t now; // Current monotonic clock sample in microseconds.
	if (c->config.can_mode != DL_CLASSIC_CAN) {
		TPCANMsgFD m = {0}; // Native PCAN CAN FD message.
		m.ID = f->id.id; m.DLC = f->dlc;
		m.MSGTYPE = type | (f->id.is_fd ? PCAN_MESSAGE_FD : 0) |
			(f->id.is_fd && c->config.brs ? PCAN_MESSAGE_BRS : 0);
		memcpy(m.DATA, f->data, dlc_length[f->dlc]);
		now = dl_clock_us(); if (!now) return DL_TX_ERROR; if (now > deadline) return DL_TX_EXPIRED;
		*status = pcan.write_fd(c->channel, &m);
	} else {
		TPCANMsg m = {0}; // Native PCAN Classic CAN message.
		m.ID = f->id.id; m.LEN = f->dlc; m.MSGTYPE = type;
		memcpy(m.DATA, f->data, f->dlc);
		now = dl_clock_us(); if (!now) return DL_TX_ERROR; if (now > deadline) return DL_TX_EXPIRED;
		*status = pcan.write(c->channel, &m);
	}
	if (!*status) return DL_TX_PENDING;
	return *status == PCAN_ERROR_QXMTFULL || *status == PCAN_ERROR_XMTFULL ? DL_TX_BUSY : DL_TX_ERROR;
}
/*
*********************************************************************************************************
*                                        peak_error
* Description : Classify a PCAN status as an empty queue, warning, overrun, ignored event or fatal
*               error.
* Parameters  : status : [I] Native driver status or error code.
* Return      : Common receive-event classification.
* Notes       : None.
*********************************************************************************************************
*/
static dl_rx_kind_t peak_error(uint32_t status)
{
	if (status & (PCAN_ERROR_OVERRUN | PCAN_ERROR_QOVERRUN)) return DL_RX_OVERRUN;
	if (status == PCAN_ERROR_QRCVEMPTY) return DL_RX_EMPTY;
	if (status & ~(PCAN_ERROR_BUSLIGHT | PCAN_ERROR_BUSHEAVY | PCAN_ERROR_BUSPASSIVE | PCAN_ERROR_QRCVEMPTY))
		return DL_RX_FATAL;
	return status ? DL_RX_WARNING : DL_RX_IGNORED;
}
/*
*********************************************************************************************************
*                                        peak_read
* Description : Read one PCAN frame or event, distinguish Echo from bus input and translate it into a
*               common event.
* Parameters  : context : [I/O] Opaque backend or application context.
*               e : [O] Destination for the translated receive/confirmation event.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void peak_read(void* context, struct dl_rx_event_t* e)
{
	struct peak_channel_t* c = context; // PCAN backend context for the selected physical channel.
	struct tp_can_frame_t* f = &e->frame; // CAN frame, native message or function address associated with the operation.
	uint8_t type; // Native PCAN message-type flag bits.
	if (c->config.can_mode != DL_CLASSIC_CAN) {
		TPCANMsgFD m = {0}; // Native PCAN CAN FD message.
		e->status = pcan.read_fd(c->channel, &m, NULL);
		if (e->status) { e->kind = peak_error(e->status); return; }
		type = m.MSGTYPE; f->id.id = m.ID; f->dlc = m.DLC;
		if (m.DLC <= 15) memcpy(f->data, m.DATA, dlc_length[m.DLC]);
	} else {
		TPCANMsg m = {0}; // Native PCAN Classic CAN message.
		e->status = pcan.read(c->channel, &m, NULL);
		if (e->status) { e->kind = peak_error(e->status); return; }
		type = m.MSGTYPE; f->id.id = m.ID; f->dlc = m.LEN <= 8 ? m.LEN : 0xff;
		if (m.LEN <= 8) memcpy(f->data, m.DATA, m.LEN);
	}
	f->id.is_extended = !!(type & PCAN_MESSAGE_EXTENDED);
	f->id.is_fd = !!(type & PCAN_MESSAGE_FD);
	f->id.is_remote = !!(type & PCAN_MESSAGE_RTR);
	if (type & PCAN_MESSAGE_STATUS) {
		e->status = pcan.get_status(c->channel); e->kind = peak_error(e->status);
	} else if (type & PCAN_MESSAGE_ERRFRAME) e->kind = DL_RX_IGNORED;
	else if (type & PCAN_MESSAGE_ECHO) e->kind = DL_RX_TX_DONE;
	else e->kind = DL_RX_FRAME;
}
/*
*********************************************************************************************************
*                                        peak_wait
* Description : Wait for the PCAN receive or lifecycle wake event.
* Parameters  : context : [I] Opaque backend or application context.
*               event : [I] Worker wake event handle.
*               ms : [I] Relative duration in milliseconds.
* Return      : Zero on wake or timeout; nonzero on wait failure.
* Notes       : None.
*********************************************************************************************************
*/
static int peak_wait(void* context, dl_event_t event, uint32_t ms)
{ (void)context; return dl_event_wait(event, ms); }
/*
*********************************************************************************************************
*                                        peak_status
* Description : Read the current PCAN channel status and translate bus state.
* Parameters  : context : [I] Opaque backend or application context.
*               status : [I/O] Channel status record to supplement with available native bus state.
* Return      : DL_OK on success; DL_NOT_READY or DL_DRIVER_ERROR otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_status(void* context, struct DL_ChannelStatus* status)
{
	struct peak_channel_t* c = context; // PCAN backend context for the selected physical channel.
	uint32_t rc; // Status returned by the current API or native operation.
	if (!c->initialized) return DL_NOT_READY;
	rc = status->driver_status = pcan.get_status(c->channel);
	if (rc & PCAN_ERROR_BUSOFF) status->bus_state = DL_BUS_OFF;
	else if (rc & PCAN_ERROR_BUSPASSIVE) status->bus_state = DL_BUS_PASSIVE;
	else if (rc & (PCAN_ERROR_BUSLIGHT | PCAN_ERROR_BUSHEAVY)) status->bus_state = DL_BUS_WARNING;
	else if (!rc) status->bus_state = DL_BUS_ACTIVE;
	return peak_error(rc) == DL_RX_FATAL || peak_error(rc) == DL_RX_OVERRUN ? DL_DRIVER_ERROR : DL_OK;
}
/*
*********************************************************************************************************
*                                        peak_error_text
* Description : Retrieve PCAN-Basic error text and copy it to the caller's buffer.
* Parameters  : status : [I] Native driver status or error code.
*               text : [O] Destination text buffer.
*               cap : [I] Text buffer capacity in bytes.
* Return      : DL_OK on success; DL_BUFFER_TOO_SMALL or DL_DRIVER_ERROR otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t peak_error_text(uint32_t status, char* text, size_t cap)
{
	char buffer[MAX_LENGTH_VERSION_STRING] = {0}; // Temporary vendor error-text buffer.
	size_t n; // Required error-string length including its terminating null byte.
	if (pcan_load() || pcan.error_text(status, 0x09, buffer)) return DL_DRIVER_ERROR;
	buffer[sizeof(buffer)-1] = 0; n = strlen(buffer) + 1;
	if (n > cap) return DL_BUFFER_TOO_SMALL;
	memcpy(text, buffer, n); return DL_OK;
}
const struct dl_backend_t dl_backend /* Backend function table and advertised device capabilities. */ = {
	{PEAK_CAPS | DL_CAP_AUTO_ENUM | DL_CAP_ISO_CAN_FD, "Peak"},
	peak_enumerate, peak_open, peak_init, peak_start, peak_stop, peak_close, peak_shutdown,
	peak_write, peak_read, peak_wait, peak_status, peak_error_text
};
