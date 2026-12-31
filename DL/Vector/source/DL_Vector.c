/*
*********************************************************************************************************
*                                        Vector device adapter
* Description : XL Driver Library: one port per physical channel; use Classic TX_COMPLETED or FD TX_OK confirmations.
* Notes       : Initialization access is required; do not silently inherit another application's bitrate.
*********************************************************************************************************
*/
#include "vector_api.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
// Marker used to distinguish encoded XL chip-state information from native status.
#define VECTOR_CHIP_STATUS 0x10000u
// Marker used to distinguish encoded XL CAN errors from native status.
#define VECTOR_CAN_ERROR   0x20000u
// Base XL backend capability flags.
#define VECTOR_CAPS (DL_CAP_CLASSIC_CAN | DL_CAP_TX_CONFIRM | DL_CAP_RX_EVENT | DL_CAP_LISTEN_ONLY)
// Native XL port, capability, configuration and chip status state.
struct vector_channel_t {
	XLaccess mask; // Single-bit XL physical channel access mask.
	XLportHandle port; // Native XL port handle.
	XLhandle notification; // Native XL receive-notification handle.
	// caps: Reported backend capability flags or capability structure.
	// bus_status: Most recent native XL chip status.
	// bus_known: Nonzero when a native XL chip-state event has been received.
	uint32_t caps, bus_status, bus_known;
	struct DL_ChannelConfig config; // CAN channel initialization configuration.
	int active; // Nonzero when the channel has been activated.
};
/*
*********************************************************************************************************
*                                        vector_is_can
* Description : Check that an XL channel is a physical CAN channel with a single nonzero access-mask
*               bit.
* Parameters  : c : [I] Channel configuration or native channel state.
* Return      : Nonzero if eligible; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static int vector_is_can(const XLchannelConfig* c)
{
	return (c->channelBusCapabilities & XL_BUS_ACTIVE_CAP_CAN) && c->channelMask &&
		!(c->channelMask & (c->channelMask - 1)) /*&& c->hwType != XL_HWTYPE_VIRTUAL*/;
}
/*
*********************************************************************************************************
*                                        vector_caps
* Description : Translate XL channel capability flags into common DL capabilities.
* Parameters  : c : [I] Channel configuration or native channel state.
* Return      : Common capability bitmask.
* Notes       : None.
*********************************************************************************************************
*/
static uint32_t vector_caps(const XLchannelConfig* c)
{
	return VECTOR_CAPS |
		((c->channelCapabilities & XL_CHANNEL_FLAG_CANFD_ISO_SUPPORT) ? DL_CAP_ISO_CAN_FD : 0) |
		((c->channelCapabilities & XL_CHANNEL_FLAG_CANFD_BOSCH_SUPPORT) ? DL_CAP_NON_ISO_CAN_FD : 0);
}
/*
*********************************************************************************************************
*                                        vector_config
* Description : Load the XL Driver if needed and query its channel configuration.
* Parameters  : cfg : [O] Destination for the XL driver configuration.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; DL_DRIVER_ERROR or DL_RESOURCE_ERROR otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_config(XLdriverConfig* cfg, uint32_t* status)
{
	memset(cfg, 0, sizeof(*cfg));
	if (vector_load(status)) return DL_DRIVER_ERROR;
	*status = (uint32_t)vector.get_config(cfg);
	if (*status) return DL_DRIVER_ERROR;
	return cfg->channelCount > XL_CONFIG_MAX_CHANNELS ? DL_RESOURCE_ERROR : DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_enumerate
* Description : Enumerate physical CAN channels in the XL Driver configuration.
* Parameters  : selector : [I] Optional manual vendor device selection.
*               out : [O] Channel records, or NULL to query the count without copying.
*               cap : [I] Number of channel records that the output array can hold.
*               count : [O] Required or returned channel count.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL enumeration error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_enumerate(const struct DL_DeviceSelector* selector, struct DL_ChannelInfo* out,
	uint32_t cap, uint32_t* count, uint32_t* status)
{
	XLdriverConfig cfg; // Native XL Driver configuration containing channel records.
	// i: Current loop or array index.
	// n: Number of eligible physical XL CAN channels.
	uint32_t i, n = 0;
	dl_status_t rc; // DL operation status.
	if (selector) return DL_NOT_SUPPORTED;
	rc = vector_config(&cfg, status); if (rc != DL_OK) return rc;
	for (i = 0; i < cfg.channelCount; ++i) if (vector_is_can(&cfg.channel[i])) n++;
	*count = n;
	if (!out) return DL_OK;
	if (cap < n) return DL_BUFFER_TOO_SMALL;
	n = 0;
	for (i = 0; i < cfg.channelCount; ++i) {
		const XLchannelConfig* c = &cfg.channel[i]; // Native XL physical channel configuration record.
		if (!vector_is_can(c)) continue;
		memset(&out[n], 0, sizeof(out[n]));
		out[n].channel_id = c->channelMask; out[n].capabilities = vector_caps(c);
		out[n].channel_condition = c->isOnBus ? DL_CHANNEL_OCCUPIED : DL_CHANNEL_UNKNOWN;
		snprintf(out[n].device_name, sizeof(out[n].device_name), "%.*s", (int)sizeof(c->name), c->name);
		snprintf(out[n].channel_name, sizeof(out[n].channel_name), "CAN %u", (unsigned)c->hwChannel + 1);
		if (c->serialNumber) snprintf(out[n].serial_number, sizeof(out[n].serial_number), "%u", c->serialNumber);
		n++;
	}
	return DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_open
* Description : Validate the selected XL access mask and allocate an unopened backend port context.
* Parameters  : id : [I] Backend-defined physical channel identifier.
*               context : [O] Destination for the newly allocated backend context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_open(uint64_t id, void** context, uint32_t* status)
{
	XLdriverConfig cfg; // Native XL Driver configuration containing channel records.
	struct vector_channel_t* c; // XL backend context for the selected physical channel.
	uint32_t i; // Current loop or array index.
	dl_status_t rc = vector_config(&cfg, status); // DL operation status.
	if (rc != DL_OK) return rc;
	for (i = 0; i < cfg.channelCount; ++i)
		if (vector_is_can(&cfg.channel[i]) && cfg.channel[i].channelMask == id) break;
	if (i == cfg.channelCount) return DL_INVALID_PARAM;
	c = calloc(1, sizeof(*c));
	if (!c) return DL_RESOURCE_ERROR;
	c->port = XL_INVALID_PORTHANDLE; c->mask = id; c->caps = vector_caps(&cfg.channel[i]);
	*context = c; return DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_init
* Description : Acquire initialization access, configure CAN timing and modes, and register XL receive
*               notification.
* Parameters  : context : [I/O] Opaque backend or application context.
*               config : [I] Requested channel configuration.
*               event : [I] Worker wake event handle.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; otherwise a DL initialization error.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_init(void* context, const struct DL_ChannelConfig* config, dl_event_t event, uint32_t* status)
{
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	XLaccess permission = c->mask; // Requested and granted XL initialization-access mask.
	// n: Calculated nominal/arbitration bit timing.
	// d: Calculated data-phase bit timing.
	struct dl_bit_timing_t n, d;
	XLchipParams classic = {0}; // Native XL Classic CAN timing parameters.
	XLcanFdConf fd = {0}; // Native XL CAN FD bit timing and options.
	char app[] = "UDS_Data_Link"; // Application name supplied to the XL Driver port-open call.
	int is_fd = config->can_mode != DL_CLASSIC_CAN; // Nonzero when the configured CAN mode uses FD.
	uint32_t capability /* Required capability flag for the chosen CAN format. */ = config->can_mode == DL_CLASSIC_CAN ? DL_CAP_CLASSIC_CAN :
		config->can_mode == DL_ISO_CAN_FD ? DL_CAP_ISO_CAN_FD : DL_CAP_NON_ISO_CAN_FD;
	(void)event;
	if (!(c->caps & capability)) return DL_NOT_SUPPORTED;
	if (!is_fd) {
		if (dl_calc_timing(8000000, config->arbitration_bitrate, config->arbitration_sample_point_permille,
			64, 16, 8, &n)) return DL_INVALID_PARAM;
		classic.bitRate = config->arbitration_bitrate; classic.sjw = 1;
		classic.tseg1 = (unsigned char)n.tseg1; classic.tseg2 = (unsigned char)n.tseg2; classic.sam = 1;
	} else {
		if (dl_calc_timing(80000000, config->arbitration_bitrate, config->arbitration_sample_point_permille,
			512, 256, 128, &n) ||
			dl_calc_timing(80000000, config->data_bitrate, config->data_sample_point_permille,
			32, 32, 16, &d)) return DL_INVALID_PARAM;
		fd.arbitrationBitRate = config->arbitration_bitrate; fd.sjwAbr = 1; fd.tseg1Abr = n.tseg1; fd.tseg2Abr = n.tseg2;
		fd.dataBitRate = config->data_bitrate; fd.sjwDbr = 1; fd.tseg1Dbr = d.tseg1; fd.tseg2Dbr = d.tseg2;
		fd.options = config->can_mode == DL_NON_ISO_CAN_FD ? CANFD_CONFOPT_NO_ISO : 0;
	}
	c->config = *config;
	//V3 queue capacity is measured in events; V4 queue capacity is measured in bytes.
	*status = (uint32_t)vector.open_port(&c->port, app, c->mask, &permission,
		is_fd ? 262144u : 4096u, is_fd ? XL_INTERFACE_VERSION_V4 : XL_INTERFACE_VERSION_V3, XL_BUS_TYPE_CAN);
	if (*status) return DL_DRIVER_ERROR;
	if (permission != c->mask) return DL_BUSY;
	*status = (uint32_t)(is_fd ? vector.set_fd(c->port, c->mask, &fd) : vector.set_classic(c->port, c->mask, &classic));
	if (*status) return DL_DRIVER_ERROR;
	*status = (uint32_t)vector.set_output(c->port, c->mask, config->listen_only ? XL_OUTPUT_MODE_SILENT : XL_OUTPUT_MODE_NORMAL);
	if (*status) return DL_DRIVER_ERROR;
	if (!is_fd) {
		*status = (uint32_t)vector.set_mode(c->port, c->mask, 1, 0);
		if (*status) return DL_DRIVER_ERROR;
	}
	*status = (uint32_t)vector.notification(c->port, &c->notification, 1);
	return *status ? DL_DRIVER_ERROR : DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_start
