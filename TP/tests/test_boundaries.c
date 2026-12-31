/*
*********************************************************************************************************
*                                        test_boundaries.c
* Description: Regression test: Boundaries.
*********************************************************************************************************
*/
#include "test_shutdown.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct can_iso_tp_manager_t manager /* Manager instance for the simulated or active CAN bus. */, second_manager /* Independent manager storage used to test registration and isolation. */;
static struct can_iso_tp_link_t link /* Native logical channel storage. */, spare /* Additional channel or endpoint storage used in registration tests. */;
static struct can_iso_tp_physical_t physical /* Physical transmit and receive context associated with the channel. */, spare_physical /* Additional physical transport storage for registration tests. */;
static uint8_t tx_buffer /* Application-owned transmit payload storage. */[10000], rx_buffer /* Caller-owned receive reassembly buffer. */[10000];
static struct tp_can_frame_t last; // Most recent frame, counter or timestamp recorded by the fixture.
static uint64_t now_us /* Current monotonic or simulated clock sample in microseconds. */, token /* Unique token identifying a lower-layer submission. */;
static unsigned reads /* Number of simulated clock reads. */, jump_read /* Clock-read index at which to simulate a clock jump. */, sends /* Number of accepted simulated outgoing frames. */, attempts /* Number of simulated driver submission attempts. */, confirm_count /* Number of recorded transmit confirmations. */[2], rx_count /* Number of receive indications recorded by the fixture. */, detail_count /* Number of detailed diagnostic callbacks. */, tests /* Count of passed test cases. */;
static uint64_t driver_delay; // Simulated driver processing delay in microseconds.
static int mode /* Selected transport or test configuration mode. */, ready /* Current readiness value returned by the receive callback. */, reject /* Flag or DL result used to simulate driver rejection. */, tx_result /* Most recent final transmit result. */[2], rx_result /* Most recent final receive result. */, last_detail /* Most recently reported detailed diagnostic code. */;
static uint32_t rx_size; // Size in bytes of the last received N-SDU.
// Increment the passed-case counter and print s [I], the test description.
#define PASS(s) do { tests++; puts("PASS " s); } while (0)

