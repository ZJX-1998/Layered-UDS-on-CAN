/*
*********************************************************************************************************
*                                        dl_backend.h
* Description : Device-independent native backend contract and timing helper declarations.
*********************************************************************************************************
*/
#ifndef DL_BACKEND_H
// Include guard for this header.
#define DL_BACKEND_H
#include "Data_Link.h"
#include "dl_platform.h"

typedef enum {
	// DL_RX_EMPTY: No receive event currently available.
	// DL_RX_FRAME: Received CAN data or remote frame requiring common validation.
	// DL_RX_TX_DONE: Native transmit-completion event for a submitted frame.
	// DL_RX_IGNORED: Non-data event that must not be indicated to TP.
	DL_RX_EMPTY, DL_RX_FRAME, DL_RX_TX_DONE, DL_RX_IGNORED,
	// DL_RX_WARNING: Nonfatal native bus or driver warning.
	// DL_RX_OVERRUN: Driver or controller receive queue overrun.
	// DL_RX_FATAL: Fatal native receive or bus fault.
	DL_RX_WARNING, DL_RX_OVERRUN, DL_RX_FATAL
} dl_rx_kind_t /* Normalized classifications of a backend receive operation. */;
// DL_TX_PENDING: Driver accepted the frame and a separate completion is expected.
// DL_TX_REPORTED: Driver reported success without a verified independent completion.
// DL_TX_BUSY: Driver temporarily cannot accept the frame.
// DL_TX_ERROR: Submission failed or cannot be verified.
// DL_TX_EXPIRED: Submission deadline elapsed before driver acceptance.
// dl_tx_result_t: Native backend transmit submission result classification.
typedef enum { DL_TX_PENDING, DL_TX_REPORTED, DL_TX_BUSY, DL_TX_ERROR, DL_TX_EXPIRED } dl_tx_result_t;
// Normalized backend receive, confirmation or status event.
struct dl_rx_event_t {
	dl_rx_kind_t kind; // Normalized classification of the current receive event.
	struct tp_can_frame_t frame; // Portable CAN frame data and addressing flags.
	uint32_t status; // Native driver status associated with the normalized event.
};
// Calculated CAN timing segments, prescaler and sample point.
// brp: Bitrate prescaler in time-quantum calculation.
// tseg1: Number of time quanta in the first bit timing segment.
// tseg2: Number of time quanta in the second bit timing segment.
// sample: Actual sample point in permille.
struct dl_bit_timing_t { uint32_t brp, tseg1, tseg2, sample; };
extern const uint8_t dlc_length[16]; // Lookup table mapping all supported CAN DLC codes to payload byte counts.
/*
*********************************************************************************************************
*                                        dl_calc_timing
* Description : Find an exact bitrate configuration with an acceptable sample-point error and prefer
*               more time quanta on ties.
* Parameters  : clock : [I] CAN controller input clock in hertz.
*               bitrate : [I] Target bit rate in bits per second.
*               sample : [I] Requested sample point in permille.
*               brp_max : [I] Maximum allowed bitrate prescaler.
*               tseg1_max : [I] Maximum allowed first timing segment in time quanta.
*               tseg2_max : [I] Maximum allowed second timing segment in time quanta.
*               out : [O] Destination for calculated bit timing and actual sample point.
* Return      : Zero on success; -1 if no acceptable timing exists.
* Notes       : None.
*********************************************************************************************************
*/
int dl_calc_timing(uint32_t clock, uint32_t bitrate, uint16_t sample,
	uint32_t brp_max, uint32_t tseg1_max, uint32_t tseg2_max, struct dl_bit_timing_t* out);
