/*
*********************************************************************************************************
*                                        can_iso_tp_private.h
* Description: Private transport state, event queues, routing and tracking structures.
*********************************************************************************************************
*/
#ifndef CAN_ISO_TP_PRIVATE_H
// Include guard for this header.
#define CAN_ISO_TP_PRIVATE_H

#include "can_iso_tp.h"
#include "tp_lock.h"

//Implementation state, intentionally excluded from the public DLL contract.
//Public-only callers allocate opaque objects using can_iso_tp_get_abi_info().

//Number of copied events and logical channels, adjustable for the target RAM
#ifndef ISO_TP_MAX_EVENTS
// Compile-time capacity of the copied event queue.
#define ISO_TP_MAX_EVENTS (512)
#endif
#ifndef ISO_TP_MAX_CHANNELS
// Compile-time maximum number of logical channels per manager.
#define ISO_TP_MAX_CHANNELS (32)
#endif
//Bounded DL tracking: three active lanes per channel plus delayed confirmations.
#ifndef ISO_TP_MAX_PENDING_DL
// Capacity of the outstanding DL confirmation registry.
#define ISO_TP_MAX_PENDING_DL (3u * ISO_TP_MAX_CHANNELS + ISO_TP_MAX_EVENTS)
#endif
#if ISO_TP_MAX_PENDING_DL < 1
#error Invalid pending DL capacity
#endif
#if ISO_TP_MAX_CHANNELS < 1 || ISO_TP_MAX_CHANNELS > 65534
#error Invalid ISO-TP channel capacity
#endif
#if ISO_TP_MAX_EVENTS < 2 || ISO_TP_MAX_EVENTS > 65535
#error Invalid ISO-TP queue capacity
#endif

//N_PCI types are encoded in the high nibble. FlowStatus is not an encoded PCI.
typedef enum {
	TP_PCI_SF /* SingleFrame PCI type. */ = 0x00
	, TP_PCI_FF /* FirstFrame PCI type. */ = 0x10
	, TP_PCI_CF /* ConsecutiveFrame PCI type. */ = 0x20
	, TP_PCI_FC /* FlowControl PCI type. */ = 0x30
}tp_pci_type_t /* Type for pci type. */;

typedef enum {
	TP_FC_CTS /* ContinueToSend; sender may transmit the next block. */ = 0
	, TP_FC_WAIT /* Wait; sender must defer until another FlowControl frame. */
	, TP_FC_OVFLW /* Overflow; receiver cannot accept the announced N-SDU. */
}tp_flow_status_t /* Type for flow status. */;

// Mask selecting the high-nibble PCI type.
#define TP_PCI_TYPE_MASK (0xf0u)
// Mask selecting the short SingleFrame length field.
#define TP_PCI_SF_DL_MASK (0x0fu)
// Mask selecting the high four bits of a 12-bit FirstFrame length.
#define TP_PCI_FF_DL_HIGH_MASK (0x0fu)
// Mask selecting the ConsecutiveFrame sequence number.
#define TP_PCI_SN_MASK (0x0fu)
// Mask selecting the FlowControl status field.
#define TP_PCI_FS_MASK (0x0fu)
// Largest FirstFrame length encoded in twelve bits.
#define TP_FF_DL_12BIT_MAX (4095u)
// Maximum Classic CAN data-field length in bytes.
#define TP_CLASSIC_CAN_DL (8u)
// Largest valid Classic CAN DLC.
#define TP_CLASSIC_CAN_DLC_MAX (8u)
// Maximum CAN FD data-field length in bytes.
#define TP_FD_CAN_DL_MAX (64u)
// Largest valid CAN FD DLC code.
#define TP_FD_CAN_DLC_MAX (15u)
// Largest normal-addressed short SingleFrame payload in bytes.
#define TP_SF_DL_SHORT_MAX (7u)
// Largest defined millisecond STmin code.
#define TP_STMIN_MS_MAX (0x7fu)
// First defined submillisecond STmin code.
#define TP_STMIN_US_CODE_MIN (0xf1u)
// Last defined submillisecond STmin code.
#define TP_STMIN_US_CODE_MAX (0xf9u)
// Base subtracted from the submillisecond STmin encoding.
#define TP_STMIN_US_CODE_BASE (0xf0u)
// Microseconds represented by one submillisecond STmin step.
#define TP_STMIN_US_STEP (100u)
// Fallback separation time for a reserved STmin encoding, in microseconds.
#define TP_STMIN_RESERVED_US (127000u)
// Number of microseconds per millisecond.
#define TP_US_PER_MS (1000u)
// Default accepted higher-priority frame burst before offering lower-priority work.
#define TP_DEFAULT_PRIORITY_BURST (4u)

