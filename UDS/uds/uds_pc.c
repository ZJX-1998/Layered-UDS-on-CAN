/*
*********************************************************************************************************
*                                                uds_pc.c
* Description: Windows and POSIX implementations of the native scheduling primitives.
*********************************************************************************************************
*/
/* Native host primitives. All waits use monotonic elapsed time. */
// Request POSIX.1-2008 clock and synchronization declarations.
#define _POSIX_C_SOURCE 200809L
#include "uds_pc.h"
#include <stdlib.h>
#include <time.h>

// fn is the native entry point. context is borrowed from its caller until the worker exits.
struct thread_arg { uds_thread_fn fn; void* context; };
#ifdef _WIN32
#include <process.h>
/*
*********************************************************************************************************
*                                           uds_pc_mutex_init
* Description: Initialize a native mutex for UDS state protection.
* Parameters : lock : [O] Native mutex storage to initialize.
* Return     : Zero on success or a platform initialization error.
* Notes      : None.
*********************************************************************************************************
*/
int uds_pc_mutex_init(uds_mutex_t* lock) { InitializeCriticalSection(lock); return 0; }

/*
*********************************************************************************************************
*                                          uds_pc_mutex_destroy
* Description: Release an unused native mutex.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : No waiter may hold or reference the mutex.
*********************************************************************************************************
*/
void uds_pc_mutex_destroy(uds_mutex_t* lock) { DeleteCriticalSection(lock); }

/*
*********************************************************************************************************
*                                              uds_pc_lock
* Description: Acquire the manager state mutex before reading or changing shared state.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_lock(uds_mutex_t* lock) { EnterCriticalSection(lock); }

/*
*********************************************************************************************************
*                                             uds_pc_unlock
* Description: Release the manager state mutex held by this thread.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_unlock(uds_mutex_t* lock) { LeaveCriticalSection(lock); }

/*
*********************************************************************************************************
*                                            uds_pc_cond_init
* Description: Initialize the result notification condition variable.
* Parameters : cond : [O] Condition variable storage to initialize.
* Return     : Zero on success or a platform initialization error.
* Notes      : POSIX timed waits use CLOCK_MONOTONIC.
*********************************************************************************************************
*/
int uds_pc_cond_init(uds_cond_t* cond) { InitializeConditionVariable(cond); return 0; }

/*
*********************************************************************************************************
*                                          uds_pc_cond_destroy
* Description: Release the native condition variable after the last waiter leaves.
* Parameters : cond : [I/O] Native condition variable for notifying waiters.
* Return     : None.
* Notes      : Windows condition variables need no explicit destruction.
*********************************************************************************************************
*/
void uds_pc_cond_destroy(uds_cond_t* cond) { (void)cond; }

/*
*********************************************************************************************************
*                                             uds_pc_signal
* Description: Wake every thread waiting for a result or state change.
* Parameters : cond : [I/O] Native condition variable for notifying waiters.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_signal(uds_cond_t* cond) { WakeAllConditionVariable(cond); }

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
void uds_pc_wait(uds_cond_t* cond, uds_mutex_t* lock, uint64_t wait_us)
{
    // Windows condition-variable delay in milliseconds, initially unbounded.
    DWORD ms = INFINITE;
    if (wait_us != UINT64_MAX) {
        // Rounded-up delay so a fractional millisecond cannot become a zero-length wait.
        uint64_t rounded = wait_us / 1000u + (wait_us % 1000u != 0);
        ms = rounded >= INFINITE ? INFINITE-1u : (DWORD)rounded;
    }
    (void)SleepConditionVariableCS(cond, lock, ms);
}
/* Use a latched event plus a high-resolution waitable timer where supported.
 * Unlike a millisecond condition-variable wait, this preserves sub-ms TP deadlines.
 * Windows still does not offer hard real-time scheduling guarantees. */

