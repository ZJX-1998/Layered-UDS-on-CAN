/*
*********************************************************************************************************
*                                        test_dl_exports.c
* Description : Verification of public Windows DLL export names.
*********************************************************************************************************
*/
#include <windows.h>
#include <stdio.h>
/*
*********************************************************************************************************
*                                        main
* Description : Load the adapter DLL and verify the complete public export-name list.
* Parameters  : argc : [I] Number of command-line arguments.
*               argv : [I] Array of command-line argument strings.
* Return      : Zero on success; nonzero on a reported failure.
* Notes       : None.
*********************************************************************************************************
*/
int main(int argc,char** argv)
{
	HMODULE module; // Loaded vendor or adapter module handle.
	unsigned count=0; // Number of public DLL names found by GetProcAddress.
	if(argc!=2)return 1;
	module=LoadLibraryA(argv[1]);if(!module)return 2;
// Verify that export name [I] exists; bytes [I] describes the Win32 argument size but is unused by this test.
#define DL_EXPORT(name, bytes) do { if(!GetProcAddress(module,#name)){fprintf(stderr,"Missing %s\n",#name);FreeLibrary(module);return 3;} count++; } while(0);
#include "dl_exports.inc"
#undef DL_EXPORT
	FreeLibrary(module);printf("PASS %u public DLL names\n",count);return 0;
}
