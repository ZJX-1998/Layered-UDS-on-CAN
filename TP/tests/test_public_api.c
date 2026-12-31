/*
*********************************************************************************************************
*                                        test_public_api.c
* Description: Regression test: Public api.
*********************************************************************************************************
*/
//Public-header-only DLL integration, storage ABI and multi-mailbox scheduler.
#include "test_shutdown.h"
#include "can_iso_tp.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Accepted frame structure.
struct accepted_frame_t {
	can_iso_tp_link_t* link; // Logical channel handle.
	struct tp_can_frame_t frame; // CAN frame used for the current operation.
	uint64_t token; // Unique token identifying a lower-layer submission.
};
static struct tp_abi_info_t abi; // Runtime ABI information used to size and align caller-owned storage.
static can_iso_tp_manager_t* manager; // Manager handle for the active CAN bus.
static can_iso_tp_link_t* links[3]; // Logical channel handles or native link array.
static void* manager_storage; // Caller-owned memory allocated for the opaque manager.
static void* link_storage[3]; // Caller-owned memory allocated for the opaque link.
static void* physical_storage[2]; // Caller-owned memory allocated for the opaque physical context.
static uint8_t rx_buffer /* Caller-owned receive reassembly buffer. */[2][128], request_data /* Application transmit data or per-channel request storage. */[] = {0x3e, 0x80};
static struct accepted_frame_t accepted[8]; // Count or collection of driver-accepted submissions.
static uint64_t now_us; // Current monotonic or simulated clock sample in microseconds.
static unsigned sends /* Number of accepted simulated outgoing frames. */, tx_done_count /* Number of final transmit callbacks. */, rx_done_count /* Number of final receive callbacks. */;
static int driver_busy; // Flag enabling simulated driver BUSY responses.
static unsigned tests; // Count of passed test cases.
// Increment the passed-case counter and print s [I], the test description.
#define PASS(s) do { tests++; puts("PASS " s); } while (0)