/*
*********************************************************************************************************
*                                           uds_pc_worker_init
* Description: Prepare the worker's platform wake resources.
* Parameters : w : [O] Platform worker wake storage to initialize.
* Return     : Zero on success or a negative initialization failure.
* Notes      : Windows first attempts a high-resolution timer. POSIX shares the condition variable.
*********************************************************************************************************
*/
int uds_pc_worker_init(uds_worker_wake_t* w)
{
    /*
    *********************************************************************************************************
    *                                              timer_ex_fn
    * Description: Resolve the Windows extended waitable-timer constructor dynamically.
    * Parameters : attributes : [I] Optional Windows security descriptor attributes.
    *              name : [I] Optional name of the timer object.
    *              flags : [I] Windows creation flags including the high-resolution request.
    *              access : [I] Requested access rights for the timer.
    * Return     : Timer handle on success, otherwise NULL.
    * Notes      : The wrapper can fall back to a conventional waitable timer.
    *********************************************************************************************************
    */
    typedef HANDLE (WINAPI *timer_ex_fn)(LPSECURITY_ATTRIBUTES,LPCWSTR,DWORD,DWORD);
    // Optional Windows constructor resolved at run time for high-resolution timers.
    timer_ex_fn create_ex=(timer_ex_fn)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"CreateWaitableTimerExW");
    w->event=CreateEventW(NULL,FALSE,FALSE,NULL);
    w->timer=create_ex?create_ex(NULL,NULL,0x00000002u,TIMER_ALL_ACCESS):NULL;
    if (!w->timer) w->timer=CreateWaitableTimerW(NULL,FALSE,NULL);
    if (!w->event || !w->timer) {
        if (w->event) CloseHandle(w->event);
        if (w->timer) CloseHandle(w->timer);
        return -1;
    }
    return 0;
}

/*
*********************************************************************************************************
*                                         uds_pc_worker_destroy
* Description: Release the worker's wake resources after joining its thread.
* Parameters : w : [I/O] Worker wake event and timer state.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_worker_destroy(uds_worker_wake_t* w) { CloseHandle(w->timer); CloseHandle(w->event); }

/*
*********************************************************************************************************
*                                          uds_pc_worker_signal
* Description: Latch a Windows wake event for the scheduler.
* Parameters : w : [I/O] Worker wake event and timer state.
* Return     : None.
* Notes      : POSIX wakes through the shared condition variable instead.
*********************************************************************************************************
*/
void uds_pc_worker_signal(uds_worker_wake_t* w) { SetEvent(w->event); }

/*
*********************************************************************************************************
*                                           uds_pc_worker_wait
* Description: Wait for the next scheduler deadline or an asynchronous wake signal.
* Parameters : w : [I/O] Worker wake event and timer state.
*              cond : [I/O] Native condition variable for notifying waiters.
*              lock : [I/O] Mutex used for state serialization.
*              wait_us : [I] Relative wait in microseconds, or UINT64_MAX for no deadline.
* Return     : None.
* Notes      : Return with the state mutex held. The scheduler recalculates its deadline after waking.
*********************************************************************************************************
*/
void uds_pc_worker_wait(uds_worker_wake_t* w,uds_cond_t* cond,uds_mutex_t* lock,uint64_t wait_us)
{
    // h[0] wakes on work. h[1] wakes on deadline expiry.
    HANDLE h[2]={w->event,w->timer};
    // Number of active wait handles. An unbounded wait uses only the event.
    DWORD count=1;
    if (wait_us!=UINT64_MAX) {
        // Negative relative Windows timer interval in 100 ns units.
        LARGE_INTEGER due;
        if (wait_us>UINT64_C(86400000000)) wait_us=UINT64_C(86400000000);
        due.QuadPart=-(LONGLONG)(wait_us?wait_us*10u:1u);
        if (!SetWaitableTimer(w->timer,&due,0,NULL,NULL,FALSE)) {
            uds_pc_wait(cond,lock,wait_us); return;
        }
        count=2;
    }
    uds_pc_unlock(lock);
    (void)WaitForMultipleObjects(count,h,FALSE,INFINITE);
    if (count==2) CancelWaitableTimer(w->timer);
    uds_pc_lock(lock);
}