typedef enum {
	TP_MANAGER_FAULT_NONE /* No pending infrastructure fault. */ = 0
	, TP_MANAGER_FAULT_EVENT_OVERFLOW /* Critical event was lost due to queue overflow. */
	, TP_MANAGER_FAULT_CLOCK /* Monotonic clock fault is pending. */
}tp_manager_fault_t /* Type for manager fault. */;

typedef enum {
	TP_EVENT_POLL /* Process deadlines and pending ready lanes. */
	, TP_EVENT_REQUEST /* Upper-layer N-SDU send request. */
	, TP_EVENT_INDICATION /* Received CAN frame indication. */
	, TP_EVENT_CONFIRM /* Lower-layer transmit confirmation. */
	, TP_EVENT_ABORT_TX /* Cancel the selected transmit lane. */
	, TP_EVENT_ABORT_RX /* Cancel the physical receive lane. */
	, TP_EVENT_ABORT_ALL /* Cancel all manager transfer lanes. */
}tp_event_type_t /* Type for event type. */;

// Event structure.
struct tp_event_t {
	tp_event_type_t type; // Discriminator identifying the event or addressing mode.
	can_iso_tp_link_t* link; //Target channel, NULL for manager poll
	uint64_t arrival_time_us; // Event admission time from the manager clock.
	uint64_t timestamp_us; //Actual DL event time, or arrival time
	uint8_t has_timestamp; // Flag indicating an explicitly supplied DL timestamp.
	union {
		struct {
			const uint8_t* payload; // Borrowed N-SDU payload bytes or pointer.
			uint32_t size; // Number of payload bytes or allocated storage bytes.
			tp_addressing_type_t addressing_type; // Selected physical or functional addressing lane.
		}request /* Queued upper-layer transmission request or its reservation. */;
		struct {
			struct tp_can_frame_t msg; // CAN frame being encoded, copied, submitted or inspected.
			uint64_t token; // Unique token identifying a lower-layer submission.
			int8_t error; // Lower-layer confirmation status or final transport error.
		}frame /* CAN frame and associated event metadata. */;
	}data /* Frame or N-SDU data bytes, depending on the enclosing object. */;
};

// Early frame structure.
struct tp_early_frame_t {
	struct tp_can_frame_t msg; // CAN frame being encoded, copied, submitted or inspected.
	uint64_t time_us; // Event reference timestamp in microseconds.
};

