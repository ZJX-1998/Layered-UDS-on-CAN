/*
*********************************************************************************************************
*                                        test_pc_scale.c
* Description: Regression test: PC scale.
*********************************************************************************************************
*/
#include "test_shutdown.h"
#include "can_iso_tp_private.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Number of channels requested by the scale test.
#define SCALE_CHANNELS 32u
// Scale channel structure.
struct scale_channel_t {
	struct can_iso_tp_link_t link; // Native logical channel storage.
	struct can_iso_tp_physical_t physical; // Physical transmit and receive context associated with the channel.
	uint8_t tx /* Transmit context or transmit test buffer. */[20], rx /* Receive context or receive test buffer. */[20], functional /* Functional channel or transmission fixture. */[2];
	unsigned tx_count /* Number of recorded transmit completion callbacks. */, rx_count /* Number of receive indications recorded by the fixture. */, fn_count /* Number of functional completion events. */;
};
static struct scale_channel_t channels[SCALE_CHANNELS]; // Registered logical channel handles indexed by channel ID.
static struct can_iso_tp_manager_t manager; // Manager instance for the simulated or active CAN bus.
static unsigned count; // Number of items, channels, exports or operations under consideration.
static uint64_t now_us = 1000000; // Current monotonic or simulated clock sample in microseconds.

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
*                                        peer_frame
* Description: Construct and inject a simulated peer frame for a selected scale-test channel.
* Parameters : link : [I/O] Logical channel handle.
*              pci : [I] First data byte containing the PCI.
*              second : [I] Second data byte of the simulated frame.
*              offset : [I] Byte offset within the simulated frame.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void peer_frame(can_iso_tp_link_t* link, uint8_t pci, uint8_t second, uint8_t offset)
{
	struct tp_can_frame_t msg = {0}; // CAN frame being encoded, copied, submitted or inspected.
	unsigned i /* Iteration index for the current loop. */, id /* CAN identifier and frame format, or numeric channel identifier. */ = can_iso_tp_get_channel_id(link);
	msg.id = link->config.address.physical_rx_id; msg.dlc = 8; msg.data[0] = pci;
	if (pci == 0x10)
	{
		msg.data[1] = second;
		for (i = 2; i < 8; i++) msg.data[i] = (uint8_t)(id + i - 2u);
	}
	else if (pci == 0x30)
		msg.data[1] = second;
	else
		for (i = 1; i < 8; i++) msg.data[i] = (uint8_t)(id + offset + i - 1u);
	assert(can_iso_tp_L_Data_indication(link, &msg) == TP_STATUS_OK);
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
	assert(now_us <= deadline_us);
	assert(can_iso_tp_L_Data_confirm(link, msg, 0, token) == TP_STATUS_OK);
	if (msg->data[0] == 0x10)
		peer_frame(link, 0x30, 0, 0);
	else if (msg->data[0] == 0x30)
	{
		peer_frame(link, 0x21, 0, 6);
		peer_frame(link, 0x22, 0, 13);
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
	assert(id < count && result == N_OK);
	if (type == TP_PHYSICAL)
	{
		assert(data == channels[id].tx && size == sizeof(channels[id].tx));
		channels[id].tx_count++;
	}
	else
	{
		assert(type == TP_FUNCTIONAL && data == channels[id].functional && size == sizeof(channels[id].functional));
		channels[id].fn_count++;
	}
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
	unsigned i /* Iteration index for the current loop. */, id /* CAN identifier and frame format, or numeric channel identifier. */ = can_iso_tp_get_channel_id(link);
	assert(id < count && result == N_OK && size == sizeof(channels[id].rx));
	for (i = 0; i < size; i++) assert(data[i] == (uint8_t)(id + i));
	channels[id].rx_count++;
}
/*
*********************************************************************************************************
*                                        main
* Description: Exercise transport scaling across the compiled channel capacity.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	struct can_iso_tp_manager_init_t m = {0}; // Manager initialization settings.
	struct can_iso_tp_init_t c; // Channel initialization settings.
	struct tp_diagnostics_t stats; // Diagnostic snapshot or live diagnostic counters.
	unsigned i; // Iteration index for the current loop.
	count = ISO_TP_MAX_CHANNELS < SCALE_CHANNELS ? ISO_TP_MAX_CHANNELS : SCALE_CHANNELS;
	if (ISO_TP_MAX_EVENTS < count * 12u)
	{
		puts("SKIP PC-scale test requires at least 12 FIFO slots per active channel");
		return 0;
	}
	m.get_time_us = clock_us; m.L_Data_request = driver; m.scheduler.dispatch_mode = TP_DISPATCH_PROCESS_ONLY;
	assert(can_iso_tp_manager_create(&manager, &m) == TP_STATUS_OK);
	for (i = 0; i < count; i++)
	{
		can_iso_tp_init_defaults(&c);
		c.address.channel_mode = TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;
		c.address.physical_tx_id.id = 0x100u + i; c.address.physical_rx_id.id = 0x200u + i;
		c.address.functional_tx_id.id = 0x300u + i;
		c.rx_buffer = channels[i].rx; c.rx_buffer_capacity = sizeof(channels[i].rx);
		c.callbacks.N_USData_confirm = tx_done; c.callbacks.N_USData_indication = rx_done;
		assert(can_iso_tp_manager_add_channel(&manager, (uint16_t)i, &channels[i].link, &channels[i].physical, &c) == TP_STATUS_OK);
	}
	//All lanes reserve work before the common owner runs; FFs and functionals overlap.
	for (i = 0; i < count; i++)
	{
		assert(can_iso_tp_N_USData_request(&channels[i].link, TP_PHYSICAL, channels[i].tx, sizeof(channels[i].tx)) == TP_STATUS_OK);
		assert(can_iso_tp_N_USData_request(&channels[i].link, TP_FUNCTIONAL, channels[i].functional, sizeof(channels[i].functional)) == TP_STATUS_OK);
		peer_frame(&channels[i].link, 0x10, 20, 0);
	}
	assert(can_iso_tp_manager_process(&manager) == TP_STATUS_OK);
	for (i = 0; i < count; i++)
		assert(channels[i].tx_count == 1 && channels[i].rx_count == 1 && channels[i].fn_count == 1);
	assert(can_iso_tp_manager_get_diagnostics(&manager, &stats) == TP_STATUS_OK && stats.event_overflows == 0 &&
		stats.tx_results[N_OK] == count * 2u && stats.rx_results[N_OK] == count);
	assert(can_iso_tp_manager_request_stop(&manager, TP_STOP_IMMEDIATE, 0) == TP_STATUS_OK);
	assert(can_iso_tp_manager_process(&manager) == TP_STATUS_OK);
	assert(test_shutdown(&manager) == TP_STATUS_OK);
	printf("PASS %u active logical channels, %u successful full-duplex segmented transfers and %u functional SFs, FIFO peak=%u\n",
		count, count * 2u, count, stats.event_queue_peak);
	return 0;
}
