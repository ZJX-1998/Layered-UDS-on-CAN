/*
*********************************************************************************************************
*                                        dl_platform.c
* Description : Windows and POSIX implementations of driver loading, synchronization and monotonic time.
*********************************************************************************************************
*/
#include "dl_platform.h"
#include <stdlib.h>
#ifdef _WIN32
#include <wchar.h>
//Prefer the adapter DLL directory for vendor libraries; fall back to safe Windows default directories only if absent.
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
HMODULE dl_load_driver(const wchar_t* name)
{
	HMODULE self; // Native module handle of the current adapter DLL.
	// path: Absolute DLL path assembled from the adapter's directory.
	// slash: Pointer to the last Windows path separator.
	wchar_t path[4096], *slash;
	// n: Length returned by GetModuleFileNameW, in wide characters.
	// attr: Native file attributes or POSIX condition-variable attributes.
	// error: Native Windows error from the file-attribute query.
	DWORD n, attr, error;
	// prefix: Length of the adapter directory prefix in wide characters.
	// len: Length of the requested DLL filename in wide characters.
	size_t prefix, len = wcslen(name);
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
		GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(uintptr_t)&dl_load_driver, &self)) return NULL;
	n = GetModuleFileNameW(self, path, (DWORD)(sizeof(path)/sizeof(path[0])));
	if (!n || n >= sizeof(path)/sizeof(path[0])) return NULL;
	slash = wcsrchr(path, L'\\');
	if (!slash) return NULL;
	prefix = (size_t)(slash + 1 - path);
	if (prefix + len >= sizeof(path)/sizeof(path[0])) return NULL;
	wmemcpy(path + prefix, name, len + 1);
	attr = GetFileAttributesW(path);
	if (attr != INVALID_FILE_ATTRIBUTES)
		return LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	error = GetLastError();
	if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return NULL;
	return LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}