* Description : Flush queued receive events and activate the configured XL port.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; DL_DRIVER_ERROR otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_start(void* context, uint32_t* status)
{
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	*status = (uint32_t)vector.flush_rx(c->port);
	if (*status) return DL_DRIVER_ERROR;
	*status = (uint32_t)vector.activate(c->port, c->mask, XL_BUS_TYPE_CAN, XL_ACTIVATE_NONE);
	if (!*status) c->active = 1;
	return *status ? DL_DRIVER_ERROR : DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_stop
* Description : Deactivate the active XL channel.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success or if already inactive; DL_DRIVER_ERROR otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_stop(void* context, uint32_t* status)
{
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	if (!c->active) return DL_OK;
	*status = (uint32_t)vector.deactivate(c->port, c->mask);
	if (*status) return DL_DRIVER_ERROR;
	c->active = 0; return DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_close
* Description : Deactivate and close the XL port, then free the channel context.
* Parameters  : context : [I/O] Opaque backend or application context.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_OK on success; DL_DRIVER_ERROR if the native operation fails.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_close(void* context, uint32_t* status)
{
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	if (vector_stop(c, status) != DL_OK) return DL_DRIVER_ERROR;
	if (c->port != XL_INVALID_PORTHANDLE) {
		*status = (uint32_t)vector.close_port(c->port);
		if (*status) return DL_DRIVER_ERROR;
	}
	free(c); return DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_write
* Description : Encode and submit a Classic CAN or CAN FD XL transmit event before the submission
*               deadline.
* Parameters  : context : [I/O] Opaque backend or application context.
*               f : [I] CAN frame associated with the operation.
*               deadline : [I] Absolute submission deadline in microseconds.
*               status : [O] Native driver status when a native operation reports it.
* Return      : DL_TX_PENDING, DL_TX_BUSY, DL_TX_EXPIRED or DL_TX_ERROR.
* Notes       : None.
*********************************************************************************************************
*/
static dl_tx_result_t vector_write(void* context, const struct tp_can_frame_t* f, uint64_t deadline, uint32_t* status)
{
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	uint32_t id = f->id.id | (f->id.is_extended ? XL_CAN_EXT_MSG_ID : 0); // CAN identifier including native flags, or the selected physical channel ID.
	unsigned int sent = 0; // Driver-reported count of submitted frames.
	uint64_t now; // Current monotonic clock sample in microseconds.
	if (c->config.can_mode == DL_CLASSIC_CAN) {
		XLevent m = {0}; // Native XL Classic CAN event.
		m.tag = XL_TRANSMIT_MSG; m.tagData.msg.id = id; m.tagData.msg.dlc = f->dlc;
		memcpy(m.tagData.msg.data, f->data, f->dlc); sent = 1;
		now = dl_clock_us(); if (!now) return DL_TX_ERROR; if (now > deadline) return DL_TX_EXPIRED;
		*status = (uint32_t)vector.transmit(c->port, c->mask, &sent, &m);
	} else {
		XLcanTxEvent m = {0}; // Native XL CAN FD transmit event.
		m.tag = XL_CAN_EV_TAG_TX_MSG;
		m.tagData.canMsg.canId = id; m.tagData.canMsg.dlc = f->dlc;
		m.tagData.canMsg.msgFlags = f->id.is_fd ? XL_CAN_TXMSG_FLAG_EDL |
			(c->config.brs ? XL_CAN_TXMSG_FLAG_BRS : 0) : 0;
		memcpy(m.tagData.canMsg.data, f->data, dlc_length[f->dlc]);
		now = dl_clock_us(); if (!now) return DL_TX_ERROR; if (now > deadline) return DL_TX_EXPIRED;
		*status = (uint32_t)vector.transmit_fd(c->port, c->mask, 1, &sent, &m);
	}
	if (*status == XL_SUCCESS && sent == 1) return DL_TX_PENDING;
	if (sent == 0 && (*status == XL_ERR_QUEUE_IS_FULL || *status == XL_SUCCESS)) return DL_TX_BUSY;
	return DL_TX_ERROR;
}
/*
*********************************************************************************************************
*                                        vector_chip
* Description : Cache an XL chip-state event and classify a bus-off condition as fatal.
* Parameters  : c : [I/O] XL channel context containing cached bus status.
*               e : [I/O] Receive event record whose classification or frame is populated.
*               state : [I] Native chip-state flag bits.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void vector_chip(struct vector_channel_t* c, struct dl_rx_event_t* e, uint8_t state)
{
	c->bus_status = state; c->bus_known = 1;
	e->status = VECTOR_CHIP_STATUS | state;
	e->kind = state & XL_CHIPSTAT_BUSOFF ? DL_RX_FATAL : DL_RX_IGNORED;
}
/*
*********************************************************************************************************
*                                        vector_frame
* Description : Decode XL CAN identifier flags, DLC and data into a common CAN frame.
* Parameters  : e : [I/O] Receive event record whose classification or frame is populated.
*               id : [I] XL CAN identifier including the extended-identifier flag.
*               dlc : [I] CAN data length code.
*               data : [I] Input CAN payload bytes.
*               fd : [I] Nonzero to use CAN FD.
*               rtr : [I] Nonzero for a remote transmission request frame.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void vector_frame(struct dl_rx_event_t* e, uint32_t id, uint32_t dlc, const uint8_t* data, int fd, int rtr)
{
	e->frame.id.id = id & ~XL_CAN_EXT_MSG_ID;
	e->frame.id.is_extended = !!(id & XL_CAN_EXT_MSG_ID);
	e->frame.id.is_fd = !!fd; e->frame.id.is_remote = !!rtr;
	e->frame.dlc = dlc <= (fd ? 15u : 8u) ? (uint8_t)dlc : 0xff;
	if (e->frame.dlc <= 15) memcpy(e->frame.data, data, dlc_length[dlc]);
}
/*
*********************************************************************************************************
*                                        vector_read
* Description : Read and classify one Classic CAN or FD XL event, including receive, completion, overrun
*               and chip status.
* Parameters  : context : [I/O] Opaque backend or application context.
*               e : [O] Destination for the translated receive/confirmation event.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void vector_read(void* context, struct dl_rx_event_t* e)
{
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	e->kind = DL_RX_IGNORED;
	if (c->config.can_mode == DL_CLASSIC_CAN) {
		XLevent m = {0}; // Native XL Classic CAN event.
		unsigned int count = 1; // Number of available, queued or processed items.
		e->status = (uint32_t)vector.receive(c->port, &count, &m);
		if (!e->status && count == 1) {
			if (m.flags & XL_EVENT_FLAG_OVERRUN) { e->kind = DL_RX_OVERRUN; e->status = XL_ERR_QUEUE_OVERRUN; }
			else if (m.tag == XL_CHIP_STATE) vector_chip(c, e, m.tagData.chipState.busStatus);
			else if (m.tag == XL_RECEIVE_MSG) {
				unsigned int flags = m.tagData.msg.flags; // Native XL event or frame status flags.
				if (flags & XL_CAN_MSG_FLAG_OVERRUN) { e->kind = DL_RX_OVERRUN; e->status = XL_ERR_QUEUE_OVERRUN; }
				else if (!(flags & (XL_CAN_MSG_FLAG_ERROR_FRAME | XL_CAN_MSG_FLAG_TX_REQUEST))) {
					e->kind = flags & XL_CAN_MSG_FLAG_TX_COMPLETED ? DL_RX_TX_DONE : DL_RX_FRAME;
					vector_frame(e, m.tagData.msg.id, m.tagData.msg.dlc, m.tagData.msg.data, 0, flags & XL_CAN_MSG_FLAG_REMOTE_FRAME);
				}
			}
			return;
		}
		if (!e->status && !count) { e->kind = DL_RX_EMPTY; return; }
	} else {
		XLcanRxEvent m = {0}; // Native XL CAN FD receive event.
		e->status = (uint32_t)vector.receive_fd(c->port, &m);
		if (!e->status) {
			if (m.flagsChip & XL_CAN_QUEUE_OVERFLOW) { e->kind = DL_RX_OVERRUN; e->status = XL_ERR_QUEUE_OVERRUN; }
			else if (m.tag == XL_CAN_EV_TAG_CHIP_STATE) vector_chip(c, e, m.tagData.canChipState.busStatus);
			else if (m.tag == XL_CAN_EV_TAG_TX_ERROR) { e->kind = DL_RX_FATAL; e->status = VECTOR_CAN_ERROR | m.tagData.canError.errorCode; }
			else if (m.tag == XL_CAN_EV_TAG_RX_OK || m.tag == XL_CAN_EV_TAG_TX_OK) {
				const XL_CAN_EV_RX_MSG* f = m.tag == XL_CAN_EV_TAG_TX_OK ? &m.tagData.canTxOkMsg : &m.tagData.canRxOkMsg; // Native XL received or confirmed FD CAN message.
				e->kind = m.tag == XL_CAN_EV_TAG_TX_OK ? DL_RX_TX_DONE : DL_RX_FRAME;
				vector_frame(e, f->canId, f->dlc, f->data, f->msgFlags & XL_CAN_RXMSG_FLAG_EDL, f->msgFlags & XL_CAN_RXMSG_FLAG_RTR);
			}
			return;
		}
	}
	e->kind = e->status == XL_ERR_QUEUE_IS_EMPTY ? DL_RX_EMPTY :
		e->status == XL_ERR_QUEUE_OVERRUN ? DL_RX_OVERRUN : DL_RX_FATAL;
}
/*
*********************************************************************************************************
*                                        vector_wait
* Description : Wait for the lifecycle or XL receive notification event; mock builds use bounded
*               polling.
* Parameters  : context : [I] Opaque backend or application context.
*               event : [I] Worker wake event handle.
*               ms : [I] Relative duration in milliseconds.
* Return      : Zero on wake or timeout; -1 on wait failure.
* Notes       : None.
*********************************************************************************************************
*/
static int vector_wait(void* context, dl_event_t event, uint32_t ms)
{
#if defined(_WIN32) && !defined(DL_MOCK_DRIVER)
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	HANDLE events[2] = {event, c->notification}; // Lifecycle and XL receive-notification event handles.
	DWORD r = WaitForMultipleObjects(2, events, FALSE, ms); // Wait result or callback result value.
	return r == WAIT_OBJECT_0 || r == WAIT_OBJECT_0 + 1 || r == WAIT_TIMEOUT ? 0 : -1;
#else
	(void)context; return dl_event_wait(event, ms > 1 ? 1 : ms);
#endif
}
/*
*********************************************************************************************************
*                                        vector_status
* Description : Report the cached XL chip status and its translated bus state.
* Parameters  : context : [I] Opaque backend or application context.
*               status : [I/O] Channel status record to supplement with available native bus state.
* Return      : DL_OK, DL_NOT_READY or DL_DRIVER_ERROR.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_status(void* context, struct DL_ChannelStatus* status)
{
	struct vector_channel_t* c = context; // XL backend context for the selected physical channel.
	if (!c->active || !c->bus_known) return DL_NOT_READY;
	status->driver_status = VECTOR_CHIP_STATUS | c->bus_status;
	if (c->bus_status & XL_CHIPSTAT_BUSOFF) status->bus_state = DL_BUS_OFF;
	else if (c->bus_status & XL_CHIPSTAT_ERROR_PASSIVE) status->bus_state = DL_BUS_PASSIVE;
	else if (c->bus_status & XL_CHIPSTAT_ERROR_WARNING) status->bus_state = DL_BUS_WARNING;
	else if (c->bus_status & XL_CHIPSTAT_ERROR_ACTIVE) status->bus_state = DL_BUS_ACTIVE;
	return status->bus_state == DL_BUS_OFF ? DL_DRIVER_ERROR : DL_OK;
}
/*
*********************************************************************************************************
*                                        vector_error_text
* Description : Format XL chip or CAN error information or retrieve native XL error text.
* Parameters  : status : [I] Native driver status or error code.
*               text : [O] Destination text buffer.
*               capacity : [I] Text buffer capacity in bytes.
* Return      : DL_OK on success; DL_BUFFER_TOO_SMALL or DL_DRIVER_ERROR otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static dl_status_t vector_error_text(uint32_t status, char* text, size_t capacity)
{
	uint32_t native = 0; // Native XL status returned during driver loading.
	const char* str; // Driver-owned textual error description.
	if (status & (VECTOR_CHIP_STATUS | VECTOR_CAN_ERROR)) {
		int n /* Formatted error-string length returned by snprintf. */ = snprintf(text, capacity, "Vector %s: 0x%02X",
			status & VECTOR_CHIP_STATUS ? "chip status" : "CAN error", status & 0xffu);
		return n < 0 || (size_t)n >= capacity ? DL_BUFFER_TOO_SMALL : DL_OK;
	}
	if (vector_load(&native)) return DL_DRIVER_ERROR;
	str = vector.error_text((XLstatus)status);
	if (!str) return DL_DRIVER_ERROR;
	if (strlen(str) >= capacity) return DL_BUFFER_TOO_SMALL;
	strcpy(text, str); return DL_OK;
}
const struct dl_backend_t dl_backend /* Backend function table and advertised device capabilities. */ = {
	{VECTOR_CAPS | DL_CAP_AUTO_ENUM | DL_CAP_ISO_CAN_FD | DL_CAP_NON_ISO_CAN_FD, "Vector"},
	vector_enumerate, vector_open, vector_init, vector_start, vector_stop, vector_close, vector_unload,
	vector_write, vector_read, vector_wait, vector_status, vector_error_text
};