/*
*********************************************************************************************************
*                                             uds_pc_now_us
* Description: Sample the platform's monotonic time base.
* Parameters : None.
* Return     : Current monotonic time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint64_t uds_pc_now_us(void)
{
    // n holds the performance counter. f is its frequency in ticks per second.
    LARGE_INTEGER n, f;
    QueryPerformanceCounter(&n);
    QueryPerformanceFrequency(&f);
    return (uint64_t)(n.QuadPart/f.QuadPart)*1000000u +
        (uint64_t)(n.QuadPart%f.QuadPart)*1000000u/(uint64_t)f.QuadPart;
}

/*
*********************************************************************************************************
*                                              thread_main
* Description: Take ownership of the startup block, release it and call the worker.
* Parameters : data : [I/O] Heap-owned startup arguments consumed by this entry routine.
* Return     : Zero on Windows or NULL on POSIX.
* Notes      : None.
*********************************************************************************************************
*/
static unsigned __stdcall thread_main(void* data)
{
    // Copy of the startup arguments, valid after the heap block is released.
    struct thread_arg a = *(struct thread_arg*)data;
    free(data); a.fn(a.context); return 0;
}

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
int uds_pc_thread_start(uds_thread_t* thread, uds_thread_fn fn, void* context)
{
    // Startup storage transferred to the new worker on successful creation.
    struct thread_arg* a = malloc(sizeof(*a));
    if (!a) return -1;
    a->fn=fn; a->context=context;
    *thread=(HANDLE)_beginthreadex(NULL,0,thread_main,a,0,NULL);
    if (!*thread) { free(a); return -1; }
    return 0;
}

/*
*********************************************************************************************************
*                                           uds_pc_thread_join
* Description: Wait for worker termination and release its native thread resource.
* Parameters : thread : [I] Joinable native worker handle.
* Return     : None.
* Notes      : Never join the worker from its own thread.
*********************************************************************************************************
*/
void uds_pc_thread_join(uds_thread_t thread) { WaitForSingleObject(thread,INFINITE); CloseHandle(thread); }
#else
/*
*********************************************************************************************************
*                                           uds_pc_mutex_init
* Description: Initialize a native mutex for UDS state protection.
* Parameters : lock : [O] Native mutex storage to initialize.
* Return     : Zero on success or a platform initialization error.
* Notes      : None.
*********************************************************************************************************
*/
int uds_pc_mutex_init(uds_mutex_t* lock) { return pthread_mutex_init(lock,NULL); }

/*
*********************************************************************************************************
*                                          uds_pc_mutex_destroy
* Description: Release an unused native mutex.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : No waiter may hold or reference the mutex.
*********************************************************************************************************
*/
void uds_pc_mutex_destroy(uds_mutex_t* lock) { pthread_mutex_destroy(lock); }

/*
*********************************************************************************************************
*                                              uds_pc_lock
* Description: Acquire the manager state mutex before reading or changing shared state.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_lock(uds_mutex_t* lock) { pthread_mutex_lock(lock); }

/*
*********************************************************************************************************
*                                             uds_pc_unlock
* Description: Release the manager state mutex held by this thread.
* Parameters : lock : [I/O] Mutex used for state serialization.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_unlock(uds_mutex_t* lock) { pthread_mutex_unlock(lock); }

/*
*********************************************************************************************************
*                                            uds_pc_cond_init
* Description: Initialize the result notification condition variable.
* Parameters : cond : [O] Condition variable storage to initialize.
* Return     : Zero on success or a platform initialization error.
* Notes      : POSIX timed waits use CLOCK_MONOTONIC.
*********************************************************************************************************
*/
int uds_pc_cond_init(uds_cond_t* cond)
{
    // Condition attributes used to select the monotonic clock for absolute waits.
    pthread_condattr_t a;
    // Initialization status preserved through attribute cleanup.
    int rc = pthread_condattr_init(&a);
    if (rc) return rc;
    rc = pthread_condattr_setclock(&a,CLOCK_MONOTONIC);
    if (!rc) rc = pthread_cond_init(cond,&a);
    pthread_condattr_destroy(&a);
    return rc;
}

/*
*********************************************************************************************************
*                                          uds_pc_cond_destroy
* Description: Release the native condition variable after the last waiter leaves.
* Parameters : cond : [I/O] Native condition variable for notifying waiters.
* Return     : None.
* Notes      : Windows condition variables need no explicit destruction.
*********************************************************************************************************
*/
void uds_pc_cond_destroy(uds_cond_t* cond) { pthread_cond_destroy(cond); }

