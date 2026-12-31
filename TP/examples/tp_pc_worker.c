#include "tp_pc_worker.h"
#include <time.h>
#include <errno.h>
#include <string.h>

#ifdef _WIN32
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

/*
*********************************************************************************************************
*                                          worker_clock_us
* Description: Sample the monotonic host clock.
* Parameters : context : [I] Worker context.
* Return     : Timestamp in microseconds.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
static uint64_t TP_CALL worker_clock_us(void* context)
{
#ifdef _WIN32
	struct tp_pc_worker_t* worker = context;
	LARGE_INTEGER count;
	uint64_t ticks, freq;
	if (!QueryPerformanceCounter(&count))
		return 0;
	ticks = (uint64_t)count.QuadPart;
	freq = (uint64_t)worker->clock_freq.QuadPart;
	return (ticks / freq) * 1000000u + ((ticks % freq) * 1000000u) / freq;
#else
	struct timespec ts;
	(void)context;
	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return 0;
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
#endif
}

/*
*********************************************************************************************************
*                                            worker_wake
* Description: Latch a work notification without calling TP.
* Parameters : context : [I/O] Worker context.
* Return     : None.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
static void TP_CALL worker_wake(void* context)
{
	struct tp_pc_worker_t* worker = context;
#ifdef _WIN32
	SetEvent(worker->event); //Auto reset; wake remains signalled until consumed.
#else
	pthread_mutex_lock(&worker->mutex);
	worker->signalled = 1;
	pthread_cond_signal(&worker->condition);
	pthread_mutex_unlock(&worker->mutex);
#endif
}

/*
*********************************************************************************************************
*                                            worker_wait
* Description: Block until notified or the absolute deadline is reached.
* Parameters : worker : [I/O] Wake resources.
*              deadline_us : [I] Absolute monotonic deadline.
* Return     : Zero on success or a wait error.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
static int worker_wait(struct tp_pc_worker_t* worker, uint64_t deadline_us)
{
#ifdef _WIN32
	HANDLE handles[2] = {worker->event, worker->timer};
	uint64_t now_us, delay_us;
	LARGE_INTEGER due;
	DWORD count = 1, result;
	if (deadline_us != UINT64_MAX)
	{
		now_us = worker_clock_us(worker);
		if (deadline_us <= now_us)
			return 0;
		delay_us = deadline_us - now_us;
		//Relative waitable timer in 100 ns units; clamp before multiplication.
		if (delay_us > (uint64_t)INT64_MAX / 10u)
			delay_us = (uint64_t)INT64_MAX / 10u;
		due.QuadPart = -(LONGLONG)(delay_us * 10u);
		if (!SetWaitableTimer(worker->timer, &due, 0, NULL, NULL, FALSE))
			return -1;
		count = 2;
	}
	result = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
	if (count == 2)
		CancelWaitableTimer(worker->timer);
	return result < WAIT_OBJECT_0 + count ? 0 : -1;
#else
	int result = 0;
	struct timespec deadline;
	pthread_mutex_lock(&worker->mutex);
	while (!worker->signalled && !result)
	{
		if (deadline_us == UINT64_MAX)
			result = pthread_cond_wait(&worker->condition, &worker->mutex);
		else
		{
			deadline.tv_sec = (time_t)(deadline_us / 1000000u);
			deadline.tv_nsec = (long)((deadline_us % 1000000u) * 1000u);
			result = pthread_cond_timedwait(&worker->condition, &worker->mutex, &deadline);
		}
	}
	worker->signalled = 0;
	pthread_mutex_unlock(&worker->mutex);
	return result == 0 || result == ETIMEDOUT ? 0 : -1;
#endif
}

#ifdef _WIN32
// [I/O] Worker context. Return after the TP scheduler has stopped.
static DWORD WINAPI worker_main(LPVOID context)
#else
// [I/O] Worker context. Return after the TP scheduler has stopped.
static void* worker_main(void* context)
#endif
{
	struct tp_pc_worker_t* worker = context;
	tp_manager_state_t state;
	uint64_t deadline_us;
	for (;;)
	{
		tp_status_t result = can_iso_tp_manager_process(worker->manager);
		if (can_iso_tp_manager_get_state(worker->manager, &state) == TP_STATUS_OK && state == TP_MANAGER_STOPPED)
			break;
		if (result != TP_STATUS_OK ||
			can_iso_tp_manager_get_next_deadline_us(worker->manager, &deadline_us) != TP_STATUS_OK ||
			worker_wait(worker, deadline_us))
		{
			worker->worker_error = -1;
			//Even on a host timer failure, terminate outstanding requests via the TP owner.
			can_iso_tp_manager_request_stop(worker->manager, TP_STOP_IMMEDIATE, 0);
			can_iso_tp_manager_process(worker->manager);
			break;
		}
	}
#ifdef _WIN32
	return 0;
#else
	return NULL;
#endif
}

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
int tp_pc_worker_init(struct tp_pc_worker_t* worker, struct can_iso_tp_manager_init_t* init)
{
	if (!worker || !init)
		return -1;
#ifdef _WIN32
	if (!QueryPerformanceFrequency(&worker->clock_freq) || worker->clock_freq.QuadPart <= 0)
		return -1;
	worker->event = CreateEventW(NULL, FALSE, FALSE, NULL);
	if (!worker->event)
		return -1;
	worker->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	if (!worker->timer)
		worker->timer = CreateWaitableTimerW(NULL, FALSE, NULL);
	if (!worker->timer)
	{
		CloseHandle(worker->event);
		worker->event = NULL;
		return -1;
	}
#else
	pthread_condattr_t attr;
	int result;
	if (pthread_mutex_init(&worker->mutex, NULL))
		return -1;
	if (pthread_condattr_init(&attr))
	{
		pthread_mutex_destroy(&worker->mutex);
		return -1;
	}
	result = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	if (!result)
		result = pthread_cond_init(&worker->condition, &attr);
	pthread_condattr_destroy(&attr);
	if (result)
	{
		pthread_mutex_destroy(&worker->mutex);
		return -1;
	}
#endif
	worker->app_context = init->user_context;
	init->user_context = worker;
	init->get_time_us = worker_clock_us;
	init->wake_worker = worker_wake;
	init->scheduler.dispatch_mode = TP_DISPATCH_PROCESS_ONLY;
	return 0;
}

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
int tp_pc_worker_start(struct tp_pc_worker_t* worker, can_iso_tp_manager_t* manager)
{
	if (!worker || !manager || worker->started || worker->manager)
		return -1;
	worker->manager = manager;
#ifdef _WIN32
	worker->thread = CreateThread(NULL, 0, worker_main, worker, 0, NULL);
	if (!worker->thread)
#else
	if (pthread_create(&worker->thread, NULL, worker_main, worker))
#endif
	{
		worker->manager = NULL;
		return -1;
	}
	worker->started = 1;
	return 0;
}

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
int tp_pc_worker_stop_join(struct tp_pc_worker_t* worker, tp_stop_mode_t mode, uint32_t timeout_ms)
{
	if (!worker || !worker->started)
		return -1;
	if (can_iso_tp_manager_request_stop(worker->manager, mode, timeout_ms) != TP_STATUS_OK)
		return -1;
#ifdef _WIN32
	if (WaitForSingleObject(worker->thread, INFINITE) != WAIT_OBJECT_0)
		return -1;
	CloseHandle(worker->thread);
	worker->thread = NULL;
#else
	if (pthread_join(worker->thread, NULL))
		return -1;
#endif
	worker->started = 0;
	return worker->worker_error;
}

/*
*********************************************************************************************************
*                                        tp_pc_worker_destroy
* Description: Release synchronization objects after all producers stop.
* Parameters : worker : [I/O] Inactive worker storage.
* Return     : None.
* Notes      : Do not start a second scheduler on a manager owned by UDS.
*********************************************************************************************************
*/
void tp_pc_worker_destroy(struct tp_pc_worker_t* worker)
{
	if (!worker || worker->started)
		return;
#ifdef _WIN32
	CloseHandle(worker->timer);
	CloseHandle(worker->event);
#else
	pthread_cond_destroy(&worker->condition);
	pthread_mutex_destroy(&worker->mutex);
#endif
	memset(worker, 0, sizeof(*worker));
}
