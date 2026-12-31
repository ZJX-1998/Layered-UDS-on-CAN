/*
*********************************************************************************************************
*                                        test_dll_exports.c
* Description: Regression test: Dll exports.
*********************************************************************************************************
*/
//Windows DLL export integration check: verify stable names for GetProcAddress.
//The linked test_public_api separately exercises actual calls through the import library.
#include <windows.h>
#include <stdio.h>

/*
*********************************************************************************************************
*                                        main
* Description: Load the specified DLL and verify all expected export names.
* Parameters : argc : [I] Number of command-line arguments.
*              argv : [I] Command-line argument strings.
* Return     : Zero on successful completion; nonzero on reported failure.
* Notes      : None.
*********************************************************************************************************
*/
int main(int argc, char** argv)
{
	HMODULE module; // Loaded Windows DLL module handle.
	unsigned int count = 0; // Number of items, channels, exports or operations under consideration.
	if (argc != 2)
		return 1;
	module = LoadLibraryA(argv[1]);
	if (!module)
	{
		fprintf(stderr, "LoadLibrary failed: %lu\n", (unsigned long)GetLastError());
		return 2;
	}
// Declare or verify exported function name [I] and its Win32 stack-byte count bytes [I].
#define TP_EXPORT(name, bytes) \
	if (!GetProcAddress(module, #name)) { \
		fprintf(stderr, "Missing export: %s\n", #name); FreeLibrary(module); return 3; \
	} else { count++; }
#include "tp_exports.inc"
#undef TP_EXPORT
	FreeLibrary(module);
	printf("PASS %u undecorated Windows DLL export names\n", count);
	return 0;
}
