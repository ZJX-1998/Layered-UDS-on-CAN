#ifndef TP_PC_WORKER_H
#define TP_PC_WORKER_H

#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif
#include "can_iso_tp.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

//Host integration example only. The TP core owns neither a thread nor an OS timer.
struct tp_pc_worker_t {
	can_iso_tp_manager_t* manager; // Borrowed TP manager.
	void* app_context; // Application context preserved during setup.
	int worker_error; //Read after join only
	uint8_t started; // Thread lifetime flag.
#ifdef _WIN32
	HANDLE thread; // Joinable platform thread.
	HANDLE event; // Latched wake event.
	HANDLE timer; // Deadline timer.
	LARGE_INTEGER clock_freq; // Performance-counter frequency.
#else
	pthread_t thread; // Joinable platform thread.
	pthread_mutex_t mutex; // Protects wake state.
	pthread_cond_t condition; // Wake condition variable.
	uint8_t signalled; // Latched wake flag.
#endif
};

//Initialize before creating the manager; worker storage must be zeroed.
//Sets process-only dispatch, the native monotonic clock, wake hook and user_context.
//Other configuration fields, including L_Data_request, remain caller-owned.
/*
*********************************************************************************************************
*                                         tp_pc_worker_init
* Description: Install the process-only scheduler hooks for a standalone TP example.
* Parameters : worker : [I/O] Zeroed worker storage.
*              init : [I/O] Manager configuration to update.
* Return     : Zero on success or a setup error.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
int tp_pc_worker_init(struct tp_pc_worker_t* worker, struct can_iso_tp_manager_init_t* init);
/*
*********************************************************************************************************
*                                         tp_pc_worker_start
* Description: Start the native TP scheduler.
* Parameters : worker : [I/O] Initialized worker.
*              manager : [I/O] TP manager to drive.
* Return     : Zero on success or a startup error.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
int tp_pc_worker_start(struct tp_pc_worker_t* worker, can_iso_tp_manager_t* manager);
//Request stop and join; caller must not hold locks needed by TP/DL callbacks.
/*
*********************************************************************************************************
*                                       tp_pc_worker_stop_join
* Description: Request shutdown and join the scheduling thread.
* Parameters : worker : [I/O] Started worker.
*              mode : [I] TP shutdown policy.
*              timeout_ms : [I] Drain timeout in milliseconds.
* Return     : Zero on success or a shutdown error.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
int tp_pc_worker_stop_join(struct tp_pc_worker_t* worker, tp_stop_mode_t mode, uint32_t timeout_ms);
//After joining and stopping/draining ALL DL producers, release wake storage.
/*
*********************************************************************************************************
*                                        tp_pc_worker_destroy
* Description: Release synchronization objects after all producers stop.
* Parameters : worker : [I/O] Inactive worker storage.
* Return     : None.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
void tp_pc_worker_destroy(struct tp_pc_worker_t* worker);

#endif
