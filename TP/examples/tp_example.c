/*
*********************************************************************************************************
*                                        ISO-TP loopback example
* Description : Two logical endpoints exchange a multi-frame N-SDU through a
*               simulated data link. Only the public DLL header is required.
*               No CAN hardware, driver DLL or UDS service is involved.
*********************************************************************************************************
*/
#include "can_iso_tp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// State, buffers and transport handles for one simulated endpoint.
struct endpoint_t {
	const char* name; // Human-readable name of the simulated endpoint.
	can_iso_tp_manager_t* manager; // Manager handle for the active CAN bus.
	can_iso_tp_link_t* link; // Logical channel handle.
	void* manager_storage; // Caller-owned memory allocated for the opaque manager.
	void* link_storage; // Caller-owned memory allocated for the opaque link.
	void* physical_storage; // Caller-owned memory allocated for the opaque physical context.
	struct endpoint_t* peer; // Simulated diagnostic endpoint state.
	uint8_t rx_buffer[64]; // Caller-owned receive reassembly buffer.
	int confirmed; // Flag or count of successful transmit confirmations.
	int received; // Received payload or count recorded by the fixture.
};

static uint64_t now_us; // Current monotonic or simulated clock sample in microseconds.
static int failed; // Flag indicating a failure in the simulation.
static const uint8_t tx_payload /* Borrowed physical transmit N-SDU payload. */[] = {
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
	0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
	0x11, 0x12, 0x13, 0x14
};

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

//Simulated DL: deliver the CAN frame, then report its actual mock confirmation.
/*
*********************************************************************************************************
*                                        dl_request
* Description: Simulate DL submission and exercise the public frame confirmation contract.
* Parameters : link : [I] Logical channel handle.
*              frame : [I] CAN frame to submit or inspect.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : A simulated TP_DL submission result.
* Notes      : None.
*********************************************************************************************************
*/
static tp_dl_result_t TP_CALL dl_request(can_iso_tp_link_t* link,
	const struct tp_can_frame_t* frame, uint64_t token, uint64_t deadline_us)
{
	struct endpoint_t* e = can_iso_tp_get_user_context(link); // Simulated diagnostic endpoint state.
	unsigned int i; // Iteration index for the current loop.
	if (now_us > deadline_us)
		return TP_DL_EXPIRED;
	printf("%s TX %03lX:", e->name, (unsigned long)frame->id.id);
	for (i = 0; i < frame->dlc; ++i)
		printf(" %02X", (unsigned int)frame->data[i]);
	puts("");
	if (can_iso_tp_L_Data_indication(e->peer->link, frame) != TP_STATUS_OK)
		return TP_DL_ERROR;
	if (can_iso_tp_L_Data_confirm(link, frame, 0, token) != TP_STATUS_OK)
		failed = 1;
	return TP_DL_OK;
}

/*
*********************************************************************************************************
*                                        tx_done
* Description: Record and verify the final N-SDU transmission result in the application fixture.
* Parameters : link : [I] Logical channel handle.
*              type : [I] Physical or functional addressing lane.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL tx_done(can_iso_tp_link_t* link, tp_addressing_type_t type,
	const uint8_t payload[], uint32_t size, tp_result_t result)
{
	struct endpoint_t* e = can_iso_tp_get_user_context(link); // Simulated diagnostic endpoint state.
	(void)type;
	(void)payload;
	printf("%s N_USData.confirm: %lu bytes, result %d\n",
		e->name, (unsigned long)size, (int)result);
	e->confirmed = result == N_OK;
	if (result != N_OK)
		failed = 1;
}

/*
*********************************************************************************************************
*                                        rx_done
* Description: Record or verify the received N-SDU and its final transport result.
* Parameters : link : [I] Logical channel handle.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void TP_CALL rx_done(can_iso_tp_link_t* link, const uint8_t payload[],
	uint32_t size, tp_result_t result)
{
	struct endpoint_t* e = can_iso_tp_get_user_context(link); // Simulated diagnostic endpoint state.
	printf("%s N_USData.indication: %lu bytes, result %d\n",
		e->name, (unsigned long)size, (int)result);
	e->received = result == N_OK && size == sizeof(tx_payload) &&
		memcmp(payload, tx_payload, size) == 0;
	if (!e->received)
		failed = 1;
}

/*
*********************************************************************************************************
*                                        endpoint_init
* Description: Allocate opaque storage and configure an example loopback endpoint.
* Parameters : e : [I/O] Application endpoint fixture.
*              abi : [I] Runtime ABI report used for storage allocation.
*              tx_id : [I] Transmit CAN identifier.
*              rx_id : [I] Receive CAN identifier.
* Return     : Nonzero on success; zero on failure.
* Notes      : None.
*********************************************************************************************************
*/
static int endpoint_init(struct endpoint_t* e, const struct tp_abi_info_t* abi,
	uint32_t tx_id, uint32_t rx_id)
{
	struct can_iso_tp_manager_init_t manager_init = {0}; // Manager initialization settings for the example adapter.
	struct can_iso_tp_init_t init; // Initialization configuration passed to transport registration.
	e->manager_storage = calloc(1, abi->manager_size);
	e->link_storage = calloc(1, abi->link_size);
	e->physical_storage = calloc(1, abi->physical_size);
	if (!e->manager_storage || !e->link_storage || !e->physical_storage)
		return 0;

	manager_init.get_time_us = clock_us;
	manager_init.L_Data_request = dl_request;
	manager_init.scheduler.dispatch_mode = TP_DISPATCH_PROCESS_ONLY;
	if (can_iso_tp_manager_create_in_storage(e->manager_storage, abi->manager_size,
		&manager_init, &e->manager) != TP_STATUS_OK)
		return 0;

	can_iso_tp_init_defaults(&init);
	init.user_context = e;
	init.address.physical_tx_id.id = tx_id;
	init.address.physical_rx_id.id = rx_id;
	init.rx_buffer = e->rx_buffer;
	init.rx_buffer_capacity = sizeof(e->rx_buffer);
	init.callbacks.N_USData_confirm = tx_done;
	init.callbacks.N_USData_indication = rx_done;
	return can_iso_tp_manager_add_channel_in_storage(e->manager, 0,
		e->link_storage, abi->link_size, e->physical_storage, abi->physical_size,
		&init, &e->link) == TP_STATUS_OK;
}

