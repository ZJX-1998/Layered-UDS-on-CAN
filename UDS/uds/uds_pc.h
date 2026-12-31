/*
*********************************************************************************************************
*                                                uds_pc.h
* Description: Host synchronization, scheduling and monotonic time interface.
*********************************************************************************************************
*/
#ifndef UDS_PC_H
// Guard the platform synchronization declarations.
#define UDS_PC_H
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
typedef CRITICAL_SECTION uds_mutex_t;      // Native mutex.
typedef CONDITION_VARIABLE uds_cond_t;    // Native condition variable.
typedef HANDLE uds_thread_t;              // Native thread handle.
// event latches worker notifications. timer signals the next microsecond deadline.
typedef struct { HANDLE event, timer; } uds_worker_wake_t; // Latched wake and high-resolution timer.
#else
#include <pthread.h>
typedef pthread_mutex_t uds_mutex_t;      // Native mutex.
typedef pthread_cond_t uds_cond_t;        // Monotonic condition variable.
typedef pthread_t uds_thread_t;           // Native thread handle.
// unused keeps the POSIX wake type nonempty. The condition variable handles notification.
typedef struct { int unused; } uds_worker_wake_t; // Condition variable handles native wake.
#endif
/*
*********************************************************************************************************
*                                             uds_thread_fn
* Description: Run the supplied worker body in its native thread.
* Parameters : context : [I/O] Worker context maintained by the owner.
* Return     : None.
* Notes      : Return only when the worker no longer uses its context.
*********************************************************************************************************
*/
typedef void (*uds_thread_fn)(void*);

/*
*********************************************************************************************************
*                                           uds_pc_mutex_init
* Description: Initialize a native mutex for UDS state protection.
* Parameters : lock : [O] Native mutex storage to initialize.
* Return     : Zero on success or a platform initialization error.
* Notes      : None.
*********************************************************************************************************
*/
int uds_pc_mutex_init(uds_mutex_t* lock);

/*
*********************************************************************************************************
*                                          uds_pc_mutex_destroy
* Description: Release an unused native mutex.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : No waiter may hold or reference the mutex.
*********************************************************************************************************
*/
void uds_pc_mutex_destroy(uds_mutex_t* lock);

/*
*********************************************************************************************************
*                                              uds_pc_lock
* Description: Acquire the manager state mutex before reading or changing shared state.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_lock(uds_mutex_t* lock);

/*
*********************************************************************************************************
*                                             uds_pc_unlock
* Description: Release the manager state mutex held by this thread.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_unlock(uds_mutex_t* lock);

/*
*********************************************************************************************************
*                                            uds_pc_cond_init
* Description: Initialize the result notification condition variable.
* Parameters : cond : [O] Condition variable storage to initialize.
* Return     : Zero on success or a platform initialization error.
* Notes      : POSIX timed waits use CLOCK_MONOTONIC.
*********************************************************************************************************
*/
int uds_pc_cond_init(uds_cond_t* cond);

/*
*********************************************************************************************************
*                                          uds_pc_cond_destroy
* Description: Release the native condition variable after the last waiter leaves.
* Parameters : cond : [I/O] Native condition variable for notifying waiters.
* Return     : None.
* Notes      : Windows condition variables need no explicit destruction.
*********************************************************************************************************
*/
void uds_pc_cond_destroy(uds_cond_t* cond);

/*
*********************************************************************************************************
*                                             uds_pc_signal
* Description: Wake every thread waiting for a result or state change.
* Parameters : cond : [I/O] Native condition variable for notifying waiters.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_signal(uds_cond_t* cond);

/*
*********************************************************************************************************
*                                              uds_pc_wait
* Description: Wait for a notification or timeout and reacquire the mutex.
* Parameters : cond : [I/O] Native condition variable for notifying waiters.
*              lock : [I/O] Mutex used for state serialization.
*              wait_us : [I] Relative wait in microseconds, or UINT64_MAX for no deadline.
* Return     : None.
* Notes      : The caller holds the mutex on entry and rechecks its predicate after every wake.
*********************************************************************************************************
*/
void uds_pc_wait(uds_cond_t* cond, uds_mutex_t* lock, uint64_t wait_us);

/*
*********************************************************************************************************
*                                           uds_pc_worker_init
* Description: Prepare the worker's platform wake resources.
* Parameters : wake : [O] Platform worker wake storage to initialize.
* Return     : Zero on success or a negative initialization failure.
* Notes      : Windows first attempts a high-resolution timer. POSIX shares the condition variable.
*********************************************************************************************************
*/
int uds_pc_worker_init(uds_worker_wake_t* wake);

/*
*********************************************************************************************************
*                                         uds_pc_worker_destroy
* Description: Release the worker's wake resources after joining its thread.
* Parameters : wake : [I/O] Worker wake event and timer state.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_worker_destroy(uds_worker_wake_t* wake);

/*
*********************************************************************************************************
*                                          uds_pc_worker_signal
* Description: Latch a Windows wake event for the scheduler.
* Parameters : wake : [I/O] Worker wake event and timer state.
* Return     : None.
* Notes      : POSIX wakes through the shared condition variable instead.
*********************************************************************************************************
*/
void uds_pc_worker_signal(uds_worker_wake_t* wake);

/*
*********************************************************************************************************
*                                           uds_pc_worker_wait
* Description: Wait for the next scheduler deadline or an asynchronous wake signal.
* Parameters : wake : [I/O] Worker wake event and timer state.
*              cond : [I/O] Native condition variable for notifying waiters.
*              lock : [I/O] Mutex used for state serialization.
*              wait_us : [I] Relative wait in microseconds, or UINT64_MAX for no deadline.
* Return     : None.
* Notes      : Return with the state mutex held. The scheduler recalculates its deadline after waking.
*********************************************************************************************************
*/
void uds_pc_worker_wait(uds_worker_wake_t* wake, uds_cond_t* cond, uds_mutex_t* lock, uint64_t wait_us);

/*
*********************************************************************************************************
*                                             uds_pc_now_us
* Description: Sample the platform's monotonic time base.
* Parameters : None.
* Return     : Current monotonic time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint64_t uds_pc_now_us(void);

/*
*********************************************************************************************************
*                                          uds_pc_thread_start
* Description: Allocate the entry arguments and start the native worker.
* Parameters : thread : [O] Native thread handle written on success.
*              fn : [I] Entry routine invoked on the new thread.
*              context : [I] Caller-owned context passed through to the callback.
* Return     : Zero on success or a nonzero creation error.
* Notes      : The context remains owned by the caller and must survive the join.
*********************************************************************************************************
*/
int uds_pc_thread_start(uds_thread_t* thread, uds_thread_fn fn, void* context);

/*
*********************************************************************************************************
*                                           uds_pc_thread_join
* Description: Wait for worker termination and release its native thread resource.
* Parameters : thread : [I] Joinable native worker handle.
* Return     : None.
* Notes      : Never join the worker from its own thread.
*********************************************************************************************************
*/
void uds_pc_thread_join(uds_thread_t thread);
#endif
