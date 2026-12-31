/*
*********************************************************************************************************
*                                        test_fuzz.c
* Description: Regression test: Fuzz.
*********************************************************************************************************
*/
#include "test_shutdown.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Number of randomized operations per fuzz run.
#define FUZZ_STEPS 100000u
// Number of channels involved in each fuzz run.
#define FUZZ_CHANNELS 2u
// Fuzz buffer structure.
struct fuzz_buffer_t {
	uint8_t before[16]; // Diagnostic snapshot or value recorded before the operation.
	uint8_t data[8192]; // Frame or N-SDU data bytes, depending on the enclosing object.
	uint8_t after[16]; // Diagnostic snapshot or value recorded after the operation.
};
static struct can_iso_tp_manager_t manager; // Manager instance for the simulated or active CAN bus.
static struct can_iso_tp_link_t links[FUZZ_CHANNELS]; // Logical channel handles or native link array.
static struct can_iso_tp_physical_t physical[FUZZ_CHANNELS]; // Physical transmit and receive context associated with the channel.
static struct fuzz_buffer_t rx[FUZZ_CHANNELS]; // Receive context or receive test buffer.
static uint8_t payload[8192]; // Borrowed N-SDU payload bytes or pointer.
static struct tp_can_frame_t last[FUZZ_CHANNELS]; // Most recent frame, counter or timestamp recorded by the fixture.
static uint64_t tokens /* Recorded tokens for outstanding or previously submitted frames. */[FUZZ_CHANNELS], now_us /* Current monotonic or simulated clock sample in microseconds. */;
//Independent mock DL obligations; retain older frames across TP timeout/abort.
// Fuzz pending structure.
struct fuzz_pending_t {
	struct tp_can_frame_t frame; // CAN frame used for the current operation.
	uint64_t token; // Unique token identifying a lower-layer submission.
};
static struct fuzz_pending_t dl_pending[ISO_TP_MAX_PENDING_DL]; // Outstanding simulated lower-layer requests.
static uint32_t rng /* State of the deterministic pseudorandom generator. */, accepted /* Count or collection of driver-accepted submissions. */, completed /* Count of completed N-SDU operations. */;
static unsigned channels /* Registered logical channel handles indexed by channel ID. */, driver_mode /* Selected simulated driver behavior. */, ready_mode /* Selected receive readiness behavior for fuzzing. */;
static uint32_t accepted_lane /* Number of accepted submissions indexed by transport lane. */[FUZZ_CHANNELS][2], completed_lane /* Number of completed requests indexed by transport lane. */[FUZZ_CHANNELS][2];
static unsigned requesting /* Flag indicating a request is currently being submitted. */, request_id /* Identifier of the channel selected for a request. */, request_type /* Addressing lane selected for an N-SDU request. */;