/*
*********************************************************************************************************
*                                             uds_pc_signal
* Description: Wake every thread waiting for a result or state change.
* Parameters : cond : [I/O] Native condition variable for notifying waiters.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_signal(uds_cond_t* cond) { pthread_cond_broadcast(cond); }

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
void uds_pc_wait(uds_cond_t* cond, uds_mutex_t* lock, uint64_t wait_us)
{
    // Absolute monotonic deadline with a normalized nanosecond field.
    struct timespec t;
    if (wait_us == UINT64_MAX) { pthread_cond_wait(cond,lock); return; }
    if (wait_us > UINT64_C(86400000000)) wait_us=UINT64_C(86400000000);
    clock_gettime(CLOCK_MONOTONIC,&t);
    t.tv_sec += (time_t)(wait_us/1000000u);
    t.tv_nsec += (long)(wait_us%1000000u)*1000L;
    if (t.tv_nsec >= 1000000000L) { t.tv_nsec -= 1000000000L; ++t.tv_sec; }
    pthread_cond_timedwait(cond,lock,&t);
}

/*
*********************************************************************************************************
*                                           uds_pc_worker_init
* Description: Prepare the worker's platform wake resources.
* Parameters : w : [O] Platform worker wake storage to initialize.
* Return     : Zero on success or a negative initialization failure.
* Notes      : Windows first attempts a high-resolution timer. POSIX shares the condition variable.
*********************************************************************************************************
*/
int uds_pc_worker_init(uds_worker_wake_t* w) { w->unused=0; return 0; }

/*
*********************************************************************************************************
*                                         uds_pc_worker_destroy
* Description: Release the worker's wake resources after joining its thread.
* Parameters : w : [I/O] Worker wake event and timer state.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void uds_pc_worker_destroy(uds_worker_wake_t* w) { (void)w; }

/*
*********************************************************************************************************
*                                          uds_pc_worker_signal
* Description: Latch a Windows wake event for the scheduler.
* Parameters : w : [I/O] Worker wake event and timer state.
* Return     : None.
* Notes      : POSIX wakes through the shared condition variable instead.
*********************************************************************************************************
*/
void uds_pc_worker_signal(uds_worker_wake_t* w) { (void)w; }

/*
*********************************************************************************************************
*                                           uds_pc_worker_wait
* Description: Wait for the next scheduler deadline or an asynchronous wake signal.
* Parameters : w : [I/O] Worker wake event and timer state.
*              cond : [I/O] Native condition variable for notifying waiters.
*              lock : [I/O] Mutex used for state serialization.
*              wait_us : [I] Relative wait in microseconds, or UINT64_MAX for no deadline.
* Return     : None.
* Notes      : Return with the state mutex held. The scheduler recalculates its deadline after waking.
*********************************************************************************************************
*/
void uds_pc_worker_wait(uds_worker_wake_t* w,uds_cond_t* cond,uds_mutex_t* lock,uint64_t wait_us)
{ (void)w; uds_pc_wait(cond,lock,wait_us); }

/*
*********************************************************************************************************
*                                             uds_pc_now_us
* Description: Sample the platform's monotonic time base.
* Parameters : None.
* Return     : Current monotonic time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint64_t uds_pc_now_us(void)
{
    // Current monotonic sample converted to whole microseconds.
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u;
}

/*
*********************************************************************************************************
*                                              thread_main
* Description: Take ownership of the startup block, release it and call the worker.
* Parameters : data : [I/O] Heap-owned startup arguments consumed by this entry routine.
* Return     : Zero on Windows or NULL on POSIX.
* Notes      : None.
*********************************************************************************************************
*/
static void* thread_main(void* data)
{
    // Copy of the startup arguments, valid after the heap block is released.
    struct thread_arg a=*(struct thread_arg*)data;
    free(data); a.fn(a.context); return NULL;
}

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
int uds_pc_thread_start(uds_thread_t* thread, uds_thread_fn fn, void* context)
{
    // Startup storage transferred to the new worker on successful creation.
    struct thread_arg* a=malloc(sizeof(*a));
    // Thread creation result used to decide who releases the startup block.
    int rc;
    if (!a) return -1;
    a->fn=fn; a->context=context;
    rc=pthread_create(thread,NULL,thread_main,a);
    if (rc) free(a);
    return rc;
}

/*
*********************************************************************************************************
*                                           uds_pc_thread_join
* Description: Wait for worker termination and release its native thread resource.
* Parameters : thread : [I] Joinable native worker handle.
* Return     : None.
* Notes      : Never join the worker from its own thread.
*********************************************************************************************************
*/
void uds_pc_thread_join(uds_thread_t thread) { pthread_join(thread,NULL); }
#endif
