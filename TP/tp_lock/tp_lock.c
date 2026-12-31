/*
*********************************************************************************************************
*                                        tp_lock.c
* Description: Platform synchronization implementation for MCU, Windows and POSIX targets.
*********************************************************************************************************
*/
#include "tp_lock.h"

/*
*********************************************************************************************************
*                                        tp_lock_init
* Description: Initialize the platform-specific manager synchronization primitive.
* Parameters : lock : [I/O] Platform synchronization object.
* Return     : Zero on success; POSIX mutex initialization error otherwise.
* Notes      : None.
*********************************************************************************************************
*/
int tp_lock_init(tp_lock_t* lock)
{
#ifdef ISO_TP_MCU
	(void)lock;
	return 0;
#elif defined(_WIN32)
	InitializeSRWLock(lock);
	return 0;
#else
	return pthread_mutex_init(lock, 0);
#endif
}

/*
*********************************************************************************************************
*                                        tp_lock_destroy
* Description: Release resources associated with the platform synchronization primitive.
* Parameters : lock : [I/O] Platform synchronization object.
* Return     : None.
* Notes      : No thread may hold or wait on the lock.
*********************************************************************************************************
*/
void tp_lock_destroy(tp_lock_t* lock)
{
#if defined(ISO_TP_MCU) || defined(_WIN32)
	(void)lock;
#else
	(void)pthread_mutex_destroy(lock);
#endif
}

/*
*********************************************************************************************************
*                                        tp_lock_enter
* Description: Enter the manager critical section.
* Parameters : lock : [I/O] Platform synchronization object.
* Return     : Saved CPU status on MCU; zero on desktop platforms.
* Notes      : None.
*********************************************************************************************************
*/
tp_cpu_status_t tp_lock_enter(tp_lock_t* lock)
{
#ifdef ISO_TP_MCU
	(void)lock;
	return tp_port_enter_critical();
#elif defined(_WIN32)
	AcquireSRWLockExclusive(lock);
	return 0;
#else
	pthread_mutex_lock(lock);
	return 0;
#endif
}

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
void tp_lock_exit(tp_lock_t* lock, tp_cpu_status_t lock_state)
{
#ifdef ISO_TP_MCU
	(void)lock;
	tp_port_exit_critical(lock_state);
#elif defined(_WIN32)
	(void)lock_state;
	ReleaseSRWLockExclusive(lock);
#else
	(void)lock_state;
	pthread_mutex_unlock(lock);
#endif
}