/*
*********************************************************************************************************
*                                        random_value
* Description: Advance the deterministic pseudorandom generator used for fuzz testing.
* Parameters : None.
* Return     : Next pseudorandom value.
* Notes      : None.
*********************************************************************************************************
*/
static uint32_t random_value(void)
{
	rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
	return rng;
}
/*
*********************************************************************************************************
*                                        clock_us
* Description: Return the simulated monotonic clock used by the test or example.
* Parameters : context : [I] Opaque application or thread context.
* Return     : Current simulated time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t TP_CALL clock_us(void* context)
{
	(void)context;
	return now_us;
}
/*
*********************************************************************************************************
*                                        driver
* Description: Simulate driver submissions, confirmations and configured fault conditions.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL driver(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t token, uint64_t deadline_us)
{
	unsigned id = can_iso_tp_get_channel_id(link); // CAN identifier and frame format, or numeric channel identifier.
	assert(id < channels && token && msg->dlc > 0 && (msg->id.is_fd || msg->dlc <= 8));
	if (now_us > deadline_us)
		return TP_DL_EXPIRED;
	if (driver_mode == 1)
		return TP_DL_BUSY;
	if (driver_mode == 2)
		return TP_DL_ERROR;
	last[id] = *msg; tokens[id] = token;
	{
		struct fuzz_pending_t* p = &dl_pending[token % ISO_TP_MAX_PENDING_DL]; // Pointer to the current fixture or pending submission.
		assert(!p->token);
		p->token = token;
		p->frame = *msg;
	}
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : link : [I] Logical channel handle.
*              type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* link, tp_addressing_type_t type, const uint8_t data[], uint32_t size, tp_result_t result)
{
	unsigned id = can_iso_tp_get_channel_id(link); // CAN identifier and frame format, or numeric channel identifier.
	assert(id < channels && type <= TP_FUNCTIONAL);
	assert(data == payload && size && size <= sizeof(payload) && result <= N_CANCELLED);
	assert(completed_lane[id][type] < accepted_lane[id][type] +
		(requesting && request_id == id && request_type == type ? 1u : 0u));
	completed_lane[id][type]++;
	completed++;
}
/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : link : [I] Logical channel handle.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* link, const uint8_t data[], uint32_t size, tp_result_t result)
{
	assert(can_iso_tp_get_channel_id(link) < channels && data && size <= sizeof(rx[0].data) && result <= N_CANCELLED);
}
/*
*********************************************************************************************************
*                                        rx_ready
* Description: Return the test-controlled receive buffer readiness state.
* Parameters : link : [I] Logical channel handle.
*              remaining : [I] Number of remaining N-SDU bytes.
* Return     : The configured readiness result (positive, zero or negative).
* Notes      : None.
*********************************************************************************************************
*/
static int TP_CALL rx_ready(can_iso_tp_link_t* link, uint32_t remaining)
{
	(void)link;
	assert(remaining > 0);
	return ready_mode == 0 ? -1 : ready_mode == 1 ? 0 : 1;
}
/*
*********************************************************************************************************
*                                        run_seed
* Description: Run the randomized event sequence with a specified seed, CAN format and dispatch mode.
* Parameters : seed : [I] Initial deterministic pseudorandom generator state.
*              fd : [I] Nonzero to select CAN FD.
*              dispatch : [I] Manager dispatch mode under test.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void run_seed(uint32_t seed, uint8_t fd, tp_dispatch_mode_t dispatch)
{
	struct can_iso_tp_manager_init_t m = {0}; // Manager initialization settings.
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct tp_can_frame_t msg; // CAN frame being encoded, copied, submitted or inspected.
	tp_status_t status; // API admission or operation status.
	unsigned i /* Iteration index for the current loop. */, j /* Secondary iteration index. */, id /* CAN identifier and frame format, or numeric channel identifier. */, action /* Randomly selected fuzz operation. */, type /* Discriminator identifying the event or addressing mode. */;
	rng = seed; now_us = 1000000; accepted = completed = 0; driver_mode = 0; ready_mode = 2;
	memset(rx, 0xa5, sizeof(rx)); memset(tokens, 0, sizeof(tokens));
	memset(dl_pending, 0, sizeof(dl_pending));
	memset(accepted_lane, 0, sizeof(accepted_lane)); memset(completed_lane, 0, sizeof(completed_lane));
	requesting = 0;
	channels = ISO_TP_MAX_CHANNELS < FUZZ_CHANNELS ? ISO_TP_MAX_CHANNELS : FUZZ_CHANNELS;
	m.get_time_us = clock_us; m.L_Data_request = driver; m.scheduler.dispatch_mode = dispatch;
	assert(can_iso_tp_manager_create(&manager, &m) == TP_STATUS_OK);
	for (i = 0; i < channels; i++)
	{
		can_iso_tp_init_defaults(&c);
		c.address.channel_mode = TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;
		c.address.physical_tx_id.id = 0x600u + i;
		c.address.physical_rx_id.id = 0x700u + i;
		c.address.functional_tx_id.id = 0x7d0u + i;
		c.address.physical_tx_id.is_fd = c.address.physical_rx_id.is_fd = fd;
		c.flow_control.tx_dlc = fd ? 15 : 8;
		c.flow_control.n_wft_max = 3; c.flow_control.fc_bs = 2;
		c.timing.n_as_ms = c.timing.n_ar_ms = c.timing.n_bs_ms = c.timing.n_cr_ms = 15;
		c.timing.n_br_ms = 4; c.timing.n_cs_ms = 200;
		c.rx_buffer = rx[i].data; c.rx_buffer_capacity = sizeof(rx[i].data);
		c.callbacks.N_USData_indication = rx_done; c.callbacks.N_USData_confirm = tx_done; c.callbacks.rx_ready = rx_ready;
		assert(can_iso_tp_manager_add_channel(&manager, (uint16_t)i, &links[i], &physical[i], &c) == TP_STATUS_OK);
	}
	for (i = 0; i < FUZZ_STEPS; i++)
	{
		now_us += random_value() % 2500u;
		id = random_value() % channels; action = random_value() % 16u;
		driver_mode = random_value() % 10u; ready_mode = random_value() % 5u;
		if (action <= 8)
		{
			memset(&msg, 0, sizeof(msg)); msg.id = links[id].config.address.physical_rx_id;
			msg.dlc = (uint8_t)(random_value() % (fd ? 17u : 10u));
			for (j = 0; j < sizeof(msg.data); j++) msg.data[j] = (uint8_t)random_value();
			if (action == 1) {msg.data[0] = 0x10; msg.data[1] = 100; msg.dlc = 8;}
			if (action == 2) {msg.data[0] = 0x21; msg.dlc = 8;}
			if (action == 3) {msg.data[0] = 0x30; msg.data[1] = 0; msg.data[2] = 0; msg.dlc = 8;}
			if (action == 4) {msg.data[0] = 0x01; msg.dlc = 8;}
			if (action == 5) msg.id.id ^= 0x100;
			if (action == 6) msg.id.is_remote = 1;
			if (action == 7) msg.id.reserved = 1;
			status = can_iso_tp_manager_L_Data_indication(&manager, &msg);
			assert(status == TP_STATUS_OK || status == TP_STATUS_INVALID_PARAM || status == TP_STATUS_UNRELATED_FRAME ||
				status == TP_STATUS_QUEUE_FULL || status == TP_STATUS_FAULT);
		}
		else if (action <= 10)
		{
			type = random_value() % 2u;
			requesting = 1; request_id = id; request_type = type;
			status = can_iso_tp_N_USData_request(&links[id], (tp_addressing_type_t)type, payload,
				1u + random_value() % (type == TP_FUNCTIONAL ? 9u : sizeof(payload)));
			assert(status == TP_STATUS_OK || status == TP_STATUS_BUSY || status == TP_STATUS_INVALID_PARAM ||
				status == TP_STATUS_QUEUE_FULL || status == TP_STATUS_FAULT);
			requesting = 0;
			if (status == TP_STATUS_OK) {accepted++; accepted_lane[id][type]++;}
			assert(completed_lane[id][type] <= accepted_lane[id][type] &&
				accepted_lane[id][type] - completed_lane[id][type] <= 1u);
		}
		else if (action <= 12)
		{
			//Mix out-of-order delayed confirmations with duplicate latest confirmations.
			struct fuzz_pending_t p = {0}; // Pointer to the current fixture or pending submission.
			if (action == 11)
			{
				unsigned start = random_value() % ISO_TP_MAX_PENDING_DL; // Initial timestamp, index or counter for the operation.
				for (j = 0; j < ISO_TP_MAX_PENDING_DL; j++)
				{
					unsigned slot = (start + j) % ISO_TP_MAX_PENDING_DL; // Current position in a compact channel or tracking array.
					if (dl_pending[slot].token)
					{
						p = dl_pending[slot];
						break;
					}
				}
			}
			else if (tokens[id])
			{
				p.token = tokens[id];
				p.frame = last[id];
			}
			if (p.token)
			{
				struct fuzz_pending_t* tracked = &dl_pending[p.token % ISO_TP_MAX_PENDING_DL]; // Count of outstanding simulated submissions tracked by the test.
				if (tracked->token == p.token)
					tracked->token = 0;
				status = can_iso_tp_manager_L_Data_confirm(&manager, &p.frame, (int8_t)(random_value() % 2u), p.token);
				assert(status == TP_STATUS_OK || status == TP_STATUS_FAULT || status == TP_STATUS_QUEUE_FULL);
			}
		}
		else if (action == 13)
			(void)can_iso_tp_abort_tx(&links[id], (tp_addressing_type_t)(random_value() % 2u));
		else if (action == 14)
			(void)can_iso_tp_abort_rx(&links[id]);
		else
			(void)can_iso_tp_manager_process(&manager);
		if (dispatch == TP_DISPATCH_PROCESS_ONLY && i % 5u == 0)
			assert(can_iso_tp_manager_process(&manager) == TP_STATUS_OK);
		for (j = 0; j < channels; j++)
		{
			unsigned k; // Iteration index for a nested loop or channel selection.
			for (k = 0; k < sizeof(rx[j].before); k++)
				assert(rx[j].before[k] == 0xa5 && rx[j].after[k] == 0xa5);
		}
	}
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK);
	if (dispatch == TP_DISPATCH_PROCESS_ONLY)
		assert(can_iso_tp_manager_process(&manager) == TP_STATUS_OK);
	assert(accepted == completed);
	for (i = 0; i < channels; i++)
		for (j = 0; j < 2; j++) assert(accepted_lane[i][j] == completed_lane[i][j]);
	for (i = 0; i < ISO_TP_MAX_PENDING_DL; i++)
		if (dl_pending[i].token)
			assert(can_iso_tp_manager_L_Data_confirm(&manager, &dl_pending[i].frame, 0, dl_pending[i].token) == TP_STATUS_OK);
	{
		struct tp_diagnostics_t stats; // Diagnostic snapshot or live diagnostic counters.
		assert(can_iso_tp_manager_get_diagnostics(&manager, &stats) == TP_STATUS_OK);
		assert(stats.dl_pending_confirmations == 0 && stats.dl_accepted == stats.dl_confirmations_received);
	}
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	printf("PASS seeded state fuzz: %u events seed=%08x fd=%u mode=%u, %u accepted requests completed exactly once\n",
		FUZZ_STEPS, seed, (unsigned)fd, (unsigned)dispatch, accepted);
}
/*
*********************************************************************************************************
*                                        main
* Description: Run seeded transport fuzz tests across supported configurations.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	run_seed(0x17a9c1e3u, 0, TP_DISPATCH_INLINE);
	run_seed(0x83bc124du, 0, TP_DISPATCH_PROCESS_ONLY);
#ifdef SUPPORT_CAN_FD
	run_seed(0x91f0c358u, 1, TP_DISPATCH_INLINE);
	run_seed(0x2bcad187u, 1, TP_DISPATCH_PROCESS_ONLY);
#endif
	return 0;
}