/*
*********************************************************************************************************
*                                        dl_calc_classic
* Description : Calculate the SJA1000-style Classic CAN timing register value and actual sample point.
* Parameters  : bitrate : [I] Target bit rate in bits per second.
*               sample : [I] Requested sample point in permille.
*               btr : [O] Destination for encoded Classic CAN BTR register value.
*               actual : [O] Destination for actual sample point in permille.
* Return      : DL_OK on success; DL_INVALID_PARAM if timing cannot be represented.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t dl_calc_classic(uint32_t bitrate, uint16_t sample, uint16_t* btr, uint16_t* actual);
/*
*********************************************************************************************************
*                                        dl_calc_fd
* Description : Calculate nominal and data timing and format a PCAN-Basic CAN FD configuration string.
* Parameters  : nominal : [I] Nominal/arbitration bit rate in bits per second.
*               ns : [I] Nominal sample point in permille.
*               data : [I] Data-phase bit rate in bits per second.
*               ds : [I] Data-phase sample point in permille.
*               text : [O] Destination text buffer.
*               capacity : [I] Text buffer capacity in bytes.
* Return      : DL_OK on success; DL_INVALID_PARAM for invalid timing; DL_BUFFER_TOO_SMALL if the string
*               cannot fit.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t dl_calc_fd(uint32_t nominal, uint16_t ns, uint32_t data, uint16_t ds, char* text, size_t capacity);

//Compile one backend per DLL. Execute enumerate/open/close/shutdown under the registry lock;
//execute init/start/stop/read/write/status under the channel lock. Execute wait outside the lock.
//Failed open must not leak resources; failed init must leave the context closable. Retain the context after a failed close for retry.
//Check the deadline immediately before calling the driver; only PENDING/REPORTED indicate accepted submission.
// Backend operation table shared by the device-independent common layer.
struct dl_backend_t {
	struct DL_Capabilities caps; // Backend capability information.
	/*
	*********************************************************************************************************
	*                                        enumerate
	* Description : Enumerate physical channels for the selected device.
	* Parameters  : selector : [I] Optional device selector.
	*               out : [O] Channel records, or NULL for count query.
	*               capacity : [I] Available number of records.
	*               count : [O] Required or returned record count.
	*               status : [O] Native driver status.
	* Return      : DL enumeration status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*enumerate)(const struct DL_DeviceSelector*, struct DL_ChannelInfo*, uint32_t, uint32_t*, uint32_t*);
	/*
	*********************************************************************************************************
	*                                        open
	* Description : Open or allocate a native channel context.
	* Parameters  : id : [I] Backend-defined physical channel ID.
	*               context : [O] Native channel context.
	*               status : [O] Native driver status.
	* Return      : DL open status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*open)(uint64_t, void**, uint32_t*);
	/*
	*********************************************************************************************************
	*                                        init
	* Description : Apply native channel configuration and bind any receive notification.
	* Parameters  : context : [I/O] Backend channel context.
	*               config : [I] Requested CAN configuration.
	*               event : [I] Worker wake event.
	*               status : [O] Native driver status.
	* Return      : DL initialization status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*init)(void*, const struct DL_ChannelConfig*, dl_event_t, uint32_t*);
	/*
	*********************************************************************************************************
	*                                        start
	* Description : Activate the configured physical channel.
	* Parameters  : context : [I/O] Backend channel context.
	*               status : [O] Native driver status.
	* Return      : DL start status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*start)(void*, uint32_t*);
	/*
	*********************************************************************************************************
	*                                        stop
	* Description : Deactivate or reset the selected physical channel.
	* Parameters  : context : [I/O] Backend channel context.
	*               status : [O] Native driver status.
	* Return      : DL stop status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*stop)(void*, uint32_t*);
	/*
	*********************************************************************************************************
	*                                        close
	* Description : Release native channel resources, retaining context on failure.
	* Parameters  : context : [I/O] Backend channel context.
	*               status : [O] Native driver status.
	* Return      : DL close status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*close)(void*, uint32_t*);
	/*
	*********************************************************************************************************
	*                                        shutdown
	* Description : Release backend-wide resources after all channels have closed.
	* Parameters  : None.
	* Return      : DL shutdown status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*shutdown)(void);
	/*
	*********************************************************************************************************
	*                                        write
	* Description : Submit a CAN frame before its deadline.
	* Parameters  : context : [I/O] Backend channel context.
	*               frame : [I] CAN frame to submit.
	*               deadline : [I] Absolute submission deadline in microseconds.
	*               status : [O] Native driver status.
	* Return      : DL_TX_PENDING, DL_TX_REPORTED, DL_TX_BUSY, DL_TX_ERROR or DL_TX_EXPIRED.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_tx_result_t (*write)(void*, const struct tp_can_frame_t*, uint64_t, uint32_t*);
	/*
	*********************************************************************************************************
	*                                        read
	* Description : Read and classify one CAN frame, confirmation or native status event.
	* Parameters  : context : [I/O] Backend channel context.
	*               event : [O] Translated receive event.
	* Return      : None.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	void (*read)(void*, struct dl_rx_event_t*);
	/*
	*********************************************************************************************************
	*                                        wait
	* Description : Wait for a receive or lifecycle notification up to the specified interval.
	* Parameters  : context : [I] Backend channel context.
	*               event : [I] Worker wake event.
	*               ms : [I] Wait interval in milliseconds.
	* Return      : Zero on wake or timeout; nonzero on failure.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	int (*wait)(void*, dl_event_t, uint32_t);
	/*
	*********************************************************************************************************
	*                                        status
	* Description : Query available native channel status.
	* Parameters  : context : [I] Backend channel context.
	*               status : [I/O] Channel status record to supplement with native information.
	* Return      : DL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*status)(void*, struct DL_ChannelStatus*);
	/*
	*********************************************************************************************************
	*                                        error_text
	* Description : Convert a native status into a readable string.
	* Parameters  : status : [I] Native error code.
	*               text : [O] Caller-provided text buffer.
	*               capacity : [I] Text capacity in bytes.
	* Return      : DL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (*error_text)(uint32_t, char*, size_t);
};
extern const struct dl_backend_t dl_backend; // Backend function table and advertised device capabilities.
#endif