//No asynchronous producers exist in this example. Stop before freeing storage.
/*
*********************************************************************************************************
*                                        endpoint_destroy
* Description: Stop and destroy an example endpoint and free its caller-owned storage.
* Parameters : e : [I/O] Application endpoint fixture.
* Return     : Nonzero on success; zero on failure.
* Notes      : None.
*********************************************************************************************************
*/
static int endpoint_destroy(struct endpoint_t* e)
{
	if (e->manager)
	{
		if (can_iso_tp_manager_request_stop(e->manager, TP_STOP_IMMEDIATE, 0) != TP_STATUS_OK ||
			can_iso_tp_manager_process(e->manager) != TP_STATUS_OK ||
			can_iso_tp_manager_dl_quiesced(e->manager) != TP_STATUS_OK ||
			can_iso_tp_manager_destroy(e->manager) != TP_STATUS_OK)
			return 0;
	}
	free(e->physical_storage);
	free(e->link_storage);
	free(e->manager_storage);
	return 1;
}

/*
*********************************************************************************************************
*                                        main
* Description: Run the public-API loopback example and verify the transfer.
* Parameters : None.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(void)
{
	struct tp_abi_info_t abi; // Runtime ABI information used to size and align caller-owned storage.
	struct endpoint_t tester /* Simulated diagnostic tester endpoint or array. */ = {0}, ecu /* Simulated ECU endpoint or endpoint array. */ = {0};
	unsigned int i; // Iteration index for the current loop.

	if (can_iso_tp_get_abi_info(&abi, sizeof(abi)) != TP_STATUS_OK ||
		abi.abi_version != TP_ABI_VERSION ||
		abi.can_frame_size != sizeof(struct tp_can_frame_t))
		return EXIT_FAILURE;

	tester.name = "Tester";
	ecu.name = "ECU";
	tester.peer = &ecu;
	ecu.peer = &tester;

	if (!endpoint_init(&tester, &abi, 0x7e0, 0x7e8) ||
		!endpoint_init(&ecu, &abi, 0x7e8, 0x7e0))
		failed = 1;
	else if (can_iso_tp_N_USData_request(tester.link, TP_PHYSICAL,
		tx_payload, sizeof(tx_payload)) != TP_STATUS_OK)
		failed = 1;

	//Run both managers with a deterministic simulated monotonic clock.
	for (i = 0; !failed && i < 10000 && (!tester.confirmed || !ecu.received); ++i)
	{
		now_us += 1000;
		if (can_iso_tp_manager_process(tester.manager) != TP_STATUS_OK ||
			can_iso_tp_manager_process(ecu.manager) != TP_STATUS_OK)
			failed = 1;
	}
	if (!tester.confirmed || !ecu.received)
		failed = 1;

	if (!endpoint_destroy(&tester))
		failed = 1;
	if (!endpoint_destroy(&ecu))
		failed = 1;
	puts(failed ? "ISO-TP example failed." : "ISO-TP example passed.");
	return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
