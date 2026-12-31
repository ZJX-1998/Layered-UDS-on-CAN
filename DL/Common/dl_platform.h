/*
*********************************************************************************************************
*                                        dl_platform.h
* Description : Portable synchronization, wake event, thread and clock interface.
*********************************************************************************************************
*/
#ifndef DL_PLATFORM_H
// Include guard for this header.
#define DL_PLATFORM_H
#include <stdint.h>
#ifdef _WIN32
// Reduce the set of included Windows declarations.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
typedef SRWLOCK dl_lock_t; // Platform-specific exclusive lock storage.
// Platform static initializer for an exclusive registry or mock lock.
#define DL_LOCK_STATIC SRWLOCK_INIT
typedef HANDLE dl_event_t; // Platform-specific latched worker wake-event handle.
typedef HANDLE dl_thread_t; // Platform-specific native thread handle.
/*
*********************************************************************************************************
*                                        dl_load_driver
* Description : Load a vendor DLL from the adapter's own directory or the secure default search
*               directories.
* Parameters  : name : [I] Vendor DLL filename or native application name.
* Return      : Native module handle, or NULL on failure.
* Notes       : None.
*********************************************************************************************************
*/
HMODULE dl_load_driver(const wchar_t* name);
/*
*********************************************************************************************************
*                                        dl_thread_fn
* Description : Define the native worker entry-point signature.
* Parameters  : context : [I/O] Worker context supplied when the thread is started.
* Return      : Native thread completion value.
* Notes       : None.
*********************************************************************************************************
*/
typedef unsigned (__stdcall *dl_thread_fn)(void*);
// Native worker thread return type and Windows calling convention.
#define DL_THREAD_RETURN unsigned __stdcall
// Native thread termination return value.
#define DL_THREAD_DONE 0
/*
*********************************************************************************************************
*                                        dl_lock_init
* Description : Initialize a platform exclusive lock.
* Parameters  : l : [O] Platform lock object.
* Return      : Zero on success; nonzero on initialization failure.
* Notes       : None.
*********************************************************************************************************
*/
static inline int dl_lock_init(dl_lock_t* l) { InitializeSRWLock(l); return 0; }
/*
*********************************************************************************************************
*                                        dl_lock_destroy
* Description : Release native resources associated with an exclusive lock.
* Parameters  : l : [I/O] Platform lock object.
* Return      : None.
* Notes       : The lock must no longer be in use.
*********************************************************************************************************
*/
static inline void dl_lock_destroy(dl_lock_t* l) { (void)l; }
/*
*********************************************************************************************************
*                                        dl_lock
* Description : Acquire the exclusive platform lock.
* Parameters  : l : [I/O] Platform lock object.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static inline void dl_lock(dl_lock_t* l) { AcquireSRWLockExclusive(l); }
/*
*********************************************************************************************************
*                                        dl_unlock
* Description : Release the exclusive platform lock.
* Parameters  : l : [I/O] Platform lock object.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static inline void dl_unlock(dl_lock_t* l) { ReleaseSRWLockExclusive(l); }
#else
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t dl_lock_t; // Platform-specific exclusive lock storage.
// Platform static initializer for an exclusive registry or mock lock.
#define DL_LOCK_STATIC PTHREAD_MUTEX_INITIALIZER
// POSIX condition-variable implementation of the worker wake event.
// lock: Exclusive synchronization object for shared state.
// cond: Condition variable used to wake the POSIX worker.
// signalled: Latched wake flag consumed by the event wait.
struct dl_event_impl { pthread_mutex_t lock; pthread_cond_t cond; int signalled; };
typedef struct dl_event_impl* dl_event_t; // Platform-specific latched worker wake-event handle.
typedef pthread_t dl_thread_t; // Platform-specific native thread handle.
/*
*********************************************************************************************************
*                                        dl_thread_fn
* Description : Define the native worker entry-point signature.
* Parameters  : context : [I/O] Worker context supplied when the thread is started.
* Return      : Native thread completion value.
* Notes       : None.
*********************************************************************************************************
*/
typedef void* (*dl_thread_fn)(void*);
// Native worker thread return type and Windows calling convention.
#define DL_THREAD_RETURN void*
// Native thread termination return value.
#define DL_THREAD_DONE NULL
/*
*********************************************************************************************************
*                                        dl_lock_init
* Description : Initialize a platform exclusive lock.
* Parameters  : l : [O] Platform lock object.
* Return      : Zero on success; nonzero on initialization failure.
* Notes       : None.
*********************************************************************************************************
*/
static inline int dl_lock_init(dl_lock_t* l) { return pthread_mutex_init(l, NULL); }
/*
*********************************************************************************************************
*                                        dl_lock_destroy
* Description : Release native resources associated with an exclusive lock.
* Parameters  : l : [I/O] Platform lock object.
* Return      : None.
* Notes       : The lock must no longer be in use.
*********************************************************************************************************
*/
static inline void dl_lock_destroy(dl_lock_t* l) { pthread_mutex_destroy(l); }
/*
*********************************************************************************************************
*                                        dl_lock
* Description : Acquire the exclusive platform lock.
* Parameters  : l : [I/O] Platform lock object.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static inline void dl_lock(dl_lock_t* l) { pthread_mutex_lock(l); }
/*
*********************************************************************************************************
*                                        dl_unlock
* Description : Release the exclusive platform lock.
* Parameters  : l : [I/O] Platform lock object.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static inline void dl_unlock(dl_lock_t* l) { pthread_mutex_unlock(l); }
#endif
/*
*********************************************************************************************************
*                                        dl_event_create
* Description : Create the platform's latched, auto-consuming wake event.
* Parameters  : e : [O] Destination for the created event handle.
* Return      : Zero on success; nonzero on resource failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_event_create(dl_event_t* e);
/*
*********************************************************************************************************
*                                        dl_event_destroy
* Description : Release the platform wake-event resources.
* Parameters  : e : [I] Platform event or translated event record.
* Return      : None.
* Notes       : No thread may still be waiting on the event.
*********************************************************************************************************
*/
void dl_event_destroy(dl_event_t e);
/*
*********************************************************************************************************
*                                        dl_event_signal
* Description : Latch a wake signal and notify a waiting worker.
* Parameters  : e : [I] Platform event or translated event record.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void dl_event_signal(dl_event_t e);
/*
*********************************************************************************************************
*                                        dl_event_wait
* Description : Wait for the event signal or a millisecond timeout and consume the signal.
* Parameters  : e : [I] Platform event or translated event record.
*               ms : [I] Relative duration in milliseconds.
* Return      : Zero on wake or timeout; -1 on failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_event_wait(dl_event_t e, uint32_t ms);
/*
*********************************************************************************************************
*                                        dl_thread_start
* Description : Start a native worker with the supplied entry function and context.
* Parameters  : t : [O] Destination for the newly created native thread handle.
*               fn : [I] Native thread entry-point function.
*               context : [I] Application context passed unchanged to the new worker.
* Return      : Zero on success; nonzero on thread creation failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_thread_start(dl_thread_t* t, dl_thread_fn fn, void* context);
/*
*********************************************************************************************************
*                                        dl_thread_join
* Description : Wait for the worker to terminate and release platform thread resources.
* Parameters  : t : [I] Native thread handle.
* Return      : Zero on success; nonzero on failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_thread_join(dl_thread_t t);
/*
*********************************************************************************************************
*                                        dl_thread_is_self
* Description : Check whether the supplied handle belongs to the calling thread.
* Parameters  : t : [I] Native thread handle.
* Return      : Nonzero if it identifies the current thread; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
int dl_thread_is_self(dl_thread_t t);
/*
*********************************************************************************************************
*                                        dl_clock_us
* Description : Read the native monotonic clock in microseconds.
* Parameters  : None.
* Return      : Microsecond timestamp, or zero on clock failure.
* Notes       : None.
*********************************************************************************************************
*/
uint64_t dl_clock_us(void);
#endif
