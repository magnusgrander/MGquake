// conproc_null.cpp -- QHOST console hook stub
//
// conproc.cpp implemented a named-pipe control protocol between the dedicated
// server and the Win32 QHOST front end.  That front end doesn't exist here, so the
// hooks are no-ops; the dedicated server uses stdin/stdout (see sys_sdl.cpp).

#include "quakedef.h"
#include "conproc.h"

void InitConProc (void *hFile, void *heventParent, void *heventChild)
{
	UNUSED (hFile); UNUSED (heventParent); UNUSED (heventChild);
}

void DeinitConProc (void) {}
