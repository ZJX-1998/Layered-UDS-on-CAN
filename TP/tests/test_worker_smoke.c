/*
*********************************************************************************************************
*                                        test_worker_smoke.c
* Description: Portable lifecycle test for the native TP worker example.
*********************************************************************************************************
*/
#include "../examples/tp_pc_worker.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); return EXIT_FAILURE; } } while (0)

static tp_dl_result_t TP_CALL reject_frame(can_iso_tp_link_t* link,
    const struct tp_can_frame_t* frame, uint64_t token, uint64_t deadline)
{
    (void)link; (void)frame; (void)token; (void)deadline;
    return TP_DL_ERROR;
}

int main(void)
{
    struct tp_abi_info_t abi;
    struct can_iso_tp_manager_init_t config = {0};
    struct tp_pc_worker_t worker = {0};
    can_iso_tp_manager_t* manager = NULL;
    tp_manager_state_t state;
    void* storage;
    CHECK(can_iso_tp_get_abi_info(&abi, sizeof(abi)) == TP_STATUS_OK);
    storage = calloc(1, abi.manager_size);
    CHECK(storage != NULL);
    config.L_Data_request = reject_frame;
    CHECK(tp_pc_worker_init(&worker, &config) == 0);
    CHECK(can_iso_tp_manager_create_in_storage(storage, abi.manager_size, &config, &manager) == TP_STATUS_OK);
    CHECK(tp_pc_worker_start(&worker, manager) == 0);
    CHECK(tp_pc_worker_stop_join(&worker, TP_STOP_IMMEDIATE, 0) == 0);
    CHECK(can_iso_tp_manager_get_state(manager, &state) == TP_STATUS_OK && state == TP_MANAGER_STOPPED);
    CHECK(can_iso_tp_manager_dl_quiesced(manager) == TP_STATUS_OK);
    CHECK(can_iso_tp_manager_destroy(manager) == TP_STATUS_OK);
    tp_pc_worker_destroy(&worker);
    free(storage);
    puts("PASS native TP worker start, wake, stop and cleanup");
    return EXIT_SUCCESS;
}