/*
*********************************************************************************************************
*                                        clock_us
* Description: Return the simulated monotonic clock used by the test or example.
* Parameters : arg : [I] Opaque context passed to the callback or thread.
* Return     : Current simulated time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t TP_CALL clock_us(void* arg)
{
	(void)arg;
	if (++reads == jump_read)
		now_us += 11000;
	return now_us;
}
/*
*********************************************************************************************************
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : l : [I] Logical channel handle.
*              type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* l, tp_addressing_type_t type, const uint8_t data[], uint32_t size, tp_result_t result)
{
	(void)l;
	assert(type <= TP_FUNCTIONAL && data == tx_buffer && size);
	confirm_count[type]++;
	tx_result[type] = result;
}
/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : l : [I] Logical channel handle.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* l, const uint8_t data[], uint32_t size, tp_result_t result)
{
	(void)l;
	assert(data && size <= sizeof(rx_buffer));
	rx_count++;
	rx_size = size;
	rx_result = result;
}
/*
*********************************************************************************************************
*                                        error_detail
* Description: Record the reported diagnostic detail and update the test counter.
* Parameters : l : [I] Logical channel handle.
*              detail : [I] Detailed diagnostic code.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL error_detail(can_iso_tp_link_t* l, tp_error_detail_t detail)
{
	(void)l;
	last_detail = detail;
	detail_count++;
}
/*
*********************************************************************************************************
*                                        rx_ready
* Description: Return the test-controlled receive buffer readiness state.
* Parameters : l : [I] Logical channel handle.
*              remaining : [I] Number of remaining N-SDU bytes.
* Return     : The configured readiness result (positive, zero or negative).
* Notes      : None.
*********************************************************************************************************
*/
static int TP_CALL rx_ready(can_iso_tp_link_t* l, uint32_t remaining)
{
	(void)l;
	assert(remaining);
	return ready;
}
/*
*********************************************************************************************************
*                                        poll
* Description: Advance simulated time and process pending transport work.
* Parameters : us : [I] Simulated time advance in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void poll(uint64_t us)
{
	now_us += us;
	assert(can_iso_tp_manager_process(&manager) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        driver
* Description: Simulate driver submissions, confirmations and configured fault conditions.
* Parameters : l : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              t : [I] Token identifying the simulated submission.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL driver(can_iso_tp_link_t* l, const struct tp_can_frame_t* msg, uint64_t t, uint64_t deadline_us)
{
	attempts++;
	now_us += driver_delay;
	//Check at the actual submission boundary, not when the callback was entered.
	if (now_us > deadline_us)
		return TP_DL_EXPIRED;
	if (reject)
		return reject == 1 ? TP_DL_BUSY : TP_DL_ERROR;
	last = *msg;
	token = t;
	sends++;
	if (mode == 1 || mode == 2)
	{
		int confirm_early = mode == 2; // Flag enabling immediate confirmation during the driver callback.
		mode = 0;
		poll(1000);
		if (confirm_early)
		{
			now_us += 8000;
			assert(can_iso_tp_L_Data_confirm(l, msg, 0, t) == TP_STATUS_OK);
			poll(12000);
		}
		else
			poll(20000);
	}
	else if (mode == 3)
	{
		mode = 0;
		//Abort precedes a future request: must not release that future reservation.
		assert(can_iso_tp_abort_tx(l, TP_FUNCTIONAL) == TP_STATUS_OK);
		assert(can_iso_tp_N_USData_request(l, TP_FUNCTIONAL, tx_buffer, 2) == TP_STATUS_OK);
	}
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        config
* Description: Construct the channel configuration used by the test fixture.
* Parameters : None.
* Return     : Initialized channel configuration.
* Notes      : None.
*********************************************************************************************************
*/
static struct can_iso_tp_init_t config(void)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	can_iso_tp_init_defaults(&c);
	c.address.channel_mode = TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;
	c.address.physical_tx_id.id = 0x7C1;
	c.address.physical_rx_id.id = 0x7C2;
	c.address.functional_tx_id.id = 0x7df;
	c.rx_buffer = rx_buffer;
	c.rx_buffer_capacity = sizeof(rx_buffer);
	c.callbacks.N_USData_confirm = tx_done;
	c.callbacks.N_USData_indication = rx_done;
	c.callbacks.report_error = error_detail;
	c.timing.n_as_ms = 10; c.timing.n_ar_ms = 10; c.timing.n_bs_ms = 20;
	c.timing.n_br_ms = 4; c.timing.n_cs_ms = 2; c.timing.n_cr_ms = 100;
	c.flow_control.n_wft_max = 2;
	return c;
}
/*
*********************************************************************************************************
*                                        manager_config
* Description: Construct a manager configuration using the simulated clock and driver.
* Parameters : None.
* Return     : Initialized manager configuration.
* Notes      : None.
*********************************************************************************************************
*/
static struct can_iso_tp_manager_init_t manager_config(void)
{
	struct can_iso_tp_manager_init_t m = {0}; // Manager initialization settings.
	m.get_time_us = clock_us;
	m.L_Data_request = driver;
	return m;
}
/*
*********************************************************************************************************
*                                        cleanup
* Description: Stop and release the managers owned by this test fixture.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void cleanup(void)
{
	if (manager.init_magic)
	{
		now_us = manager.last_clock_us;
		mode = 0;
		assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK);
		if (manager.config.scheduler.dispatch_mode == TP_DISPATCH_PROCESS_ONLY && manager.state != TP_MANAGER_STOPPED)
			assert(can_iso_tp_manager_process(&manager) == TP_STATUS_OK);
		assert(test_shutdown(&manager) == TP_STATUS_OK);
	}
}
/*
*********************************************************************************************************
*                                        setup_with_manager
* Description: Initialize the fixture using the supplied channel and manager configurations.
* Parameters : c : [I] Test channel configuration.
*              m : [I] Test manager configuration or instance.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void setup_with_manager(struct can_iso_tp_init_t c, struct can_iso_tp_manager_init_t m)
{
	cleanup();
	now_us = 1000000;
	reads = jump_read = sends = attempts = rx_count = detail_count = 0;
	confirm_count[0] = confirm_count[1] = 0;
	driver_delay = 0;
	mode = reject = 0;
	ready = 1;
	tx_result[0] = tx_result[1] = rx_result = last_detail = -1;
	memset(rx_buffer, 0, sizeof(rx_buffer));
	assert(can_iso_tp_manager_create(&manager, &m) == TP_STATUS_OK);
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, c.address.channel_mode == TP_CHANNEL_FUNCTIONAL_ONLY ? NULL : &physical, &c) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        setup
* Description: Initialize the fixture and register the required test channels.
* Parameters : c : [I] Test channel configuration.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void setup(struct can_iso_tp_init_t c)
{
	setup_with_manager(c, manager_config());
}
/*
*********************************************************************************************************
*                                        request
* Description: Submit an N-SDU request through the fixture and verify admission.
* Parameters : type : [I] Physical or functional addressing lane.
*              size : [I] Payload or storage size in bytes.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void request(tp_addressing_type_t type, uint32_t size)
{
	assert(can_iso_tp_N_USData_request(&link, type, tx_buffer, size) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        confirm
* Description: Inject a confirmation for a simulated outstanding driver frame.
* Parameters : error : [I] Lower-layer completion status or transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void confirm(int8_t error)
{
	struct tp_can_frame_t msg = last; // CAN frame being encoded, copied, submitted or inspected.
	assert(can_iso_tp_L_Data_confirm(&link, &msg, error, token) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        indicate
* Description: Construct a CAN frame from the PCI and leading data bytes and inject it into the
*              receiver.
* Parameters : pci : [I] First data byte containing the PCI.
*              b1 : [I] Second byte of the CAN data field.
*              b2 : [I] Third byte of the CAN data field.
*              dlc : [I] CAN data length code.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void indicate(uint8_t pci, uint8_t b1, uint8_t b2, uint8_t dlc)
{
	struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
	msg.id = link.config.address.physical_rx_id;
	msg.dlc = dlc;
	msg.data[0] = pci; msg.data[1] = b1; msg.data[2] = b2;
	assert(can_iso_tp_L_Data_indication(&link, &msg) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        ff
* Description: Inject a FirstFrame to begin the simulated segmented reception.
* Parameters : length : [I] Payload length in bytes.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void ff(unsigned length)
{
	indicate((uint8_t)(0x10 | (length >> 8)), (uint8_t)length, 0, 8);
}
/*
*********************************************************************************************************
*                                        cf
* Description: Inject a ConsecutiveFrame with the specified sequence number.
* Parameters : sn : [I] Four-bit ConsecutiveFrame sequence number.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void cf(unsigned sn)
{
	indicate((uint8_t)(0x20 | (sn & 15)), (uint8_t)sn, 0, 8);
}
/*
*********************************************************************************************************
*                                        fc
* Description: Inject a FlowControl frame with the specified status, block size and separation time.
* Parameters : status : [I] FlowControl status to encode.
*              bs : [I] FlowControl block size.
*              stmin : [I] Encoded STmin separation time.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void fc(unsigned status, unsigned bs, unsigned stmin)
{
	indicate((uint8_t)(0x30 | status), (uint8_t)bs, (uint8_t)stmin, 8);
}
/*
*********************************************************************************************************
*                                        test_deadlines
* Description: Check timeout boundaries and inclusive deadline handling.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_deadlines(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	setup(c);
	jump_read = 4; //create, enqueue, start timer, final request clock
	request(TP_PHYSICAL, 2);
	assert(!attempts && !sends && tx_result[0] == N_TIMEOUT_A);
	PASS("N_As final core deadline_us check prevents late submission");
	setup(c); driver_delay = 11000; request(TP_PHYSICAL, 2);
	assert(attempts == 1 && !sends && tx_result[0] == N_TIMEOUT_A);
	PASS("DL actual submission deadline_us prevents late physical SF");
	c.timing.functional_n_as_ms = 3; setup(c);
	driver_delay = 3001; request(TP_FUNCTIONAL, 2);
	assert(!sends && tx_result[1] == N_TIMEOUT_A);
	PASS("functional N_As actual submission deadline_us");
	c = config(); c.timing.n_br_ms = 20; c.timing.n_ar_ms = 5;
	setup(c); driver_delay = 5001; ff(20);
	assert(!sends && rx_result == N_TIMEOUT_A);
	PASS("N_Ar actual submission deadline_us");
	c = config(); setup(c); driver_delay = 4001; ff(20);
	assert(!sends && rx_result == N_ERROR && last_detail == TP_DETAIL_N_BR);
	PASS("N_Br deadline_us remains active up to actual first FC request");
	setup(c); request(TP_PHYSICAL, 20); confirm(0);
	driver_delay = 2001; fc(0, 0, 0);
	assert(sends == 1 && tx_result[0] == N_ERROR && last_detail == TP_DETAIL_N_CS);
	PASS("N_Cs deadline_us remains active up to actual first CF request");
	setup(c); reject = 2; request(TP_PHYSICAL, 2);
	assert(attempts == 1 && !sends && tx_result[0] == N_ERROR && last_detail == TP_DETAIL_DRIVER);
	PASS("fatal DL rejection is not retried");
}
/*
*********************************************************************************************************
*                                        test_poll_order
* Description: Check the ordering of queued events relative to timer processing.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_poll_order(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	setup(c); mode = 1; request(TP_PHYSICAL, 2);
	assert(confirm_count[0] == 1 && tx_result[0] == N_TIMEOUT_A);
	PASS("coalesced poll catches timeout after queue drain");
	setup(c); mode = 2; request(TP_PHYSICAL, 2);
	assert(confirm_count[0] == 1 && tx_result[0] == N_OK);
	PASS("catch-up poll cannot overtake a timely queued confirmation");
}
/*
*********************************************************************************************************
*                                        test_early_frames
* Description: Check provisional handling of FC and CF frames arriving before confirmations.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_early_frames(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	unsigned i; // Iteration index for the current loop.
	setup(c); ff(2106);
	//300 CFs, far above the previous 16-frame storage limit.
	for (i = 1; i <= 300; i++)
	{
		now_us++;
		cf(i);
	}
	assert(rx_count == 0 && sends == 1);
	confirm(0);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 2106);
	for (i = 1; i <= 300; i++)
		assert(rx_buffer[6 + (i - 1) * 7] == (uint8_t)i);
	PASS("300 early CFs provisionally reassembled with correct payload and SN wraps");
	c.flow_control.fc_bs = 2; setup(c); ff(27); cf(1); cf(2);
	assert(sends == 1 && rx_count == 0);
	confirm(0); assert(sends == 2 && rx_count == 0);
	confirm(0); cf(3);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 27);
	PASS("early CF block boundary defers next FC until previous confirmation");
	setup(c); ff(20); cf(2); assert(!rx_count); confirm(0);
	assert(rx_count == 1 && rx_result == N_WRONG_SN);
	PASS("early wrong SN deferred to successful FC confirmation");
	setup(c); ff(20); cf(1); cf(2); assert(!rx_count); confirm(1);
	assert(rx_count == 1 && rx_result == N_ERROR);
	PASS("failed CTS confirmation cannot publish provisional success");
	c = config(); setup(c); request(TP_PHYSICAL, 20);
	for (i = 0; i < 300; i++)
		fc(1, 0xff, 0xff);
	fc(0, 0, 0); confirm(0); confirm(0); confirm(0);
	assert(sends == 3 && tx_result[0] == N_OK);
	PASS("300 early FC.WAIT values compressed without losing decisive CTS");
}
/*
*********************************************************************************************************
*                                        test_abort
* Description: Check cancellation of active transfers and outstanding confirmations.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_abort(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct tp_can_frame_t stale; // Frame or timestamp retained to exercise stale-event handling.
	uint64_t old_token; // Previously issued token retained for late-confirm testing.
	setup(c); request(TP_PHYSICAL, 2);
	stale = last; old_token = token;
	assert(can_iso_tp_abort_tx(&link, TP_PHYSICAL) == TP_STATUS_OK);
	assert(confirm_count[0] == 1 && tx_result[0] == N_CANCELLED);
	request(TP_PHYSICAL, 2);
	assert(token != old_token);
	assert(can_iso_tp_L_Data_confirm(&link, &stale, 0, old_token) == TP_STATUS_OK);
	assert(confirm_count[0] == 1); confirm(0);
	assert(confirm_count[0] == 2 && tx_result[0] == N_OK);
	PASS("cancel physical TX once, late token cannot complete new TX");
	setup(c); ff(20); confirm(0); cf(1);
	assert(can_iso_tp_abort_rx(&link) == TP_STATUS_OK);
	assert(rx_count == 1 && rx_result == N_CANCELLED);
	cf(2); assert(rx_count == 1);
	PASS("cancel RX and ignore subsequent CF");
	setup(c); request(TP_PHYSICAL, 20); request(TP_FUNCTIONAL, 2); ff(20);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_BUSY);
	assert(can_iso_tp_manager_abort_all(&manager) == TP_STATUS_OK);
	assert(confirm_count[0] == 1 && confirm_count[1] == 1 && rx_count == 1);
	assert(tx_result[0] == N_CANCELLED && tx_result[1] == N_CANCELLED && rx_result == N_CANCELLED);
	assert(can_iso_tp_manager_abort_all(&manager) == TP_STATUS_OK);
	assert(confirm_count[0] == 1 && confirm_count[1] == 1 && rx_count == 1);
	PASS("abort all physical, functional and RX lanes exactly once");
	setup(c); mode = 3; request(TP_PHYSICAL, 2);
	assert(sends == 2 && !confirm_count[1]); confirm(0);
	assert(confirm_count[1] == 1 && tx_result[1] == N_OK);
	PASS("FIFO abort does not release a later request reservation");
}
/*
*********************************************************************************************************
*                                        test_config_and_stats
* Description: Check configuration validation and timing statistics publication.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_config_and_stats(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct can_iso_tp_manager_init_t m = manager_config(); // Manager initialization settings.
	struct can_iso_tp_timing_stats_t stats; // Transport timing statistics for the selected channel.
	uint64_t deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
	setup(c);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &deadline_us) == TP_STATUS_OK && deadline_us == UINT64_MAX);
	request(TP_PHYSICAL, 2);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &deadline_us) == TP_STATUS_OK && deadline_us == now_us + 10001);
	now_us += 1100; confirm(0);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK);
	assert(stats.timer[TP_TIMER_AS].samples == 1 && stats.timer[TP_TIMER_AS].max_us == 1100);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &deadline_us) == TP_STATUS_OK && deadline_us == UINT64_MAX);
	PASS("absolute deadline_us query and measured N_As statistics");
	setup(c); reject = 1; request(TP_PHYSICAL, 2);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &deadline_us) == TP_STATUS_OK && deadline_us == now_us + 1000);
	PASS("deadline_us query includes DL busy retry");
	c.timing.n_cs_ms = 200; setup(c); request(TP_PHYSICAL, 20); confirm(0); fc(0, 0, 0xf1); confirm(0);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &deadline_us) == TP_STATUS_OK && deadline_us == now_us + 100);
	poll(100); confirm(0);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK && stats.timer[TP_TIMER_CS].samples == 2);
	assert(stats.timer[TP_TIMER_CS].max_us == 100 && stats.timer[TP_TIMER_BS].samples == 1);
	PASS("deadline_us query includes STmin and statistics cover N_Cs/N_Bs");
	c = config(); setup(c); ff(20); now_us += 1000; confirm(0);
	now_us += 2000; cf(1); now_us += 3000; cf(2);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK);
	assert(stats.timer[TP_TIMER_BR].samples == 1 && stats.timer[TP_TIMER_AR].last_us == 1000);
	assert(stats.timer[TP_TIMER_CR].samples == 2 && stats.timer[TP_TIMER_CR].max_us == 3000);
	PASS("N_Br/N_Ar/N_Cr statistics");
	setup(c); assert(can_iso_tp_manager_create(&second_manager, &m) == TP_STATUS_OK);
	assert(can_iso_tp_manager_add_channel(&second_manager, 0, &link, &spare_physical, &c) == TP_STATUS_ADDRESS_CONFLICT);
	assert(can_iso_tp_manager_add_channel(&second_manager, 0, &spare, &physical, &c) == TP_STATUS_ADDRESS_CONFLICT);
	assert(test_shutdown(&second_manager) == TP_STATUS_OK);
	assert(can_iso_tp_manager_create(&second_manager, &m) == TP_STATUS_OK);
	c.flow_control.fc_wait_interval_ms = c.timing.n_br_ms;
	assert(can_iso_tp_manager_add_channel(&second_manager, 0, &spare, &spare_physical, &c) == TP_STATUS_INVALID_PARAM);
	c.flow_control.fc_wait_interval_ms = 0; c.address.physical_tx_id.id = 0x20000000u; c.address.physical_tx_id.is_extended = 1;
	assert(can_iso_tp_manager_add_channel(&second_manager, 0, &spare, &spare_physical, &c) == TP_STATUS_INVALID_PARAM);
	assert(test_shutdown(&second_manager) == TP_STATUS_OK);
	PASS("invalid WAIT interval and 30-bit CAN ID, duplicate ownership rejected");
	c = config(); c.address.channel_mode = TP_CHANNEL_FUNCTIONAL_ONLY; c.rx_buffer = NULL; c.rx_buffer_capacity = 0;
	setup(c); assert(link.physical == NULL);
	request(TP_FUNCTIONAL, 2); assert(can_iso_tp_abort_tx(&link, TP_FUNCTIONAL) == TP_STATUS_OK);
	assert(tx_result[1] == N_CANCELLED);
	assert(can_iso_tp_abort_rx(&link) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_N_USData_request(&link, TP_PHYSICAL, tx_buffer, 2) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_L_Data_confirm(&link, &last, 0, 0) == TP_STATUS_INVALID_PARAM);
	PASS("dedicated functional link has no physical storage, no legacy confirmation");
}
/*
*********************************************************************************************************
*                                        test_remaining_parameters
* Description: Exercise additional configured transport timer and flow-control parameters.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_remaining_parameters(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	unsigned i; // Iteration index for the current loop.
	c.rx_buffer_capacity = 8; setup(c); ff(20); assert(last.data[0] == 0x32);
	now_us += 10001; confirm(0);
	assert(rx_count == 1 && rx_result == N_TIMEOUT_A && rx_size == 0 && last_detail == TP_DETAIL_FC_FAILED);
	PASS("FC.OVFLW transmission failure is visible to upper layer");
	c = config(); c.callbacks.rx_ready = rx_ready; setup(c); ready = -1; ff(20);
	assert(rx_count == 1 && rx_result == N_ERROR && !sends);
	PASS("negative rx_ready return is not treated as readiness");
	c.flow_control.n_wft_max = 255; c.flow_control.fc_wait_interval_ms = 1; setup(c); ready = 0; ff(20);
	for (i = 0; i < 255; i++) { poll(1000); assert(last.data[0] == 0x31); confirm(0); }
	assert(sends == 255 && !rx_count);
	poll(4000); assert(sends == 255 && rx_result == N_WFT_OVRN);
	PASS("maximum WFTmax=255 cannot wrap or send WAIT number 256");
	c = config(); c.flow_control.fc_bs = 255; setup(c); ff(1805); confirm(0);
	for (i = 1; i <= 255; i++) cf(i);
	assert(sends == 2 && !rx_count); confirm(0); cf(256); cf(257);
	assert(rx_count == 1 && rx_result == N_OK && sends == 2);
	PASS("maximum BS=255 and SN wrap across block boundary");
	c = config(); c.padding.padding_byte = 0xaa; setup(c); request(TP_PHYSICAL, 2);
	for (i = 3; i < 8; i++) assert(last.data[i] == 0xaa);
	confirm(0); ff(20); for (i = 3; i < 8; i++) assert(last.data[i] == 0xaa);
	PASS("padding_byte applied to both data and FC");
	c = config(); c.padding.rx_padding_mode = TP_RX_PADDING_REQUIRE_OPTIMIZED; setup(c);
	indicate(1, 0x42, 0, 8); assert(!rx_count);
	indicate(1, 0x42, 0, 2); assert(rx_count == 1 && rx_result == N_OK);
	PASS("strict optimized receive length mode");
}
/*
*********************************************************************************************************
*                                        test_channel_modes
* Description: Check physical-only, functional-only and combined lane configurations.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_channel_modes(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct can_iso_tp_manager_init_t m = manager_config(); // Manager initialization settings.
	struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
	assert(c.address.channel_mode == TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL);
	assert(c.padding.rx_padding_mode == TP_RX_PADDING_ACCEPT_BOTH);
	assert(c.padding.tx_padding_mode == TP_TX_PADDING_PAD_TO_8);
	setup(c);
	request(TP_PHYSICAL, 2);
	confirm(0);
	request(TP_FUNCTIONAL, 2);
	confirm(0);
	assert(confirm_count[0] == 1 && confirm_count[1] == 1);
	PASS("explicit combined channel mode enables both independent TX lanes");
	c.address.channel_mode = TP_CHANNEL_PHYSICAL_ONLY;
	c.address.functional_tx_id.id = 0xffffffffu; //Disabled address is not validated or routed.
	setup(c);
	request(TP_PHYSICAL, 2);
	confirm(0);
	assert(can_iso_tp_N_USData_request(&link, TP_FUNCTIONAL, tx_buffer, 2) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_abort_tx(&link, TP_FUNCTIONAL) == TP_STATUS_INVALID_PARAM);
	PASS("physical-only mode rejects functional operations");
	cleanup();
	assert(can_iso_tp_manager_create(&manager, &m) == TP_STATUS_OK);
	c = config();
	c.address.channel_mode = (tp_channel_mode_t)255;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	c.address.channel_mode = (tp_channel_mode_t)-1;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	c = config();
	c.padding.rx_padding_mode = (tp_rx_padding_mode_t)3;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	c.padding.rx_padding_mode = (tp_rx_padding_mode_t)-1;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	c = config();
	c.padding.tx_padding_mode = (tp_tx_padding_mode_t)2;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	c.padding.tx_padding_mode = (tp_tx_padding_mode_t)-1;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	assert(manager.channel_count == 0 && !link.init_magic && !physical.owner);
	PASS("out-of-range and negative mode values rejected without registration");
	c = config();
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, NULL, &c) == TP_STATUS_INVALID_PARAM);
	c.address.channel_mode = TP_CHANNEL_PHYSICAL_ONLY;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, NULL, &c) == TP_STATUS_INVALID_PARAM);
	c.address.channel_mode = TP_CHANNEL_FUNCTIONAL_ONLY;
	assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	PASS("channel mode and physical storage contract enforced");
	c = config();
	c.address.channel_mode = TP_CHANNEL_FUNCTIONAL_ONLY;
	c.timing.n_ar_ms = c.timing.n_bs_ms = c.timing.n_br_ms = c.timing.n_cs_ms = c.timing.n_cr_ms = 0;
	c.callbacks.N_USData_indication = NULL;
	c.rx_buffer = NULL;
	c.rx_buffer_capacity = 0;
	setup(c);
	msg.id = c.address.physical_rx_id; msg.dlc = 8; msg.data[0] = 1;
	assert(can_iso_tp_manager_L_Data_indication(&manager, &msg) == TP_STATUS_UNRELATED_FRAME);
	request(TP_FUNCTIONAL, 7);
	confirm(0);
	assert(confirm_count[1] == 1 && tx_result[1] == N_OK);
	assert(can_iso_tp_N_USData_request(&link, TP_FUNCTIONAL, tx_buffer, 8) == TP_STATUS_INVALID_PARAM);
	PASS("functional-only mode requires no RX buffer or physical timers");
}
/*
*********************************************************************************************************
*                                        test_cf_length_policy
* Description: Check valid and invalid ConsecutiveFrame length handling.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_cf_length_policy(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	c.padding.rx_padding_mode = TP_RX_PADDING_REQUIRE_OPTIMIZED;
	setup(c); ff(14); assert(last.data[0] == 0x30); confirm(0);
	indicate(0x21, 1, 0, 7);
	assert(physical.rx_context.rx_offset == 6 && !rx_count);
	cf(1);
	indicate(0x22, 2, 0, 8);
	indicate(0x22, 2, 0, 3);
	assert(physical.rx_context.rx_offset == 13 && !rx_count);
	indicate(0x22, 2, 0, 2);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 14 && rx_buffer[13] == 2);
	PASS("optimized final CF requires exact short length, non-final CF uses RX_DL");
	c.padding.rx_padding_mode = TP_RX_PADDING_REQUIRE_PADDED;
	setup(c); ff(14); confirm(0); cf(1);
	indicate(0x22, 2, 0, 2);
	assert(!rx_count && physical.rx_context.rx_offset == 13);
	cf(2);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 14);
	PASS("padded final CF rejects an optimized length");
	c = config();
	setup(c); ff(14); confirm(0); cf(1);
	now_us += 99000;
	indicate(0x22, 2, 0, 3);
	poll(1001);
	assert(rx_count == 1 && rx_result == N_TIMEOUT_CR && rx_size == 13);
	PASS("malformed final CF cannot refresh N_Cr");
	setup(c); ff(14);
	indicate(0x21, 1, 0, 7);
	cf(1); indicate(0x22, 2, 0, 2);
	assert(!rx_count && physical.rx_context.rx_offset == 14);
	confirm(0);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 14);
	PASS("provisional CF reassembly uses same length validation before CTS confirmation");
#ifdef SUPPORT_CAN_FD
	c = config();
	c.address.physical_tx_id.is_fd = c.address.physical_rx_id.is_fd = c.address.functional_tx_id.is_fd = 1;
	c.flow_control.tx_dlc = 15;
	setup(c);
	indicate(0x10, 82, 0, 15); //62 bytes in the FF; 20 remain.
	confirm(0);
	indicate(0x21, 1, 2, 11); //20 frame bytes: too short.
	indicate(0x21, 1, 2, 13); //32 frame bytes: too large.
	assert(!rx_count && physical.rx_context.rx_offset == 62);
	indicate(0x21, 1, 2, 12); //24 frame bytes: minimal CAN FD DLC.
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 82);
	PASS("FD final CF must use the minimum valid DLC rounding");
#endif
}
/*
*********************************************************************************************************
*                                        test_busy_preparation_budgets
* Description: Check preparation deadlines when simulated DL reports BUSY.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_busy_preparation_budgets(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct can_iso_tp_timing_stats_t stats; // Transport timing statistics for the selected channel.
	uint64_t due; // Absolute time at which the current action is due.
	//A rejected attempt is not a successful lower-layer request.
	setup(c); reject = 1; ff(20);
	assert(!sends && physical.rx_context.preparation_pending);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK && !stats.timer[TP_TIMER_BR].samples);
	poll(3900);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &due) == TP_STATUS_OK &&
		due == now_us + 100);
	reject = 0; poll(100);
	assert(sends == 1 && last.data[0] == 0x30 && !physical.rx_context.preparation_pending);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
		stats.timer[TP_TIMER_BR].last_us == 4000 && stats.timer[TP_TIMER_BR].samples == 1);
	confirm(0); cf(1); cf(2); assert(rx_result == N_OK);
	PASS("FC BUSY preserves N_Br, exact-deadline acceptance and successful-attempt statistics");
	setup(c); reject = 1; ff(20); reject = 0; poll(4001);
	assert(!sends && rx_result == N_ERROR && last_detail == TP_DETAIL_N_BR);
	PASS("FC BUSY cannot submit beyond original N_Br");
	setup(c); request(TP_PHYSICAL, 20); confirm(0);
	reject = 1; fc(0, 0, 0);
	assert(sends == 1 && physical.tx_context.preparation_pending);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK && !stats.timer[TP_TIMER_CS].samples);
	reject = 0; poll(2000);
	assert(sends == 2 && last.data[0] == 0x21 && !physical.tx_context.preparation_pending);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
		stats.timer[TP_TIMER_CS].last_us == 2000 && stats.timer[TP_TIMER_CS].samples == 1);
	confirm(0); confirm(0); assert(tx_result[0] == N_OK);
	PASS("CF BUSY preserves N_Cs, exact-deadline acceptance and successful-attempt statistics");
	setup(c); request(TP_PHYSICAL, 20); confirm(0);
	reject = 1; fc(0, 0, 0); reject = 0; poll(2001);
	assert(sends == 1 && tx_result[0] == N_ERROR && last_detail == TP_DETAIL_N_CS);
	PASS("CF BUSY cannot submit beyond original N_Cs");
	c.timing.n_ar_ms = 1; setup(c); reject = 1; ff(20); reject = 0; poll(1001);
	assert(!sends && rx_result == N_TIMEOUT_A);
	c.timing.n_as_ms = 1; setup(c); request(TP_PHYSICAL, 20); confirm(0);
	reject = 1; fc(0, 0, 0); reject = 0; poll(1001);
	assert(sends == 1 && tx_result[0] == N_TIMEOUT_A);
	PASS("earlier N_Ar/N_As deadline takes precedence over preparation budget on BUSY");
}
/*
*********************************************************************************************************
*                                        test_deferred_timestamps
* Description: Check delivery of frames and confirmations with deferred timestamps.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_deferred_timestamps(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	c.timing.n_cr_ms = 3; setup(c); ff(20);
	now_us += 1000; cf(1);
	now_us += 5000; confirm(0);
	assert(rx_count == 1 && rx_result == N_TIMEOUT_CR);
	cf(2); assert(rx_count == 1);
	PASS("late CTS confirmation cannot extend N_Cr after an already accepted early CF");
	setup(c); ff(20); now_us += 1000; cf(1);
	now_us += 1000; confirm(0);
	assert(physical.rx_context.timer.start_us == now_us - 1000);
	now_us += 2000; cf(2); assert(rx_count == 1 && rx_result == N_OK);
	PASS("early CF N_Cr exact boundary measured from actual CF arrival");
	setup(c); ff(20); now_us += 1000; cf(1);
	now_us += 1000; confirm(0);
	now_us += 2001; cf(2); assert(rx_count == 1 && rx_result == N_TIMEOUT_CR);
	PASS("early CF N_Cr boundary plus one microsecond rejected");
	c = config(); c.flow_control.fc_bs = 1; setup(c); ff(20);
	now_us += 1000; cf(1);
	now_us += 5000; confirm(0);
	assert(rx_count == 1 && rx_result == N_ERROR && last_detail == TP_DETAIL_N_BR && sends == 1);
	PASS("early block boundary preserves N_Br time of last CF, no late FC");
	setup(c); ff(20); now_us += 1000; cf(1);
	now_us += 1000; reject = 1; confirm(0);
	assert(physical.rx_context.preparation_timer.start_us == now_us - 1000);
	reject = 0; poll(3000); assert(sends == 2 && last.data[0] == 0x30);
	confirm(0); cf(2); assert(rx_result == N_OK);
	PASS("early block boundary N_Br exact deadline survives BUSY");
	c = config(); setup(c); request(TP_PHYSICAL, 20);
	now_us += 1000; fc(0, 0, 0);
	now_us += 2001; confirm(0);
	assert(sends == 1 && tx_result[0] == N_ERROR && last_detail == TP_DETAIL_N_CS);
	PASS("early CTS cannot extend N_Cs by delaying FF confirmation");
	c.timing.n_bs_ms = 3; setup(c); request(TP_PHYSICAL, 20);
	now_us += 1000; fc(1, 0, 0);
	now_us += 3001; confirm(0);
	assert(sends == 1 && tx_result[0] == N_TIMEOUT_BS);
	PASS("deferred FC.WAIT reloads N_Bs from WAIT arrival");
}
/*
*********************************************************************************************************
*                                        test_wft_failure_classification
* Description: Check reporting of local WAIT allowance and readiness failures.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_wft_failure_classification(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	c.callbacks.rx_ready = rx_ready; c.flow_control.n_wft_max = 0;
	setup(c); driver_delay = 4001; ff(20);
	assert(!sends && rx_result == N_ERROR && last_detail == TP_DETAIL_N_BR);
	PASS("N_WFTmax zero and ready RX delayed CTS reports N_Br, not WFT overrun");
	setup(c); ready = 0; ff(20); poll(4000);
	assert(!sends && rx_result == N_WFT_OVRN && last_detail == TP_DETAIL_WFT_OVERRUN);
	PASS("genuinely exhausted WAIT allowance has its own error detail");
	c.flow_control.n_wft_max = 1; c.flow_control.fc_wait_interval_ms = 1;
	setup(c); ready = 0; ff(20); poll(1000);
	assert(last.data[0] == 0x31); confirm(0);
	assert(physical.rx_context.wait_frames_confirmed == 1);
	ready = 1; reject = 1; poll(1000); assert(physical.rx_context.state == TP_RX_FC_WAIT_REQUEST);
	reject = 0; poll(3001);
	assert(sends == 1 && rx_result == N_ERROR && last_detail == TP_DETAIL_N_BR);
	PASS("CTS after last allowed WAIT cannot be misclassified as WFT overrun");
}
/*
*********************************************************************************************************
*                                        indicate_with_padding
* Description: Construct and inject a frame with explicit padding content.
* Parameters : pci : [I] First data byte containing the PCI.
*              b1 : [I] Second byte of the CAN data field.
*              b2 : [I] Third byte of the CAN data field.
*              dlc : [I] CAN data length code.
*              padding : [I] Value used to fill padding bytes.
*              used_len : [I] Number of meaningful frame bytes before padding.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void indicate_with_padding(uint8_t pci, uint8_t b1, uint8_t b2, uint8_t dlc,
	uint8_t padding, uint8_t used_len)
{
	struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
	msg.id = link.config.address.physical_rx_id;
	msg.dlc = dlc;
	memset(msg.data, 0, sizeof(msg.data));
	msg.data[0] = pci; msg.data[1] = b1; msg.data[2] = b2;
	memset(&msg.data[used_len], padding, sizeof(msg.data) - used_len);
	assert(can_iso_tp_L_Data_indication(&link, &msg) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        test_padding_content
* Description: Check optional receive-padding content validation.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_padding_content(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	c.padding.rx_padding_content = TP_RX_PADDING_CONTENT_CHECK;
	c.padding.rx_padding_byte = 0xa5;
	c.padding.padding_byte = 0xcc;
	setup(c);
	indicate_with_padding(1, 0x42, 0, 8, 0xa4, 2);
	assert(!rx_count);
	indicate_with_padding(1, 0x42, 0, 8, 0xa5, 2);
	assert(rx_count == 1 && rx_result == N_OK);
	indicate(1, 0x42, 0, 2); assert(rx_count == 2);
	PASS("optional SF padding-byte validation is independent of TX byte and accepts no-padding frame");
	setup(c); request(TP_PHYSICAL, 20);
	assert(last.data[0] == 0x10); confirm(0);
	indicate_with_padding(0x30, 0, 0, 8, 0xa4, 3);
	assert(sends == 1);
	indicate_with_padding(0x30, 0, 0, 8, 0xa5, 3);
	assert(sends == 2); confirm(0); confirm(0); assert(tx_result[0] == N_OK);
	PASS("incorrect FC padding ignored, valid FC advances physical TX");
	setup(c); ff(14); assert(last.data[3] == 0xcc); confirm(0); cf(1);
	indicate_with_padding(0x22, 2, 0, 8, 0xa4, 2);
	assert(!rx_count && physical.rx_context.rx_offset == 13);
	indicate_with_padding(0x22, 2, 0, 8, 0xa5, 2);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 14);
	PASS("final padded CF validates only trailing padding, non-final CF payload is unrestricted");
	c.padding.rx_padding_content = TP_RX_PADDING_CONTENT_IGNORE;
	setup(c); indicate_with_padding(1, 0x42, 0, 8, 0xa4, 2);
	assert(rx_count == 1 && rx_result == N_OK);
	PASS("disabled content checking preserves default length-only behavior");
#ifdef SUPPORT_CAN_FD
	c.padding.rx_padding_content = TP_RX_PADDING_CONTENT_CHECK;
	c.address.physical_tx_id.is_fd = c.address.physical_rx_id.is_fd = c.address.functional_tx_id.is_fd = 1;
	c.flow_control.tx_dlc = 15; setup(c);
	indicate_with_padding(0, 8, 0x42, 9, 0xa4, 10);
	assert(!rx_count);
	indicate_with_padding(0, 8, 0x42, 9, 0xa5, 10);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 8);
	PASS("CAN FD escape SF checks rounded-DLC padding");
	setup(c); indicate(0x10, 82, 0, 15); confirm(0);
	indicate_with_padding(0x21, 1, 2, 12, 0xa4, 21);
	assert(!rx_count && physical.rx_context.rx_offset == 62);
	indicate_with_padding(0x21, 1, 2, 12, 0xa5, 21);
	assert(rx_count == 1 && rx_result == N_OK && rx_size == 82);
	PASS("CAN FD final CF checks all rounded-DLC padding bytes");
#endif
}
/*
*********************************************************************************************************
*                                        test_timing_profile
* Description: Check timing-budget warnings for known peer timeout settings.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_timing_profile(void)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	uint32_t warnings = 0xffffffffu; // Timing budget warning bitmask returned by validation.
	can_iso_tp_init_defaults(&c);
	assert(c.address.channel_mode == TP_CHANNEL_PHYSICAL_ONLY);
	assert(c.timing.n_as_ms == 1000 && c.timing.n_ar_ms == 1000);
	assert(can_iso_tp_check_timing_budget(&c, 1000, 1000, &warnings) == TP_STATUS_OK &&
		warnings == (TP_TIMING_WARNING_CS_AS | TP_TIMING_WARNING_BR_AR));
	c.timing.n_as_ms = c.timing.n_ar_ms = 500;
	assert(can_iso_tp_check_timing_budget(&c, 1000, 1000, &warnings) == TP_STATUS_OK && !warnings);
	PASS("standard nominal A timers, explicit shorter local profile passes conservative budget");
	c.timing.n_as_ms = 700; c.timing.n_cs_ms = 200; c.timing.n_ar_ms = 800; c.timing.n_br_ms = 100;
	assert(can_iso_tp_check_timing_budget(&c, 1000, 1000, &warnings) == TP_STATUS_OK &&
		warnings == (TP_TIMING_WARNING_CS_AS | TP_TIMING_WARNING_BR_AR));
	c.timing.n_as_ms--; c.timing.n_ar_ms--;
	assert(can_iso_tp_check_timing_budget(&c, 1000, 1000, &warnings) == TP_STATUS_OK && !warnings);
	PASS("strict 90 percent peer budget boundary without rounding");
	c.timing.n_as_ms = c.timing.n_ar_ms = c.timing.n_cs_ms = c.timing.n_br_ms = UINT16_MAX;
	assert(can_iso_tp_check_timing_budget(&c, UINT32_MAX, UINT32_MAX, &warnings) == TP_STATUS_OK && !warnings);
	assert(can_iso_tp_check_timing_budget(&c, 0, 1, &warnings) == TP_STATUS_OK &&
		warnings == TP_TIMING_WARNING_CS_AS);
	assert(can_iso_tp_check_timing_budget(&c, 1, 0, &warnings) == TP_STATUS_OK &&
		warnings == TP_TIMING_WARNING_BR_AR);
	PASS("peer budget checks handle unknown peers and maximum integer values");
	assert(can_iso_tp_check_timing_budget(NULL, 1000, 1000, &warnings) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_check_timing_budget(&c, 1000, 1000, NULL) == TP_STATUS_INVALID_PARAM);
	c.address.channel_mode = (tp_channel_mode_t)255;
	assert(can_iso_tp_check_timing_budget(&c, 1000, 1000, &warnings) == TP_STATUS_INVALID_PARAM);
	c.address.channel_mode = TP_CHANNEL_FUNCTIONAL_ONLY;
	c.timing.n_as_ms = c.timing.n_ar_ms = c.timing.n_cs_ms = c.timing.n_br_ms = 0;
	assert(can_iso_tp_check_timing_budget(&c, 1, 1, &warnings) == TP_STATUS_OK && !warnings);
	PASS("optional budget validation rejects illegal modes and skips physical checks on functional-only lane");
	c = config(); cleanup();
	{
		struct can_iso_tp_manager_init_t m = manager_config(); // Manager initialization settings.
		assert(can_iso_tp_manager_create(&manager, &m) == TP_STATUS_OK);
		c.padding.rx_padding_content = (tp_rx_padding_content_t)2;
		assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
		c.padding.rx_padding_content = (tp_rx_padding_content_t)-1;
		assert(can_iso_tp_manager_add_channel(&manager, 0, &link, &physical, &c) == TP_STATUS_INVALID_PARAM);
	}
	PASS("out-of-range RX padding-content policies rejected");
}
/*
*********************************************************************************************************
*                                        test_v7_early_wait_chain
* Description: Check chained early WAIT handling before data-frame confirmation.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v7_early_wait_chain(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct can_iso_tp_timing_stats_t stats; // Transport timing statistics for the selected channel.
	c.timing.n_as_ms = 100; c.timing.n_bs_ms = 3;
	setup(c); request(TP_PHYSICAL, 20);
	now_us += 1000; fc(1, 0, 0);
	now_us += 3000; fc(0, 0, 0); confirm(0);
	assert(sends == 2 && !confirm_count[0]);
	PASS("early WAIT then CTS exactly at N_Bs deadline");
	setup(c); request(TP_PHYSICAL, 20);
	now_us += 1000; fc(1, 0, 0);
	now_us += 3001; fc(0, 0, 0); confirm(0);
	assert(sends == 1 && confirm_count[0] == 1 && tx_result[0] == N_TIMEOUT_BS);
	PASS("early WAIT then late CTS cannot hide N_Bs timeout");
	setup(c); request(TP_PHYSICAL, 20);
	now_us += 1000; fc(1, 0, 0);
	now_us += 3001; fc(1, 0, 0);
	now_us++; fc(0, 0, 0); confirm(0);
	assert(sends == 1 && confirm_count[0] == 1 && tx_result[0] == N_TIMEOUT_BS);
	PASS("early WAIT then late WAIT keeps sticky timeout through later CTS");
	setup(c); request(TP_PHYSICAL, 20);
	now_us += 1000; fc(1, 0, 0);
	now_us += 3000; fc(1, 0, 0);
	now_us += 3000; fc(0, 0, 0); confirm(0);
	assert(sends == 2 && !confirm_count[0]);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
		stats.timer[TP_TIMER_BS].samples == 3 && stats.timer[TP_TIMER_BS].max_us == 3000);
	PASS("valid compressed WAIT chain extends original deadline and retains timing statistics");
	setup(c); request(TP_PHYSICAL, 27); confirm(0);
	fc(0, 1, 0); assert(sends == 2);
	now_us += 1000; fc(1, 0, 0);
	now_us += 3001; fc(0, 0, 0); confirm(0);
	assert(sends == 2 && tx_result[0] == N_TIMEOUT_BS);
	PASS("early WAIT timeout at non-final block boundary");
	setup(c); request(TP_PHYSICAL, 20);
	now_us += 1000; fc(1, 0, 0);
	now_us += 3001; fc(0, 0, 0); confirm(1);
	assert(sends == 1 && tx_result[0] == N_ERROR);
	PASS("failed preceding frame confirmation takes precedence over provisional FC chain");
}

/*
*********************************************************************************************************
*                                        test_v7_submit_timers
* Description: Check separate pre-acceptance and DL confirmation time budgets.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v7_submit_timers(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct can_iso_tp_timing_stats_t stats; // Transport timing statistics for the selected channel.
	uint64_t due; // Absolute time at which the current action is due.
	c.timing.submit_timeout_ms = 10;
	setup(c); manager.config.scheduler.retry_interval_us = 20000; reject = 1;
	request(TP_PHYSICAL, 2);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &due) == TP_STATUS_OK && due == now_us + 10000);
	reject = 0; poll(10000);
	assert(sends == 1 && !confirm_count[0]);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &due) == TP_STATUS_OK && due == now_us + 10001);
	now_us += 10000; confirm(0);
	assert(tx_result[0] == N_OK);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
		stats.timer[TP_TIMER_PHYSICAL_SUBMIT].last_us == 10000 && stats.timer[TP_TIMER_AS].last_us == 10000);
	PASS("exact final retry then independent full N_As budget and separate statistics");
	setup(c); manager.config.scheduler.retry_interval_us = 20000; reject = 1; request(TP_PHYSICAL, 2);
	poll(10000);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &due) == TP_STATUS_OK && due == now_us + 1);
	poll(1); assert(tx_result[0] == N_TIMEOUT_A && last_detail == TP_DETAIL_SUBMIT_TIMEOUT);
	PASS("BUSY at exact deadline schedules expiry without zero-time spin");
	setup(c); reject = 1; request(TP_PHYSICAL, 2); reject = 0; poll(9000);
	now_us += 10001; confirm(0);
	assert(tx_result[0] == N_TIMEOUT_A && last_detail != TP_DETAIL_SUBMIT_TIMEOUT);
	PASS("accepted physical N_As expires independently of local submit budget");
	c.timing.n_br_ms = 20; setup(c); manager.config.scheduler.retry_interval_us = 20000; reject = 1; ff(20);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &due) == TP_STATUS_OK && due == now_us + 10000);
	reject = 0; poll(10000); now_us += 10000; confirm(0);
	cf(1); cf(2); assert(rx_result == N_OK);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
		stats.timer[TP_TIMER_FC_SUBMIT].last_us == 10000 && stats.timer[TP_TIMER_AR].last_us == 10000);
	PASS("FC exact retry, N_Ar separate from submit and N_Br");
	c = config(); c.timing.functional_n_as_ms = 3; c.timing.submit_timeout_ms = 10;
	setup(c); manager.config.scheduler.retry_interval_us = 20000; reject = 1; request(TP_FUNCTIONAL, 2);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &due) == TP_STATUS_OK && due == now_us + 10000);
	reject = 0; poll(10000); now_us += 3000; confirm(0);
	assert(tx_result[1] == N_OK);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
		stats.timer[TP_TIMER_FUNCTIONAL_SUBMIT].last_us == 10000 && stats.timer[TP_TIMER_FUNCTIONAL_AS].last_us == 3000);
	PASS("functional SF has independent submit and confirmation limits");
	c = config(); setup(c); manager.config.scheduler.retry_interval_us = 20000;
	request(TP_PHYSICAL, 20); confirm(0); reject = 1; fc(0, 0, 0);
	assert(can_iso_tp_manager_get_next_deadline_us(&manager, &due) == TP_STATUS_OK && due == now_us + 2000);
	reject = 0; poll(2000); assert(sends == 2);
	PASS("CF last retry uses earlier N_Cs deadline");
	c = config(); c.timing.submit_timeout_ms = 20; setup(c);
	driver_delay = 10001; request(TP_PHYSICAL, 2);
	assert(!sends && tx_result[0] == N_TIMEOUT_A && last_detail != TP_DETAIL_SUBMIT_TIMEOUT);
	PASS("actual DL submission cannot exceed shorter accepted-request A deadline");
}

/*
*********************************************************************************************************
*                                        test_v7_timestamps
* Description: Check transport timestamp validation and timing samples.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v7_timestamps(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
	struct can_iso_tp_timing_stats_t stats; // Transport timing statistics for the selected channel.
	struct tp_diagnostics_t diagnostics; // Manager diagnostic counters.
	uint64_t t; // Timestamp, token or test iteration value.
	setup(c); request(TP_PHYSICAL, 2); t = now_us;
	now_us += 11000;
	assert(can_iso_tp_manager_L_Data_confirm_at(&manager, &last, 0, token, t + 10000) == TP_STATUS_OK);
	assert(tx_result[0] == N_OK);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK && stats.timer[TP_TIMER_AS].last_us == 10000);
	PASS("true DL confirmation timestamp accepted at deadline despite later callback arrival");
	setup(c); request(TP_PHYSICAL, 2); t = now_us; now_us += 11000;
	assert(can_iso_tp_L_Data_confirm_at(&link, &last, 0, token, t + 10001) == TP_STATUS_OK);
	assert(tx_result[0] == N_TIMEOUT_A);
	PASS("actual late confirmation still expires with timestamp API");
	setup(c); request(TP_PHYSICAL, 2); t = now_us; poll(10001);
	assert(can_iso_tp_L_Data_confirm_at(&link, &last, 0, token, t + 9999) == TP_STATUS_OK);
	assert(confirm_count[0] == 1 && tx_result[0] == N_TIMEOUT_A);
	PASS("historical timestamp does not resurrect completed timeout");
	setup(c); msg.id = c.address.physical_rx_id; msg.dlc = 8; msg.data[0] = 1;
	assert(can_iso_tp_manager_L_Data_indication_at(&manager, &msg, now_us + 1) == TP_STATUS_INVALID_TIMESTAMP);
	t = now_us; now_us += 1000;
	assert(can_iso_tp_manager_L_Data_indication_at(&manager, &msg, t) == TP_STATUS_OK);
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t - 1) == TP_STATUS_INVALID_TIMESTAMP);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &diagnostics) == TP_STATUS_OK &&
		diagnostics.invalid_timestamps == 2 && diagnostics.dl_events_rejected == 2 && diagnostics.rx_results[N_OK] == 1 && diagnostics.event_queue_peak == 1);
	PASS("future and decreasing RX timestamps rejected without mutating accepted reception");
	setup(c); request(TP_PHYSICAL, 20); t = now_us; msg.data[0] = 0x30;
	now_us += 1000;
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t + 1000) == TP_STATUS_OK);
	now_us += 1000;
	assert(can_iso_tp_L_Data_confirm_at(&link, &last, 0, token, t + 500) == TP_STATUS_OK);
	assert(sends == 2);
	assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
		stats.timer[TP_TIMER_AS].last_us == 500 && stats.timer[TP_TIMER_BS].last_us == 500);
	PASS("early CTS uses actual earlier FF confirmation timestamp and real N_Bs sample");
	setup(c); request(TP_PHYSICAL, 20); t = now_us; now_us += 1000; confirm(0);
	now_us += 100; msg.data[0] = 0x30;
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t + 500) == TP_STATUS_OK && sends == 2);
	PASS("timestamped CTS may precede a software FF confirmation event");
	setup(c); ff(20); t = now_us; now_us += 1000; confirm(0);
	now_us += 100; msg.data[0] = 0x21;
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t + 500) == TP_STATUS_OK && !rx_count);
	msg.data[0] = 0x22; now_us += 100;
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t + 600) == TP_STATUS_OK && rx_result == N_OK);
	PASS("timestamped first CF may precede a software CTS confirmation event");
	c.timing.n_as_ms = 100; c.timing.n_bs_ms = 3;
	setup(c); request(TP_PHYSICAL, 20); t = now_us; msg.data[0] = 0x31;
	now_us += 5000; assert(can_iso_tp_L_Data_indication_at(&link, &msg, now_us) == TP_STATUS_OK);
	msg.data[0] = 0x30; now_us += 1000; assert(can_iso_tp_L_Data_indication_at(&link, &msg, now_us) == TP_STATUS_OK);
	assert(can_iso_tp_L_Data_confirm_at(&link, &last, 0, token, t + 1000) == TP_STATUS_OK);
	assert(sends == 1 && tx_result[0] == N_TIMEOUT_BS);
	PASS("actual FF confirmation detects late first WAIT even when compressed final CTS is timely");
	c.timing.n_cr_ms = 5; setup(c); ff(20); t = now_us; now_us += 1000;
	assert(can_iso_tp_L_Data_confirm_at(&link, &last, 0, token, t + 500) == TP_STATUS_OK);
	msg.data[0] = 0x21; now_us = t + 6000;
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t + 5500) == TP_STATUS_OK && !rx_count);
	msg.data[0] = 0x22; now_us = t + 11000;
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t + 10500) == TP_STATUS_OK && rx_result == N_OK);
	PASS("timestamped CFs preserve exact N_Cr gap despite callback jitter");
	setup(c); ff(20); t = now_us; now_us += 1000;
	assert(can_iso_tp_L_Data_confirm_at(&link, &last, 0, token, t + 500) == TP_STATUS_OK);
	msg.data[0] = 0x21; now_us = t + 6000;
	assert(can_iso_tp_L_Data_indication_at(&link, &msg, t + 5501) == TP_STATUS_OK && rx_result == N_TIMEOUT_CR);
	PASS("timestamped CF beyond exact N_Cr deadline is rejected");
	c = config(); setup(c); request(TP_PHYSICAL, 27); confirm(0); fc(0, 0, 0xf1); t = now_us;
	now_us += 1000;
	assert(can_iso_tp_L_Data_confirm_at(&link, &last, 0, token, t + 100) == TP_STATUS_OK);
	assert(sends == 3);
	PASS("actual CF confirmation time avoids unnecessary extra STmin delay");
	setup(config()); reject = 1; request(TP_PHYSICAL, 2); reject = 0; poll(1000); confirm(0);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &diagnostics) == TP_STATUS_OK &&
		diagnostics.dl_busy == 1 && diagnostics.dl_accepted == 1 && diagnostics.tx_results[N_OK] == 1);
	PASS("diagnostics report accepted requests, BUSY retries, final results and queue peak");
	setup(config()); reject = 1; request(TP_PHYSICAL, 2); poll(10001);
	indicate(0x00, 0, 0, 8);
	msg.id = link.config.address.physical_tx_id; msg.data[0] = 2;
	assert(can_iso_tp_L_Data_confirm(&link, &msg, 0, 123) == TP_STATUS_OK);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &diagnostics) == TP_STATUS_OK &&
		diagnostics.error_details[TP_DETAIL_SUBMIT_TIMEOUT] == 1 &&
		diagnostics.ignored_pdus == 1 && diagnostics.unmatched_confirmations == 1);
	PASS("diagnostics classify local submit timeout, malformed PDU and stale confirmation");
	c = config(); c.timing.n_cs_ms = 126;
	{ uint32_t warnings; // Timing budget warning bitmask returned by validation.
		assert(can_iso_tp_check_timing_budget(&c, 0, 0, &warnings) == TP_STATUS_OK &&
			warnings == TP_TIMING_WARNING_CS_STMIN);
		c.timing.n_cs_ms = 127;
		assert(can_iso_tp_check_timing_budget(&c, 0, 0, &warnings) == TP_STATUS_OK && !warnings);
	}
	PASS("configuration warns when N_Cs cannot accommodate maximum STmin");
}
static unsigned wakes; // Number of worker wake callbacks recorded.
/*
*********************************************************************************************************
*                                        wake_worker
* Description: Record the simulated wake signal issued by process-only dispatch.
* Parameters : context : [I] Opaque application or thread context.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL wake_worker(void* context)
{
	(void)context;
	wakes++;
}

/*
*********************************************************************************************************
*                                        test_v8_diagnostics
* Description: Check diagnostic counter classification and coherent snapshots.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v8_diagnostics(void)
{
	struct can_iso_tp_init_t c = config(); // Channel initialization settings.
	struct tp_diagnostics_t diagnostics; // Manager diagnostic counters.
	c.rx_buffer_capacity = 8;
	setup(c); ff(20);
	assert(sends == 1 && last.data[0] == 0x32 && last_detail == TP_DETAIL_RX_BUFFER_OVERFLOW && detail_count == 1);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &diagnostics) == TP_STATUS_OK &&
		diagnostics.rx_buffer_overflows == 1 && diagnostics.error_details[TP_DETAIL_RX_BUFFER_OVERFLOW] == 1);
	confirm(0);
	assert(rx_count == 0 && detail_count == 1 && physical.rx_context.state == TP_RX_IDLE);
	PASS("V8 local overflow is notified before successful FC, no fabricated reception result");
	setup(c); ff(20); confirm(1);
	assert(detail_count == 2 && last_detail == TP_DETAIL_FC_FAILED && rx_count == 1 && rx_result == N_ERROR);
	PASS("V8 local overflow and failed FC have independent diagnostic details");
	c = config(); c.padding.rx_padding_content = TP_RX_PADDING_CONTENT_CHECK; setup(c);
	indicate(0xf0, 0, 0, 8); indicate(0x00, 0, 0, 8); indicate(0x10, 7, 0, 8);
	indicate(0x01, 1, 0xff, 8); //SF padding
	request(TP_PHYSICAL, 20); confirm(0); indicate(0x30, 0, 0, 2);
	fc(3, 0, 0); assert(tx_result[0] == N_INVALID_FS);
	ff(20); confirm(0); indicate(0x21, 1, 2, 3); cf(2); assert(rx_result == N_WRONG_SN);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &diagnostics) == TP_STATUS_OK);
	assert(diagnostics.invalid_pci == 1 && diagnostics.invalid_sf_dl == 1 && diagnostics.invalid_ff_dl == 1 &&
		diagnostics.invalid_padding == 1 && diagnostics.invalid_fc_length == 1 && diagnostics.invalid_flow_status == 1 &&
		diagnostics.invalid_cf_length == 1 && diagnostics.wrong_sequence_number == 1 && diagnostics.ignored_pdus == 6);
	PASS("V8 each malformed PCI, SF, FF, CF, FC, padding, SN and FS gets its own counter");
	c = config(); c.timing.n_cs_ms = 200; setup(c); request(TP_PHYSICAL, 20); confirm(0);
	fc(0, 1, 0x80); confirm(0); fc(0, 0, 0); poll(126999); assert(sends == 2); poll(1);
	confirm(0); assert(tx_result[0] == N_OK);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &diagnostics) == TP_STATUS_OK &&
		diagnostics.reserved_stmin_received == 1);
	PASS("V8 reserved STmin observation preserves 127 ms throughout the transfer");
#ifdef SUPPORT_CAN_FD
	c = config(); c.address.physical_tx_id.is_fd = c.address.physical_rx_id.is_fd = 1; c.flow_control.tx_dlc = 15;
	setup(c); request(TP_FUNCTIONAL, 7); assert(last.dlc == 8 && !last.id.is_fd); confirm(0);
	assert(can_iso_tp_N_USData_request(&link, TP_FUNCTIONAL, tx_buffer, 8) == TP_STATUS_INVALID_PARAM);
	request(TP_PHYSICAL, 62); assert(last.dlc == 15 && last.id.is_fd); confirm(0);
	PASS("V8 mixed FD physical/Classic functional IDs use actual frame format");
#endif
}

/*
*********************************************************************************************************
*                                        test_v8_worker_dispatch
* Description: Check process-only dispatch, worker wakeups and owner behavior.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v8_worker_dispatch(void)
{
	struct can_iso_tp_manager_init_t m = manager_config(); // Manager initialization settings.
	struct tp_diagnostics_t diagnostics; // Manager diagnostic counters.
	tp_manager_state_t state; // Manager lifecycle state under inspection.
	uint64_t deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
	unsigned i; // Iteration index for the current loop.
	m.scheduler.dispatch_mode = TP_DISPATCH_PROCESS_ONLY;
	m.wake_worker = wake_worker;
	wakes = 0; setup_with_manager(config(), m); request(TP_PHYSICAL, 2);
	assert(!sends && wakes == 1 && can_iso_tp_manager_get_next_deadline_us(&manager, &deadline_us) == TP_STATUS_OK && deadline_us == 0);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_BUSY);
	poll(0); assert(sends == 1 && !confirm_count[0]); confirm(0); assert(!confirm_count[0]); poll(0);
	assert(confirm_count[0] == 1 && tx_result[0] == N_OK);
	PASS("V8 process-only dispatch producers enqueue and only process runs callbacks");
	setup_with_manager(config(), m); request(TP_PHYSICAL, 2);
	for (i = 1; i < ISO_TP_MAX_EVENTS; i++)
		indicate(0x01, 0x42, 0, 8);
	assert(can_iso_tp_N_USData_request(&link, TP_FUNCTIONAL, tx_buffer, 2) == TP_STATUS_QUEUE_FULL);
	poll(0); assert(sends == 1 && rx_count == ISO_TP_MAX_EVENTS - 1u);
	confirm(0); poll(0); assert(tx_result[0] == N_OK);
	PASS("V8 process-only worker drains full FIFO without needing a poll slot");
	setup_with_manager(config(), m); request(TP_PHYSICAL, 2);
	for (i = 1; i < ISO_TP_MAX_EVENTS; i++)
		indicate(0x01, 0x42, 0, 8);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK);
	assert(can_iso_tp_manager_get_state(&manager, &state) == TP_STATUS_OK && state == TP_MANAGER_STOP_REQUESTED);
	assert(can_iso_tp_N_USData_request(&link, TP_FUNCTIONAL, tx_buffer, 2) == TP_STATUS_STOPPED);
	poll(0); assert(!sends && !rx_count && confirm_count[0] == 1 && tx_result[0] == N_CANCELLED);
	assert(can_iso_tp_manager_get_state(&manager, &state) == TP_STATUS_OK && state == TP_MANAGER_STOPPED);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK &&
		can_iso_tp_manager_process(&manager) == TP_STATUS_STOPPED);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &diagnostics) == TP_STATUS_OK &&
		diagnostics.stop_requests == 1 && diagnostics.discarded_events == ISO_TP_MAX_EVENTS);
	PASS("V8 stop bypasses full FIFO, cancels accepted reservation once and refuses new work");
	setup_with_manager(config(), m); request(TP_PHYSICAL, 20); poll(0); ff(20); poll(0);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK); poll(0);
	assert(tx_result[0] == N_CANCELLED && rx_result == N_CANCELLED && confirm_count[0] == 1 && rx_count == 1);
	assert(can_iso_tp_L_Data_confirm(&link, &last, 0, token) == TP_STATUS_OK);
	PASS("V8 simultaneous active TX and RX cancel, late DL events cannot resurrect state");
	setup_with_manager(config(), m); request(TP_PHYSICAL, 2);
	for (i = 1; i < ISO_TP_MAX_EVENTS; i++)
		indicate(0x01, 0x42, 0, 8);
	{ struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
		msg.id = link.config.address.physical_rx_id; msg.dlc = 8; msg.data[0] = 1;
		assert(can_iso_tp_L_Data_indication(&link, &msg) == TP_STATUS_QUEUE_FULL);
	}
	poll(0); assert(!sends && tx_result[0] == N_ERROR);
	indicate(0x01, 0x42, 0, 8); poll(0); assert(rx_count == 1);
	PASS("V8 deferred critical FIFO loss fails closed then recovers");
	setup(config()); request(TP_PHYSICAL, 2);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK && tx_result[0] == N_CANCELLED);
	assert(can_iso_tp_manager_get_state(&manager, &state) == TP_STATUS_OK && state == TP_MANAGER_STOPPED);
	PASS("V8 inline stop cancels without another poll");
}

/*
*********************************************************************************************************
*                                        test_v9_shutdown
* Description: Check immediate and draining shutdown and refusal of new work.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v9_shutdown(void)
{
	struct tp_can_frame_t frames[3]; // Recorded frames or number of frames under consideration.
	uint64_t tokens /* Recorded tokens for outstanding or previously submitted frames. */[3], deadline /* Absolute test deadline in microseconds. */;
	struct tp_diagnostics_t d; // Diagnostic snapshot or live diagnostic counters.
	struct can_iso_tp_manager_init_t m = manager_config(); // Manager initialization settings.
	tp_manager_state_t state; // Manager lifecycle state under inspection.
	unsigned i; // Iteration index for the current loop.

	setup(config());
	request(TP_PHYSICAL, 20); frames[0] = last; tokens[0] = token;
	request(TP_FUNCTIONAL, 2); frames[1] = last; tokens[1] = token;
	ff(20); frames[2] = last; tokens[2] = token;
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK);
	assert(manager.state == TP_MANAGER_STOPPED && confirm_count[0] == 1 && confirm_count[1] == 1 && rx_count == 1);
	assert(tx_result[0] == N_CANCELLED && tx_result[1] == N_CANCELLED && rx_result == N_CANCELLED);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_BUSY);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.dl_pending_confirmations == 3 && d.dl_cancelled_confirmations == 3);
	frames[0].data[0] ^= 1u;
	assert(can_iso_tp_L_Data_confirm(&link, &frames[0], 0, tokens[0]) == TP_STATUS_STOPPED);
	frames[0].data[0] ^= 1u;
	assert(can_iso_tp_L_Data_confirm_at(&link, &frames[0], 0, tokens[0], now_us + 1) == TP_STATUS_INVALID_TIMESTAMP);
	for (i = 0; i < 3; i++)
	{
		assert(can_iso_tp_L_Data_confirm(&link, &frames[i], 0, tokens[i]) == TP_STATUS_OK);
		assert(can_iso_tp_L_Data_confirm(&link, &frames[i], 0, tokens[i]) == TP_STATUS_STOPPED);
	}
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.dl_pending_confirmations == 0 && d.dl_late_confirmations == 3);
	assert(confirm_count[0] == 1 && confirm_count[1] == 1 && rx_count == 1);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	PASS("V9 immediate stop tracks all three lanes, rejects invalid/duplicate confirms, permits safe destroy");

	for (i = 0; i < 2; i++)
	{
		m.scheduler.dispatch_mode = i ? TP_DISPATCH_PROCESS_ONLY : TP_DISPATCH_INLINE;
		setup_with_manager(config(), m);
		request(TP_PHYSICAL, 2); if (i) poll(0);
		assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_DRAIN, 0) == TP_STATUS_INVALID_PARAM);
		assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_DRAIN, 5) == TP_STATUS_OK);
		if (i) poll(0);
		assert(can_iso_tp_manager_get_state(&manager, &state) == TP_STATUS_OK && state == TP_MANAGER_STOP_DRAINING);
		assert(can_iso_tp_manager_get_next_deadline_us(&manager, &deadline) == TP_STATUS_OK && deadline == now_us + 5000);
		assert(can_iso_tp_manager_dl_quiesced(&manager) == TP_STATUS_BUSY);
		assert(can_iso_tp_N_USData_request(&link, TP_FUNCTIONAL, tx_buffer, 2) == TP_STATUS_STOPPED);
		now_us += 4999; confirm(0); if (i) poll(0);
		assert(manager.state == TP_MANAGER_STOPPED && confirm_count[0] == 1 && tx_result[0] == N_CANCELLED);
		assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.stop_timeouts == 0 && d.dl_pending_confirmations == 0);
		assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	}
	PASS("V9 inline and process-only drain accept late confirmation and stop before budget");

	setup(config()); request(TP_PHYSICAL, 2);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_DRAIN, 5) == TP_STATUS_OK);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_DRAIN, 50) == TP_STATUS_OK);
	poll(5000);
	assert(manager.state == TP_MANAGER_STOPPED && can_iso_tp_manager_destroy(&manager) == TP_STATUS_BUSY);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.stop_timeouts == 1 && d.dl_pending_confirmations == 1);
	assert(can_iso_tp_manager_dl_quiesced(&manager) == TP_STATUS_OK);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.dl_abandoned_confirmations == 1 && d.dl_pending_confirmations == 0);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	PASS("V9 drain timeout is not extended by repeated request; quiescence releases missing token");

	setup(config()); request(TP_PHYSICAL, 2);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_DRAIN, 5) == TP_STATUS_OK);
	now_us += 5001; confirm(0);
	assert(manager.state == TP_MANAGER_STOPPED && can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK &&
		d.stop_timeouts == 1 && !d.dl_pending_confirmations);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	PASS("V9 confirmation after deadline records drain timeout even without intervening poll");

	setup(config()); request(TP_PHYSICAL, 2);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_DRAIN, 50) == TP_STATUS_OK);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK && manager.state == TP_MANAGER_STOPPED);
	now_us--; confirm(0);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.clock_faults == 1 && !d.stop_timeouts && !d.dl_pending_confirmations);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	PASS("V9 immediate escalation and stopped clock regression do not deadlock destruction");
}

