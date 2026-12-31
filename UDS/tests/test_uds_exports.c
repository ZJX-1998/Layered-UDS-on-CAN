/*
*********************************************************************************************************
*                                        test_uds_exports.c
* Description: Verify runtime lookup of stable public names and ABI dimensions.
*********************************************************************************************************
*/
#include "uds.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
typedef HMODULE module_t;
typedef FARPROC symbol_t;
#define LOAD(path) LoadLibraryExA((path), NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
#define FIND(module, name) GetProcAddress((module), (name))
#define CLOSE FreeLibrary
#else
#include <dlfcn.h>
typedef void* module_t;
typedef void* symbol_t;
#define LOAD(path) dlopen((path), RTLD_NOW | RTLD_LOCAL)
#define FIND(module, name) dlsym((module), (name))
#define CLOSE dlclose
#endif

static const char* const names[] = {
    "uds_get_abi_info",
    "uds_get_abi_layout",
    "uds_manager_init_defaults",
    "uds_client_init_defaults",
    "uds_manager_create",
    "uds_client_create",
    "uds_manager_start",
    "uds_manager_stop",
    "uds_manager_destroy",
    "uds_manager_process",
    "uds_manager_next_deadline_us",
    "uds_manager_wake",
    "uds_manager_clock_us",
    "uds_client_set_timing",
    "uds_client_get_timing",
    "uds_client_set_keep_alive",
    "uds_client_set_session",
    "uds_client_get_status",
    "uds_client_recover",
    "uds_client_request_async",
    "uds_client_wait",
    "uds_client_get_result",
    "uds_client_request",
    "uds_client_cancel",
    "uds_T_Data_confirm",
    "uds_T_DataSOM_indication",
    "uds_T_Data_indication",
    "uds_get_error_string",
    "uds_tp_adapter_create",
    "uds_tp_adapter_get_transport",
    "uds_tp_adapter_attach",
    "uds_tp_adapter_bind",
    "uds_tp_adapter_destroy",
    "uds_tp_wake_worker",
    "uds_tp_N_USData_confirm",
    "uds_tp_N_USData_indication",
    "uds_tp_N_USData_FF_indication",
};

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); result=EXIT_FAILURE; goto done; } } while (0)

int main(int argc,char** argv)
{
    typedef uds_status_t (UDS_CALL *abi_fn)(struct uds_abi_info_t*,uint32_t);
    typedef uds_status_t (UDS_CALL *layout_fn)(uint32_t,struct uds_abi_layout_t*,uint32_t);
    static const size_t sizes[] = {
        sizeof(struct uds_manager_config_t),sizeof(struct uds_transport_t),
        sizeof(struct uds_timing_t),sizeof(struct uds_client_config_t),
        sizeof(struct uds_request_options_t),sizeof(struct uds_result_t),
        sizeof(struct uds_client_status_t)
    };
    static const uint32_t member_counts[] = {4,5,17,6,3,8,10};
    struct uds_abi_info_t abi;
    struct uds_abi_layout_t layout;
    module_t module;
    symbol_t symbol;
    abi_fn get_abi;
    layout_fn get_layout;
    uint32_t i,j;
    int result=EXIT_SUCCESS;

    if(argc!=2){fputs("Usage: test_uds_exports <UDS library path>\n",stderr);return EXIT_FAILURE;}
    module=LOAD(argv[1]);
    if(!module){fputs("Unable to load UDS library.\n",stderr);return EXIT_FAILURE;}
    for(i=0;i<sizeof(names)/sizeof(names[0]);++i){
        if(!FIND(module,names[i])){
            fprintf(stderr,"Missing UDS export: %s\n",names[i]);
            result=EXIT_FAILURE;goto done;
        }
    }
    CHECK(sizeof(symbol)==sizeof(get_abi) && sizeof(symbol)==sizeof(get_layout));
    symbol=FIND(module,"uds_get_abi_info");memcpy(&get_abi,&symbol,sizeof(get_abi));
    symbol=FIND(module,"uds_get_abi_layout");memcpy(&get_layout,&symbol,sizeof(get_layout));
    CHECK(get_abi(NULL,0)==UDS_E_INVALID);
    CHECK(get_abi(&abi,(uint32_t)sizeof(abi)-1u)==UDS_E_INVALID);
    CHECK(get_abi(&abi,(uint32_t)sizeof(abi))==UDS_OK);
    CHECK(abi.abi_version==UDS_ABI_VERSION && abi.pointer_size==sizeof(void*));
    CHECK(abi.max_clients==UDS_MAX_CLIENTS && abi.max_functional==UDS_MAX_FUNCTIONAL);
    CHECK(abi.manager_config_size==sizes[0] && abi.transport_size==sizes[1] &&
          abi.timing_size==sizes[2] && abi.client_config_size==sizes[3] &&
          abi.request_options_size==sizes[4] && abi.result_size==sizes[5] &&
          abi.client_status_size==sizes[6]);
    CHECK(get_layout(0,NULL,0)==UDS_E_INVALID);
    CHECK(get_layout(0,&layout,(uint32_t)sizeof(layout)-1u)==UDS_E_INVALID);
    for(i=0;i<sizeof(sizes)/sizeof(sizes[0]);++i){
        CHECK(get_layout(i,&layout,(uint32_t)sizeof(layout))==UDS_OK);
        CHECK(layout.size==sizes[i] && layout.alignment!=0 &&
              layout.count==member_counts[i] && layout.count<=UDS_ABI_MAX_MEMBERS);
        for(j=0;j<layout.count;++j){
            CHECK(layout.member_size[j]>0 && layout.offset[j]<layout.size &&
                  layout.member_size[j]<=layout.size-layout.offset[j]);
            if(j)CHECK(layout.offset[j]>=layout.offset[j-1]+layout.member_size[j-1]);
        }
    }
    CHECK(get_layout(UINT32_MAX,&layout,(uint32_t)sizeof(layout))==UDS_E_INVALID);
    printf("PASS %u public UDS names and seven ABI layouts (%u-bit)\n",
           (unsigned)(sizeof(names)/sizeof(names[0])),(unsigned)(abi.pointer_size*8u));
done:
    CLOSE(module);
    return result;
}