//Physical TX: IDLE -> SF/FF request -> confirmation. Segmented TX waits for FC,
//then iterates CF_WAIT_STMIN -> CF_WAIT_REQUEST -> CF_WAIT_CONFIRM.
//WAIT_REQUEST means local submit budget; WAIT_CONFIRM means the N_As timer.
typedef enum {
	TP_TX_IDLE /* Physical transmit lane is idle. */ = 0
	, TP_TX_SF_WAIT_REQUEST /* SingleFrame awaits driver acceptance. */
	, TP_TX_SF_WAIT_CONFIRM /* SingleFrame awaits driver confirmation. */
	, TP_TX_FF_WAIT_REQUEST /* FirstFrame awaits driver acceptance. */
	, TP_TX_FF_WAIT_CONFIRM /* FirstFrame awaits driver confirmation. */
	, TP_TX_WAIT_FC /* Segmented sender awaits FlowControl. */
	, TP_TX_CF_WAIT_STMIN /* Sender awaits the required separation time before the next CF. */
	, TP_TX_CF_WAIT_REQUEST /* ConsecutiveFrame awaits driver acceptance. */
	, TP_TX_CF_WAIT_CONFIRM /* ConsecutiveFrame awaits driver confirmation. */
}tp_tx_state_t /* Type for tx state. */;
//Physical RX: FF -> buffer readiness/FC request -> FC confirmation -> CF wait.
//Each block boundary starts a new FC preparation; a completed RX releases the lane.
typedef enum {
	TP_RX_IDLE /* Physical receive lane is idle. */ = 0
	, TP_RX_FC_WAIT_REQUEST /* Prepared FlowControl awaits driver acceptance. */
	, TP_RX_FC_WAIT_CONFIRM /* FlowControl awaits driver confirmation. */
	, TP_RX_WAIT_CF /* Receiver awaits the next ConsecutiveFrame. */
	, TP_RX_WAIT_BUFFER_READY /* Receiver awaits upper-layer buffer readiness. */
}tp_rx_state_t /* Type for rx state. */;

//Shared timer storage, independent of the TX/RX state machine.
// Timer structure.
struct tp_timer_t {
	uint64_t start_us; // Timer reference timestamp in microseconds.
	uint64_t deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
};

typedef enum {
	TP_FUNCTIONAL_TX_IDLE /* Functional transmit lane is idle. */ = 0
	, TP_FUNCTIONAL_TX_WAIT_REQUEST /* Functional SingleFrame awaits driver acceptance. */
	, TP_FUNCTIONAL_TX_WAIT_CONFIRM /* Functional SingleFrame awaits driver confirmation. */
}tp_functional_tx_state_t /* Type for functional tx state. */;

typedef enum {
	TP_SCHEDULE_FC /* FlowControl scheduling class. */ = 0
	, TP_SCHEDULE_FUNCTIONAL /* Functional SingleFrame scheduling class. */
	, TP_SCHEDULE_PHYSICAL /* Physical data-frame scheduling class. */
	, TP_SCHEDULE_COUNT /* Number of scheduling priority classes. */
}tp_schedule_class_t /* Type for schedule class. */;

//Owner-only physical N-SDU sending state; token is also represented in the DL registry.
// Tx context structure.
struct tp_tx_context_t {
	tp_tx_state_t state; // Physical transmit state under inspection.
	struct tp_can_frame_t pending_frame; // Encoded frame awaiting DL submission or confirmation.
	struct tp_timer_t timer; //Reference time of current state
	struct tp_timer_t preparation_timer; // Local preparation timer for the next outgoing protocol frame.
	uint8_t preparation_pending; // Flag indicating a local preparation budget is active.
	uint64_t tx_token; // Token of the current outgoing data or FC frame.
	uint64_t request_time_us; //Time of the most recent DL submission attempt
	const uint8_t* tx_payload; //Borrowed until the lane final confirmation
	uint32_t tx_length; // Total physical transmit N-SDU byte count.
	uint32_t tx_offset; //Bytes packed so far, including the current pending frame
	uint32_t peer_stmin_us; // Effective peer separation time in microseconds.
	uint64_t last_cf_confirm_us; // Timestamp of the most recent successful CF confirmation.
	uint8_t tx_sequence_number; // Four-bit sequence number used for consecutive transmission.
	uint8_t peer_block_size; // Peer's requested CF block size.
	uint8_t tx_block_count; // Number of transmitted CFs in the current block.
	uint8_t has_cf_confirm; // Flag indicating a preceding CF confirmation is available.
	uint8_t peer_stmin_reserved; // Flag indicating the current peer STmin was reserved.
	struct tp_early_frame_t early_fc; // Provisionally stored FC received before the matching data confirmation.
	uint64_t early_fc_first_us; // Timestamp of the first early FC in the current sequence.
	struct can_iso_tp_timing_t early_fc_intervals; // Timing accumulator for successive early FC intervals.
	uint8_t early_fc_valid; // Flag indicating a usable early FC is stored.
	uint8_t early_fc_timeout; // Flag indicating the early FC interval exceeded its budget.
};