/*
*********************************************************************************************************
*                                        dl_event_create
* Description : Create the platform's latched, auto-consuming wake event.
* Parameters  : e : [O] Destination for the created event handle.
* Return      : Zero on success; nonzero on resource failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_event_create(dl_event_t* e) { *e = CreateEventW(NULL, FALSE, FALSE, NULL); return *e ? 0 : -1; }
/*
*********************************************************************************************************
*                                        dl_event_destroy
* Description : Release the platform wake-event resources.
* Parameters  : e : [I] Platform event or translated event record.
* Return      : None.
* Notes       : No thread may still be waiting on the event.
*********************************************************************************************************
*/
void dl_event_destroy(dl_event_t e) { CloseHandle(e); }
/*
*********************************************************************************************************
*                                        dl_event_signal
* Description : Latch a wake signal and notify a waiting worker.
* Parameters  : e : [I] Platform event or translated event record.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void dl_event_signal(dl_event_t e) { SetEvent(e); }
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
int dl_event_wait(dl_event_t e, uint32_t ms)
{
	DWORD r = WaitForSingleObject(e, ms); // Wait result or callback result value.
	return r == WAIT_OBJECT_0 || r == WAIT_TIMEOUT ? 0 : -1;
}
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
int dl_thread_start(dl_thread_t* t, dl_thread_fn fn, void* context)
{
	*t = (HANDLE)_beginthreadex(NULL, 0, fn, context, 0, NULL);
	return *t ? 0 : -1;
}
/*
*********************************************************************************************************
*                                        dl_thread_join
* Description : Wait for the worker to terminate and release platform thread resources.
* Parameters  : t : [I] Native thread handle.
* Return      : Zero on success; nonzero on failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_thread_join(dl_thread_t t)
{
	if (WaitForSingleObject(t, INFINITE) != WAIT_OBJECT_0) return -1;
	CloseHandle(t);
	return 0;
}
/*
*********************************************************************************************************
*                                        dl_thread_is_self
* Description : Check whether the supplied handle belongs to the calling thread.
* Parameters  : t : [I] Native thread handle.
* Return      : Nonzero if it identifies the current thread; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
int dl_thread_is_self(dl_thread_t t) { return GetThreadId(t) == GetCurrentThreadId(); }
/*
*********************************************************************************************************
*                                        dl_clock_us
* Description : Read the native monotonic clock in microseconds.
* Parameters  : None.
* Return      : Microsecond timestamp, or zero on clock failure.
* Notes       : None.
*********************************************************************************************************
*/
uint64_t dl_clock_us(void)
{
	// now: Current monotonic clock sample in microseconds.
	// freq: Windows performance-counter frequency.
	LARGE_INTEGER now, freq;
	// n: Unsigned performance-counter tick value.
	// f: Unsigned performance-counter frequency in ticks per second.
	uint64_t n, f;
	if (!QueryPerformanceCounter(&now) || !QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) return 0;
	n = (uint64_t)now.QuadPart; f = (uint64_t)freq.QuadPart;
	return (n / f) * 1000000u + (n % f) * 1000000u / f;
}
#else
#include <errno.h>
/*
*********************************************************************************************************
*                                        dl_event_create
* Description : Create the platform's latched, auto-consuming wake event.
* Parameters  : e : [O] Destination for the created event handle.
* Return      : Zero on success; nonzero on resource failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_event_create(dl_event_t* e)
{
	pthread_condattr_t attr; // Native file attributes or POSIX condition-variable attributes.
	*e = calloc(1, sizeof(**e));
	if (!*e) return -1;
	if (pthread_mutex_init(&(*e)->lock, NULL)) goto free_event;
	if (pthread_condattr_init(&attr)) goto free_mutex;
	if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) ||
		pthread_cond_init(&(*e)->cond, &attr)) {
		pthread_condattr_destroy(&attr); goto free_mutex;
	}
	pthread_condattr_destroy(&attr);
	return 0;
free_mutex:
	pthread_mutex_destroy(&(*e)->lock);
free_event:
	free(*e); *e = NULL; return -1;
}
/*
*********************************************************************************************************
*                                        dl_event_destroy
* Description : Release the platform wake-event resources.
* Parameters  : e : [I] Platform event or translated event record.
* Return      : None.
* Notes       : No thread may still be waiting on the event.
*********************************************************************************************************
*/
void dl_event_destroy(dl_event_t e) { pthread_cond_destroy(&e->cond); pthread_mutex_destroy(&e->lock); free(e); }
/*
*********************************************************************************************************
*                                        dl_event_signal
* Description : Latch a wake signal and notify a waiting worker.
* Parameters  : e : [I] Platform event or translated event record.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
void dl_event_signal(dl_event_t e)
{
	pthread_mutex_lock(&e->lock); e->signalled = 1;
	pthread_cond_signal(&e->cond); pthread_mutex_unlock(&e->lock);
}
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
int dl_event_wait(dl_event_t e, uint32_t ms)
{
	struct timespec ts; // POSIX timespec for the monotonic clock or timed wait.
	int rc = 0; // Status returned by the current API or native operation.
	clock_gettime(CLOCK_MONOTONIC, &ts);
	ts.tv_sec += ms / 1000;
	ts.tv_nsec += (long)(ms % 1000) * 1000000L;
	if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
	pthread_mutex_lock(&e->lock);
	while (!e->signalled && !rc) rc = pthread_cond_timedwait(&e->cond, &e->lock, &ts);
	e->signalled = 0; pthread_mutex_unlock(&e->lock);
	return rc == 0 || rc == ETIMEDOUT ? 0 : -1;
}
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
int dl_thread_start(dl_thread_t* t, dl_thread_fn fn, void* context) { return pthread_create(t, NULL, fn, context); }
/*
*********************************************************************************************************
*                                        dl_thread_join
* Description : Wait for the worker to terminate and release platform thread resources.
* Parameters  : t : [I] Native thread handle.
* Return      : Zero on success; nonzero on failure.
* Notes       : None.
*********************************************************************************************************
*/
int dl_thread_join(dl_thread_t t) { return pthread_join(t, NULL); }
/*
*********************************************************************************************************
*                                        dl_thread_is_self
* Description : Check whether the supplied handle belongs to the calling thread.
* Parameters  : t : [I] Native thread handle.
* Return      : Nonzero if it identifies the current thread; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
int dl_thread_is_self(dl_thread_t t) { return pthread_equal(t, pthread_self()); }
/*
*********************************************************************************************************
*                                        dl_clock_us
* Description : Read the native monotonic clock in microseconds.
* Parameters  : None.
* Return      : Microsecond timestamp, or zero on clock failure.
* Notes       : None.
*********************************************************************************************************
*/
uint64_t dl_clock_us(void)
{
	struct timespec ts; // POSIX timespec for the monotonic clock or timed wait.
	if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0;
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
#endif
