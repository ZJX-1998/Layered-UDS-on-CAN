/*
*********************************************************************************************************
*                                        kvaser_api.h
* Description : CANlib API table. The vendor SDK supplies all native declarations.
*********************************************************************************************************
*/
#ifndef DL_KVASER_API_H
#define DL_KVASER_API_H
#include "dl_platform.h"
#include "canlib.h"

struct kvaser_api_t {
    void (CANLIBAPI *initialize)(void);
    canStatus (CANLIBAPI *unload)(void);
    canStatus (CANLIBAPI *get_count)(int*);
    canStatus (CANLIBAPI *get_data)(int, int, void*, size_t);
    canHandle (CANLIBAPI *open)(int, int);
    canStatus (CANLIBAPI *close)(canHandle);
    canStatus (CANLIBAPI *set_params)(canHandle, long, unsigned int, unsigned int, unsigned int, unsigned int, unsigned int);
    canStatus (CANLIBAPI *get_params)(canHandle, long*, unsigned int*, unsigned int*, unsigned int*, unsigned int*, unsigned int*);
    canStatus (CANLIBAPI *set_params_fd)(canHandle, long, unsigned int, unsigned int, unsigned int);
    canStatus (CANLIBAPI *get_params_fd)(canHandle, long*, unsigned int*, unsigned int*, unsigned int*);
    canStatus (CANLIBAPI *set_output)(canHandle, unsigned int);
    canStatus (CANLIBAPI *ioctl)(canHandle, unsigned int, void*, unsigned int);
    canStatus (CANLIBAPI *bus_on)(canHandle);
    canStatus (CANLIBAPI *bus_off)(canHandle);
    canStatus (CANLIBAPI *write)(canHandle, long, void*, unsigned int, unsigned int);
    canStatus (CANLIBAPI *read)(canHandle, long*, void*, unsigned int*, unsigned int*, unsigned long*);
    canStatus (CANLIBAPI *read_status)(canHandle, unsigned long*);
    canStatus (CANLIBAPI *error_text)(canStatus, char*, unsigned int);
};

extern struct kvaser_api_t kvaser;
int kvaser_load(void);
canStatus kvaser_unload(void);
#endif