//Owner-only physical receive state; rx_offset tracks bytes accepted into the caller buffer.
// Rx context structure.
struct tp_rx_context_t {
	tp_rx_state_t state; // Physical receive state under inspection.
	struct tp_can_frame_t pending_frame; // Encoded frame awaiting DL submission or confirmation.
	struct tp_timer_t timer; // Transport timer state or per-timer measurement array.
	uint64_t tx_token; // Token of the current outgoing data or FC frame.
	uint64_t request_time_us; // Timestamp of the corresponding DL request attempt.
	uint32_t rx_offset; // Number of reassembled receive payload bytes.
	uint32_t rx_length; // Total or last received N-SDU byte count.
	uint8_t rx_dl; // CAN data-field length established by the received FirstFrame.
	uint8_t rx_sequence_number; // Next expected ConsecutiveFrame sequence number.
	uint8_t rx_block_count; // Number of received CFs in the current block.
	uint8_t wait_frames_confirmed; // Number of locally sent WAIT frames confirmed in the current allowance.
	uint8_t wait_limit_blocked; //Readiness returned WAIT with the local WAIT allowance exhausted
	uint8_t rx_indication_pending; //FF accepted, upper indication is owed
	//Provisional reassembly while the CTS confirmation is pending.
	struct tp_timer_t preparation_timer; // Local preparation timer for the next outgoing protocol frame.
	uint64_t early_cf_time_us; // Timestamp of the provisional CF used for receive timing.
	uint8_t preparation_pending; // Flag indicating a local preparation budget is active.
	uint8_t early_cf_seen; // Flag indicating a CF arrived before the CTS confirmation.
	uint8_t early_block_complete; // Flag indicating the provisional CF block is complete.
	tp_result_t deferred_rx_result; // Receive result deferred until the relevant FC confirmation.
};

//Functional addressing only transports a SingleFrame.
// Functional tx context structure.
struct tp_functional_tx_context_t {
	tp_functional_tx_state_t state; // Current lifecycle or transport state.
	struct tp_can_frame_t pending_frame; // Encoded frame awaiting DL submission or confirmation.
	struct tp_timer_t timer; // Transport timer state or per-timer measurement array.
	uint64_t tx_token; // Token of the current outgoing data or FC frame.
	uint64_t request_time_us; // Timestamp of the corresponding DL request attempt.
};

//One reservation per logical TX lane, protected by the critical section
// Tx reservation structure.
struct tp_tx_reservation_t {
	const uint8_t* payload; // Borrowed N-SDU payload bytes or pointer.
	uint32_t length; // Length of the N-SDU or associated data range in bytes.
	uint8_t reserved; // Nonzero when the lane has an outstanding N-SDU reservation.
};

//Normal addressing lookup, sorted by CAN ID and frame format.
// Route structure.
struct tp_route_t {
	uint32_t key; // Packed CAN address used for sorted route lookup.
	uint16_t channel_id; // Logical channel identifier.
	uint8_t is_rx; // Flag indicating a receive route rather than a transmit route.
};

//Protected by the manager lock; survives N-SDU timeout, abort and stop.
// Pending dl structure.
struct tp_pending_dl_t {
	uint64_t token; // Unique token identifying a lower-layer submission.
	uint64_t request_time_us; // Timestamp of the corresponding DL request attempt.
	can_iso_tp_link_t* link; // Logical channel handle.
	struct tp_can_frame_t msg; // CAN frame being encoded, copied, submitted or inspected.
	uint8_t cancelled; // Flag indicating the submission is detached from its N-SDU.
};

