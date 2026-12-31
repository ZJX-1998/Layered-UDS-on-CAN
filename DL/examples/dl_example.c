/*
*********************************************************************************************************
*                                        dl_example.c
* Description : Runtime-loaded DLL device enumeration example.
*********************************************************************************************************
*/
//Select the DL DLL by command line using the same executable; no vendor import libraries are required.
#include <windows.h>
#include <errno.h>
#include "Data_Link.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/*
*********************************************************************************************************
*                                        main
* Description : Load a DL adapter DLL, check its ABI and enumerate physical channels.
* Parameters  : argc : [I] Number of command-line arguments.
*               argv : [I] Array of command-line argument strings.
* Return      : Zero on success; nonzero on a reported failure.
* Notes       : None.
*********************************************************************************************************
*/
int main(int argc, char** argv)
{
	HMODULE dll; // Dynamically loaded DL adapter module.
	struct DL_Capabilities caps; // Backend capability information.
	struct DL_AbiInfo abi; // DL ABI layout and capacity information.
	// selector: Manual vendor device selection for enumeration.
	// selected: Optional pointer to the manual device selector.
	struct DL_DeviceSelector selector, *selected=NULL;
	struct DL_ChannelInfo* channels=NULL; // Dynamically allocated physical channel enumeration results.
	// count: Number of available, queued or processed items.
	// status: Native driver status, queried channel status or current error code.
	// result: Operation result or test process exit status.
	uint32_t count=0, status=0, result=1;
	dl_status_t rc; // DL operation status.
	/*
	*********************************************************************************************************
	*                                        get_abi
	* Description : Resolve and call the DL binary ABI query.
	* Parameters  : info : [O] ABI information.
	*               size : [I] ABI buffer capacity in bytes.
	* Return      : DL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (DL_CALL *get_abi)(struct DL_AbiInfo*,size_t);
	/*
	*********************************************************************************************************
	*                                        get_caps
	* Description : Resolve and call the device capability query.
	* Parameters  : caps : [O] Backend capability record.
	* Return      : DL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (DL_CALL *get_caps)(struct DL_Capabilities*);
	/*
	*********************************************************************************************************
	*                                        enumerate
	* Description : Resolve and call physical device enumeration.
	* Parameters  : selector : [I] Optional device selector.
	*               out : [O] Channel array or NULL.
	*               capacity : [I] Available record count.
	*               count : [O] Required or returned record count.
	*               status : [O] Driver status.
	* Return      : DL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (DL_CALL *enumerate)(const struct DL_DeviceSelector*,struct DL_ChannelInfo*,uint32_t,uint32_t*,uint32_t*);
	/*
	*********************************************************************************************************
	*                                        shutdown
	* Description : Resolve and call the backend shutdown function.
	* Parameters  : None.
	* Return      : DL status.
	* Notes       : Function pointer; argument labels describe the declared parameter order.
	*********************************************************************************************************
	*/
	dl_status_t (DL_CALL *shutdown)(void);
	if(argc!=2&&argc!=4){puts("Usage: dl_example.exe <full DLL path> [device_type device_index]");return 1;}
	// end: Numeric conversion end pointer or bounded test deadline.
	// type: Manual vendor device type parsed from the command line.
	// index: Manual device index parsed from the command line.
	if(argc==4){
        char* end;
        unsigned long type,index;
        errno=0;
        type=strtoul(argv[2],&end,0);
        if(errno==ERANGE||end==argv[2]||*end||(argv[2][0]<'0'||argv[2][0]>'9')||(uint64_t)type>UINT32_MAX){
            fputs("Invalid device type.\n",stderr);return 1;
        }
        errno=0;
        index=strtoul(argv[3],&end,0);
        if(errno==ERANGE||end==argv[3]||*end||(argv[3][0]<'0'||argv[3][0]>'9')||(uint64_t)index>UINT32_MAX){
            fputs("Invalid device index.\n",stderr);return 1;
        }
        selector.device_type=(uint32_t)type;selector.device_index=(uint32_t)index;selected=&selector;
    }
	dll=LoadLibraryExA(argv[1],NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if(!dll){fprintf(stderr,"LoadLibrary failed: %lu\n",GetLastError());return 1;}
// Resolve export name [I] from the selected DLL and store the native procedure address f in pointer ptr [O].
#define LOAD(ptr,name) do { FARPROC f=GetProcAddress(dll,name); if(!f)goto done; memcpy(&ptr,&f,sizeof(f)); } while(0)
	LOAD(get_abi,"DL_GetAbiInfo");LOAD(get_caps,"DL_GetCapabilities");
	LOAD(enumerate,"DL_EnumerateChannels");LOAD(shutdown,"DL_Shutdown");
#undef LOAD
	if(get_abi(&abi,sizeof(abi))!=DL_OK||abi.abi_version!=DL_ABI_VERSION||abi.pointer_size!=sizeof(void*)||
		abi.channel_info_size!=sizeof(struct DL_ChannelInfo)||abi.capabilities_size!=sizeof(caps)||
		abi.device_selector_size!=sizeof(selector)||get_caps(&caps)!=DL_OK)goto done;
	printf("%s capabilities: 0x%08X\n",caps.backend_name,caps.flags);
	rc=enumerate(selected,NULL,0,&count,&status);
	if(rc!=DL_OK){fprintf(stderr,"Enumeration failed: DL=%d driver=0x%08X\n",rc,status);goto shutdown_driver;}
	if(count>4096u){fputs("Invalid channel count.\n",stderr);goto shutdown_driver;}
	if(count){
		uint32_t capacity=count; // Allocated output buffer capacity in elements or bytes as specified by the API.
		channels=calloc(count,sizeof(*channels));if(!channels)goto shutdown_driver;
		rc=enumerate(selected,channels,capacity,&count,&status);
		if(rc!=DL_OK){fprintf(stderr,"Enumeration failed: DL=%d driver=0x%08X\n",rc,status);goto shutdown_driver;}
		if(count>capacity){fputs("Channel list changed during enumeration.\n",stderr);goto shutdown_driver;}
		for(uint32_t i /* Current loop or array index. */=0;i<count;i++)printf("%u: id=0x%llX %s %s serial=%s caps=0x%08X condition=%u\n",
			i+1,(unsigned long long)channels[i].channel_id,channels[i].device_name,channels[i].channel_name,
			channels[i].serial_number,channels[i].capabilities,channels[i].channel_condition);
	}else puts("No CAN channels found.");
	result=0;
shutdown_driver:
	if(shutdown()!=DL_OK){fprintf(stderr,"Driver shutdown failed; DLL remains loaded until process exit.\n");free(channels);return 1;}
done:
	free(channels);FreeLibrary(dll);return (int)result;
}