/*
*********************************************************************************************************
*                                        stop_driver
* Description: Attempt to stop the manager from the driver callback to exercise shutdown reentrancy.
* Parameters : l : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              t : [I] Token identifying the simulated submission.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL stop_driver(can_iso_tp_link_t* l, const struct tp_can_frame_t* msg, uint64_t t, uint64_t deadline_us)
{
	tp_dl_result_t result = driver(l, msg, t, deadline_us); // Driver frame submission result.
	struct tp_diagnostics_t d; // Diagnostic snapshot or live diagnostic counters.
	struct can_iso_tp_timing_stats_t ts; // Timestamp used in the test or POSIX time structure.
	assert(result == TP_DL_OK);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK);
	assert(can_iso_tp_get_timing_stats(l, &ts) == TP_STATUS_OK);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_DRAIN, 5) == TP_STATUS_OK);
	assert(can_iso_tp_L_Data_confirm(l, msg, 0, t) == TP_STATUS_OK);
	return result;
}

/*
*********************************************************************************************************
*                                        test_v9_tracking
* Description: Check pending DL registry obligations, late confirmations and token retirement.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v9_tracking(void)
{
	struct tp_diagnostics_t d; // Diagnostic snapshot or live diagnostic counters.
	struct can_iso_tp_manager_init_t m = manager_config(); // Manager initialization settings.
	struct tp_can_frame_t first = {0}; // First frame, token or test value in a sequence.
	uint64_t first_token = 0; // Token of the first accepted frame.
	unsigned i; // Iteration index for the current loop.
	m.L_Data_request = stop_driver;
	setup_with_manager(config(), m); request(TP_PHYSICAL, 2);
	assert(manager.state == TP_MANAGER_STOPPED && confirm_count[0] == 1 && tx_result[0] == N_CANCELLED);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && !d.dl_pending_confirmations && d.dl_confirmations_received == 1);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_OK);
	PASS("V9 synchronous confirmation and stop inside DL callback; snapshots readable during owner activity");

	setup(config());
	for (i = 0; i < ISO_TP_MAX_PENDING_DL; i++)
	{
		request(TP_PHYSICAL, 2);
		if (!i) { first = last; first_token = token; }
		assert(can_iso_tp_abort_tx(&link, TP_PHYSICAL) == TP_STATUS_OK);
	}
	assert(sends == ISO_TP_MAX_PENDING_DL && confirm_count[0] == ISO_TP_MAX_PENDING_DL);
	request(TP_PHYSICAL, 2);
	assert(sends == ISO_TP_MAX_PENDING_DL);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.dl_pending_confirmations == ISO_TP_MAX_PENDING_DL && d.dl_tracking_full);
	assert(can_iso_tp_L_Data_confirm(&link, &first, 0, first_token) == TP_STATUS_OK);
	poll(1000);
	assert(sends == ISO_TP_MAX_PENDING_DL + 1u && token != first_token);
	confirm(0);
	assert(confirm_count[0] == ISO_TP_MAX_PENDING_DL + 1u && tx_result[0] == N_OK);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK);
	assert(can_iso_tp_manager_destroy(&manager) == TP_STATUS_BUSY);
	assert(can_iso_tp_manager_dl_quiesced(&manager) == TP_STATUS_OK);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.dl_abandoned_confirmations == ISO_TP_MAX_PENDING_DL - 1u);
	PASS("V9 pending registry capacity, no token reuse, backpressure and recovery");

	m = manager_config(); m.scheduler.dispatch_mode = TP_DISPATCH_PROCESS_ONLY;
	setup_with_manager(config(), m); request(TP_PHYSICAL, 2); poll(0);
	for (i = 0; i < ISO_TP_MAX_EVENTS; i++)
		indicate(1, 0x42, 0, 8);
	assert(can_iso_tp_L_Data_confirm(&link, &last, 0, token) == TP_STATUS_QUEUE_FULL);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && !d.dl_pending_confirmations && d.dl_confirmations_received == 1);
	poll(0); assert(confirm_count[0] == 1 && tx_result[0] == N_ERROR);
	PASS("V9 physical confirmation retires token even with critical FIFO overflow");
}

/*
*********************************************************************************************************
*                                        test_v9_fc
* Description: Check receiver flow-control corner cases and timing.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_v9_fc(void)
{
	struct tp_diagnostics_t d; // Diagnostic snapshot or live diagnostic counters.
	setup(config()); fc(0, 0, 0); cf(1);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.unexpected_fc == 1 && d.unexpected_cf == 1);
	PASS("V9 unexpected FC and CF separately counted");
	{
		struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
		struct can_iso_tp_timing_stats_t stats; // Transport timing statistics for the selected channel.
		setup(config()); poll(1000); request(TP_PHYSICAL, 20);
		msg.id = link.config.address.physical_rx_id; msg.dlc = 8; msg.data[0] = 0x30;
		assert(can_iso_tp_L_Data_indication_at(&link, &msg, now_us - 1) == TP_STATUS_OK);
		assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.stale_fc == 1);
		now_us += 1000; fc(0, 0, 0); now_us += 1000; confirm(0);
		assert(can_iso_tp_get_timing_stats(&link, &stats) == TP_STATUS_OK &&
			stats.timer[TP_TIMER_BS].last_us == 0 && stats.timer[TP_TIMER_BS].timestamp_overlap_samples == 1);
		PASS("V9 stale FC counter and distinct overlapping timestamp zero sample");
	}
#ifdef SUPPORT_CAN_FD
	{
		struct can_iso_tp_init_t c = config(); // Channel initialization settings.
		unsigned dlc; // CAN data length code.
		c.address.physical_tx_id.is_fd = c.address.physical_rx_id.is_fd = 1;
		c.flow_control.tx_dlc = 15;
		for (dlc = 9; dlc <= 15; dlc++)
		{
			c.padding.rx_fc_mode = TP_RX_FC_STANDARD;
			setup(c); request(TP_PHYSICAL, 100); confirm(0);
			indicate(0x30, 0, 0, (uint8_t)dlc); assert(sends == 1);
			assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.invalid_fc_length == 1);
			c.padding.rx_fc_mode = TP_RX_FC_ALLOW_FD_PADDING;
			setup(c); request(TP_PHYSICAL, 100); confirm(0);
			indicate(0x30, 0, 0, (uint8_t)dlc); assert(sends == 2); confirm(0);
			assert(tx_result[0] == N_OK && can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.extended_fc_padding_received == 1);
		}
		c.padding.rx_padding_mode = TP_RX_PADDING_REQUIRE_OPTIMIZED;
		setup(c); request(TP_PHYSICAL, 100); confirm(0); indicate(0x30, 0, 0, 15); assert(sends == 1);
		indicate(0x30, 0, 0, 3); assert(sends == 2); confirm(0); assert(tx_result[0] == N_OK);
		PASS("V9 strict and optional extended FD FC length policy for every FD DLC, optimized restriction");
		c.padding.rx_padding_mode = TP_RX_PADDING_ACCEPT_BOTH;
		c.padding.rx_padding_content = TP_RX_PADDING_CONTENT_CHECK;
		c.padding.rx_padding_byte = 0xAA;
		setup(c); request(TP_PHYSICAL, 100); confirm(0);
		indicate(0x30, 0, 0, 15); assert(sends == 1);
		{
			struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
			msg.id = c.address.physical_rx_id; msg.dlc = 15; msg.data[0] = 0x30;
			memset(msg.data + 3, 0xAA, 61);
			assert(can_iso_tp_L_Data_indication(&link, &msg) == TP_STATUS_OK);
		}
		assert(sends == 2); confirm(0); assert(tx_result[0] == N_OK);
		assert(can_iso_tp_manager_get_diagnostics(&manager, &d) == TP_STATUS_OK && d.invalid_padding == 1 && d.extended_fc_padding_received == 1);
		PASS("V9 FD FC compatibility does not bypass padding content check");
	}
#endif
}

/*
*********************************************************************************************************
*                                        main
* Description: Run the transport boundary, timing and lifecycle regression cases.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	test_deadlines();
	test_poll_order();
	test_early_frames();
	test_abort();
	test_config_and_stats();
	test_remaining_parameters();
	test_channel_modes();
	test_cf_length_policy();
	test_busy_preparation_budgets();
	test_deferred_timestamps();
	test_wft_failure_classification();
	test_padding_content();
	test_timing_profile();
	test_v7_early_wait_chain();
	test_v7_submit_timers();
	test_v7_timestamps();
	test_v8_diagnostics();
	test_v8_worker_dispatch();
	test_v9_shutdown();
	test_v9_tracking();
	test_v9_fc();
	cleanup();
	printf("%u boundary scenarios passed\n", tests);
	return 0;
}
