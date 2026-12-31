/*
*********************************************************************************************************
*                                        tp_lock.h
* Description: Platform synchronization types and critical-section interface.
*********************************************************************************************************
*/
#ifndef TP_LOCK_H
// Include guard for this header.
#define TP_LOCK_H

#include <stdint.h>
typedef uintptr_t tp_cpu_status_t; // Saved CPU critical-section status, wide enough for a native pointer.

#ifdef ISO_TP_MCU
#include "iso_tp_mcu_port.h"
typedef struct { uint8_t reserved /* Reserved field; zero unless used as a private reservation flag. */; } tp_lock_t /* Platform-specific manager synchronization storage. */;
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
// Exclude rarely used Windows header declarations.
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef SRWLOCK tp_lock_t; // Platform-specific manager synchronization storage.
#else
#include <pthread.h>
typedef pthread_mutex_t tp_lock_t; // Platform-specific manager synchronization storage.
#endif

#ifdef __cplusplus
extern "C" {
#endif
//One lock per manager; no business callback is executed in the critical section.
/*
*********************************************************************************************************
*                                        tp_lock_init
* Description: Initialize the platform-specific manager synchronization primitive.
* Parameters : lock : [I/O] Platform synchronization object.
* Return     : Zero on success; POSIX mutex initialization error otherwise.
* Notes      : None.
*********************************************************************************************************
*/
int tp_lock_init(tp_lock_t* lock);
/*
*********************************************************************************************************
*                                        tp_lock_destroy
* Description: Release resources associated with the platform synchronization primitive.
* Parameters : lock : [I/O] Platform synchronization object.
* Return     : None.
* Notes      : No thread may hold or wait on the lock.
*********************************************************************************************************
*/
void tp_lock_destroy(tp_lock_t* lock);
/*
*********************************************************************************************************
*                                        tp_lock_enter
* Description: Enter the manager critical section.
* Parameters : lock : [I/O] Platform synchronization object.
* Return     : Saved CPU status on MCU; zero on desktop platforms.
* Notes      : None.
*********************************************************************************************************
*/
tp_cpu_status_t tp_lock_enter(tp_lock_t* lock);
/*
*********************************************************************************************************
*                                        tp_lock_exit
* Description: Leave the critical section and restore the platform synchronization state.
* Parameters : lock : [I/O] Platform synchronization object.
*              lock_state : [I] CPU status returned when entering the critical section.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
void tp_lock_exit(tp_lock_t* lock, tp_cpu_status_t lock_state);

#ifdef __cplusplus
}
#endif
#endif