//One manager per CAN bus. The lock protects admission, ownership, clock,
//DL tracking and snapshot publication. Routes are immutable while running.
//The event owner alone mutates active contexts and runs business callbacks.
// Per-CAN-bus routing, queue, scheduler and transport ownership state.
struct can_iso_tp_manager_t {
	tp_lock_t lock; // Platform synchronization object for this manager.
	struct can_iso_tp_manager_init_t config; // Manager initialization settings.
	unsigned int init_magic; // Initialization marker checked before using the object.
	tp_manager_fault_t event_fault; //Event queue / clock fault, protected by the critical section
	can_iso_tp_link_t* channels[ISO_TP_MAX_CHANNELS]; // Registered logical channel handles indexed by channel ID.
	uint64_t last_clock_us; // Latest accepted monotonic clock sample.
	struct tp_diagnostics_t diagnostics; // Manager diagnostic counters.
	struct tp_diagnostics_t diagnostics_snapshot; // Published coherent diagnostic snapshot.
	struct tp_pending_dl_t pending_dl[ISO_TP_MAX_PENDING_DL]; // Registry of outstanding driver submissions.
	uint32_t pending_dl_count; // Current number of occupied registry entries.
	uint32_t snapshot_events; // Event count captured for scheduling or snapshot decisions.
	tp_stop_mode_t stop_mode; // Requested immediate or draining shutdown mode.
	uint64_t stop_deadline_us; // Absolute deadline for draining pending confirmations.
	uint8_t stop_deadline_missed; // Flag indicating the shutdown drain deadline was missed.
	uint32_t route_count; // Number of populated entries in the sorted CAN routing table.
	struct tp_route_t routes[3u * (uint32_t)ISO_TP_MAX_CHANNELS]; // Sorted routing table for CAN identifiers and direction.
	uint64_t next_token; //Unique for all registered channels
	//Common event queue and owner, protected by the critical section
	struct tp_event_t event_queue[ISO_TP_MAX_EVENTS]; // Circular queue of copied transport events.
	uint16_t event_head; // Index of the next queued event to process.
	uint16_t event_count; // Number of occupied event queue entries.
	uint16_t channel_id_limit; //Highest registered channel ID plus one
	uint16_t channel_count; // Number of registered logical channels.
	uint16_t registered_ids[ISO_TP_MAX_CHANNELS]; //Compact sorted routing/scheduling index
	uint16_t next_channel_id[TP_SCHEDULE_COUNT]; //Independent round-robin cursor per priority class
	uint16_t fc_burst_count; //Consecutive accepted FCs
	uint16_t high_priority_burst_count; //Consecutive accepted FCs or functional SFs
	uint8_t poll_pending; //At most one queued poll
	uint8_t poll_catchup_pending; //Catch-up poll after older queued events
	uint8_t event_owner_active; // Flag indicating an event owner is currently active.
	tp_manager_state_t state; //Protected by the critical section
	uint64_t next_deadline_us; // Earliest published scheduled wake time.
};

// Physical addressing transmit and receive contexts for one link.
struct can_iso_tp_physical_t {
	can_iso_tp_link_t* owner; //One registration only; cleared on destruction
	struct tp_tx_context_t tx_context; // Physical N-SDU transmit state and timers.
	struct tp_rx_context_t rx_context; // Physical N-SDU receive state and timers.
};

//One logical diagnostic channel. Physical and functional TX lanes are independent.
// State of one logical transport channel and its independent TX lanes.
struct can_iso_tp_link_t {
	struct can_iso_tp_init_t config; // Channel initialization settings.
	unsigned int init_magic; // Initialization marker checked before using the object.
	uint16_t channel_id; // Logical channel identifier.
	can_iso_tp_manager_t* manager; // Manager handle for the active CAN bus.
	//Sending Task-related Variables
	struct can_iso_tp_physical_t* physical; // Physical transmit and receive context associated with the channel.
	struct tp_functional_tx_context_t functional_tx_context; // Independent functional SingleFrame transmit state.
	struct tp_tx_reservation_t tx_reservation[2]; //0: physical, 1: functional
	struct can_iso_tp_timing_stats_t timing_stats; // Live timing measurements maintained by the event owner.
	struct can_iso_tp_timing_stats_t timing_snapshot; // Published coherent per-link timing snapshot.
	uint64_t last_rx_timestamp_us; //Under the manager lock
	uint8_t has_rx_timestamp; // Flag indicating prior receive timestamp validation state.
};

#endif