/*
*********************************************************************************************************
*                                        clock_us
* Description: Return the simulated monotonic clock used by the test or example.
* Parameters : user_context : [I] Opaque application context configured by the caller.
* Return     : Current simulated time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t TP_CALL clock_us(void* user_context)
{
	(void)user_context;
	return now_us;
}
/*
*********************************************************************************************************
*                                        dl_request
* Description: Simulate DL submission and exercise the public frame confirmation contract.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL dl_request(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	uint64_t token, uint64_t deadline_us)
{
	if (now_us > deadline_us)
		return TP_DL_EXPIRED;
	if (driver_busy)
		return TP_DL_BUSY;
	assert(sends < sizeof(accepted) / sizeof(accepted[0]));
	accepted[sends].link = link;
	accepted[sends].frame = *msg;
	accepted[sends].token = token;
	sends++;
	return TP_DL_OK;
}
/*
*********************************************************************************************************
*                                        done_tx
* Description: Record a final transmit confirmation in the public-API fixture.
* Parameters : link : [I] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL done_tx(can_iso_tp_link_t* link, tp_addressing_type_t addressing_type,
	const uint8_t* data, uint32_t size, tp_result_t result)
{
	(void)link; (void)addressing_type;
	assert(data == request_data && size == sizeof(request_data));
	assert(result == N_OK || result == N_CANCELLED);
	tx_done_count++;
}
/*
*********************************************************************************************************
*                                        done_rx
* Description: Record a final receive indication in the public-API fixture.
* Parameters : link : [I] Logical channel handle.
*              data : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL done_rx(can_iso_tp_link_t* link, const uint8_t* data, uint32_t size, tp_result_t result)
{
	(void)link;
	assert(data && size <= sizeof(rx_buffer[0]));
	assert(result == N_OK || result == N_CANCELLED);
	rx_done_count++;
}
/*
*********************************************************************************************************
*                                        config
* Description: Construct the channel configuration used by the test fixture.
* Parameters : index : [I] Index of the target test channel.
* Return     : Initialized channel configuration.
* Notes      : None.
*********************************************************************************************************
*/
static struct can_iso_tp_init_t config(unsigned index)
{
	struct can_iso_tp_init_t c; // Channel initialization settings.
	can_iso_tp_init_defaults(&c);
	c.callbacks.N_USData_confirm = done_tx;
	if (index == 2)
	{
		c.address.channel_mode = TP_CHANNEL_FUNCTIONAL_ONLY;
		c.address.functional_tx_id.id = 0x7df;
	}
	else
	{
		c.address.physical_tx_id.id = 0x700u + index * 2u;
		c.address.physical_rx_id.id = c.address.physical_tx_id.id + 1u;
		c.rx_buffer = rx_buffer[index];
		c.rx_buffer_capacity = sizeof(rx_buffer[0]);
		c.callbacks.N_USData_indication = done_rx;
		c.timing.n_br_ms = 4;
	}
	return c;
}
/*
*********************************************************************************************************
*                                        close_manager
* Description: Stop and destroy the public-API fixture's manager and release its allocations.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void close_manager(void)
{
	unsigned i; // Iteration index for the current loop.
	assert(can_iso_tp_manager_abort_all(manager) == TP_STATUS_OK);
	assert(test_shutdown(manager) == TP_STATUS_OK);
	for (i = 0; i < 3; i++)
	{
		free(link_storage[i]); link_storage[i] = NULL;
		if (i < 2) { free(physical_storage[i]); physical_storage[i] = NULL; }
		links[i] = NULL;
	}
	free(manager_storage); manager_storage = NULL; manager = NULL;
}
/*
*********************************************************************************************************
*                                        setup
* Description: Initialize the fixture and register the required test channels.
* Parameters : count : [I] Number of channels to initialize.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void setup(unsigned count)
{
	struct can_iso_tp_manager_init_t m = {0}; // Manager initialization settings.
	unsigned i; // Iteration index for the current loop.
	now_us = 1000000; sends = tx_done_count = rx_done_count = 0; driver_busy = 0;
	m.get_time_us = clock_us; m.L_Data_request = dl_request; m.scheduler.priority_burst_limit = 1;
	manager_storage = calloc(1, abi.manager_size);
	assert(manager_storage && (uintptr_t)manager_storage % abi.manager_alignment == 0);
	assert(can_iso_tp_manager_create_in_storage(manager_storage, abi.manager_size - 1u, &m, &manager) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_manager_create_in_storage((uint8_t*)manager_storage + 1, abi.manager_size, &m, &manager) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_manager_create_in_storage(manager_storage, abi.manager_size, &m, &manager) == TP_STATUS_OK);
	assert(can_iso_tp_manager_create_in_storage(manager_storage, abi.manager_size, &m, &manager) == TP_STATUS_BUSY);
	for (i = 0; i < count; i++)
	{
		struct can_iso_tp_init_t c = config(i); // Channel initialization settings.
		uint16_t channel_id = i == 2 ? (uint16_t)(abi.max_channels - 1u) : (uint16_t)i; // Logical channel identifier.
		link_storage[i] = calloc(1, abi.link_size);
		if (i < 2) physical_storage[i] = calloc(1, abi.physical_size);
		assert(link_storage[i] && (i == 2 || physical_storage[i]));
		assert(can_iso_tp_manager_add_channel_in_storage(manager, channel_id,
			link_storage[i], abi.link_size - 1u, i < 2 ? physical_storage[i] : NULL,
			i < 2 ? abi.physical_size : 0, &c, &links[i]) == TP_STATUS_INVALID_PARAM);
		assert(can_iso_tp_manager_add_channel_in_storage(manager, channel_id,
			link_storage[i], abi.link_size, i < 2 ? physical_storage[i] : NULL,
			i < 2 ? abi.physical_size : 0, &c, &links[i]) == TP_STATUS_OK);
		assert(can_iso_tp_get_channel_id(links[i]) == channel_id);
	}
}
/*
*********************************************************************************************************
*                                        ff
* Description: Inject a FirstFrame on the selected public-API channel.
* Parameters : index : [I] Index of the target test channel.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void ff(unsigned index)
{
	struct tp_can_frame_t frame = {0}; // CAN frame used for the current operation.
	frame.id = config(index).address.physical_rx_id; frame.dlc = 8;
	frame.data[0] = 0x10; frame.data[1] = 20;
	assert(can_iso_tp_manager_L_Data_indication_at(manager, &frame, now_us) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        functional_request
* Description: Submit a functional SingleFrame through the public-API fixture.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void functional_request(void)
{
	assert(can_iso_tp_manager_N_USData_request(manager, (uint16_t)(abi.max_channels - 1u),
		TP_FUNCTIONAL, request_data, sizeof(request_data)) == TP_STATUS_OK);
}
/*
*********************************************************************************************************
*                                        test_multi_mailbox
* Description: Check multiple outstanding DL submissions through the public API.
* Parameters : None.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void test_multi_mailbox(void)
{
	setup(3); driver_busy = 1;
	ff(0); ff(1); functional_request(); assert(!sends);
	driver_busy = 0;
	assert(can_iso_tp_manager_process(manager) == TP_STATUS_OK);
	assert(sends == 3 && accepted[0].frame.data[0] == 0x30 &&
		accepted[1].frame.id.id == 0x7df && accepted[2].frame.data[0] == 0x30);
	PASS("multi-mailbox FC burst of one is enforced per accepted frame");
	close_manager();

	setup(3); driver_busy = 1;
	ff(0); ff(1); functional_request();
	assert(can_iso_tp_N_USData_request(links[0], TP_PHYSICAL, request_data, sizeof(request_data)) == TP_STATUS_OK);
	driver_busy = 0;
	assert(can_iso_tp_manager_process(manager) == TP_STATUS_OK);
	assert(sends == 4 && accepted[0].frame.data[0] == 0x30 &&
		accepted[1].frame.id.id == 0x700 && accepted[1].frame.data[0] == 2 &&
		accepted[2].frame.id.id == 0x7df && accepted[3].frame.data[0] == 0x30);
	PASS("multi-mailbox physical and functional quotas re-evaluated after every acceptance");
	close_manager();

	setup(3); driver_busy = 1;
	ff(0); ff(1); functional_request(); now_us += 3000; driver_busy = 0;
	assert(can_iso_tp_manager_process(manager) == TP_STATUS_OK);
	assert(sends == 3 && accepted[0].frame.data[0] == 0x30 &&
		accepted[1].frame.data[0] == 0x30 && accepted[2].frame.id.id == 0x7df);
	PASS("urgent multi-mailbox FC may bypass quota before functional request");
	close_manager();
}

/*
*********************************************************************************************************
*                                        main
* Description: Run the public opaque-storage API and mailbox tests.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	struct tp_can_frame_t frame = {0}; // CAN frame used for the current operation.
	struct tp_diagnostics_t stats; // Diagnostic snapshot or live diagnostic counters.
	struct can_iso_tp_init_t c; // Channel initialization settings.
	assert(can_iso_tp_get_abi_info(NULL, sizeof(abi)) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_get_abi_info(&abi, sizeof(abi) - 1u) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_get_abi_info(&abi, sizeof(abi)) == TP_STATUS_OK);
	assert(abi.abi_version == TP_ABI_VERSION && abi.version_major == TP_VERSION_MAJOR &&
		abi.pointer_size == sizeof(void*) && abi.can_frame_size == sizeof(frame) &&
		abi.channel_config_size == sizeof(c) && abi.manager_config_size == sizeof(struct can_iso_tp_manager_init_t));
#ifdef SUPPORT_CAN_FD
	assert(abi.supports_can_fd == 1);
#else
	assert(abi.supports_can_fd == 0);
#endif
	PASS("public runtime ABI/version accurately describes caller storage and CAN build");
	{
		struct tp_abi_layout_t layout; // Public ABI layout report returned by the query.
		unsigned i /* Iteration index for the current loop. */, j /* Secondary iteration index. */;
		assert(can_iso_tp_get_abi_layout(TP_ABI_CAN_FRAME, &layout, sizeof(layout) - 1u) == TP_STATUS_INVALID_PARAM);
		assert(can_iso_tp_get_abi_layout((tp_abi_type_t)99, &layout, sizeof(layout)) == TP_STATUS_INVALID_PARAM);
		for (i = TP_ABI_CAN_ID; i <= TP_ABI_INFO; i++)
		{
			assert(can_iso_tp_get_abi_layout((tp_abi_type_t)i, &layout, sizeof(layout)) == TP_STATUS_OK);
			assert(layout.member_count && layout.member_count <= TP_ABI_MAX_MEMBERS && layout.alignment && layout.size);
			for (j = 0; j < layout.member_count; j++)
				assert(layout.member_size[j] && layout.offset[j] + layout.member_size[j] <= layout.size);
		}
		assert(can_iso_tp_get_abi_layout(TP_ABI_CAN_FRAME, &layout, sizeof(layout)) == TP_STATUS_OK);
		assert(layout.size == sizeof(frame) && layout.offset[1] == offsetof(struct tp_can_frame_t, dlc) &&
			layout.offset[2] == offsetof(struct tp_can_frame_t, data));
		assert(abi.max_pending_dl > 0);
	}
	PASS("V9 all public ABI layouts, offsets, member sizes and invalid layout arguments");
	setup(1);
	PASS("caller-owned opaque object creation validates sizes, alignment and repeated creation");
	c = config(0);
	assert(can_iso_tp_manager_add_channel_in_storage(manager, 0, manager_storage, abi.manager_size, NULL, 0, &c, &links[0]) ==
		TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_manager_add_channel_in_storage(manager, 0, link_storage[0], abi.link_size, link_storage[0],
		abi.physical_size, &c, &links[0]) == TP_STATUS_INVALID_PARAM);
	PASS("overlapping opaque object storage rejected before mutation");
	assert(can_iso_tp_N_USData_request(links[0], TP_FUNCTIONAL, request_data, sizeof(request_data)) == TP_STATUS_INVALID_PARAM);
	assert(can_iso_tp_N_USData_request(links[0], TP_PHYSICAL, request_data, sizeof(request_data)) == TP_STATUS_OK);
	now_us++;
	assert(can_iso_tp_manager_L_Data_confirm_at(manager, &accepted[0].frame, 0, accepted[0].token, now_us) == TP_STATUS_OK);
	frame.id = c.address.physical_rx_id; frame.dlc = 8; frame.data[0] = 1;
	assert(can_iso_tp_manager_L_Data_indication_at(manager, &frame, now_us) == TP_STATUS_OK);
	frame.id.id++;
	assert(can_iso_tp_manager_L_Data_indication_at(manager, &frame, now_us) == TP_STATUS_UNRELATED_FRAME);
	assert(tx_done_count == 1 && rx_done_count == 1);
	assert(can_iso_tp_manager_get_diagnostics(manager, &stats) == TP_STATUS_OK &&
		stats.tx_results[N_OK] == 1 && stats.rx_results[N_OK] == 1);
	PASS("opaque link services, binary address route and diagnostic counters through public API");
	close_manager();
	if (abi.max_channels >= 3)
		test_multi_mailbox();
	printf("%u public API scenarios passed\n", tests);
	return 0;
}
