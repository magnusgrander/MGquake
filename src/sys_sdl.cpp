// sys_sdl.cpp -- SDL2 system interface code
//
// Replacement for sys_win.cpp.  Provides file IO, timing, error handling, the
// dedicated-server console and main().

#include "quakedef.h"
#include "winquake.h"
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

#define MINIMUM_WIN_MEMORY		0x1000000
#define MAXIMUM_WIN_MEMORY		0x4000000

#define CONSOLE_ERROR_TIMEOUT	60.0	// # of seconds to wait on Sys_Error running
										//  dedicated before exiting
#define PAUSE_SLEEP				50		// sleep time on pause or minimization
#define NOT_FOCUS_SLEEP			20		// sleep time when not focus

bool		isDedicated;
static bool	sc_return_on_enter = false;

void MaskExceptions (void);
void Sys_InitFloatTime (void);
void Sys_PushFPCW_SetHigh (void);
void Sys_PopFPCW (void);

volatile int sys_checksum;

/*
================
Sys_PageIn
================
*/
void Sys_PageIn (void *ptr, int size)
{
	byte	*x;
	int		m, n;

	// touch all the memory to make sure it's resident
	x = (byte *) ptr;

	for (n = 0; n < 4; n++)
	{
		for (m = 0; m < (size - 16 * 0x1000); m += 4)
		{
			sys_checksum += *(int *) &x[m];
			sys_checksum += *(int *) &x[m + 16 * 0x1000];
		}
	}
}


/*
===============================================================================

FILE IO

===============================================================================
*/

typedef struct sys_handle_s
{
	int num;
	FILE *file;
	struct sys_handle_s *next;
} sys_handle_t;

sys_handle_t *active_handles = NULL;
int num_handles = 1;

sys_handle_t *findhandle (int hnum)
{
	// search for a match
	for (sys_handle_t *h = active_handles; h; h = h->next)
	{
		if (h->num == hnum)
		{
			// got it
			return h;
		}
	}

	// no match
	Sys_Error ("findhandle: could not find handle for num %i\n", hnum);
	return NULL;
}


sys_handle_t *findhandle (void)
{
	sys_handle_t *h;

	// search for an unused one
	for (h = active_handles; h; h = h->next)
	{
		if (!h->file)
		{
			// unused
			Con_DPrintf ("Used handle %i\n", h->num);
			return h;
		}
	}

	// alloc a new handle
	h = (sys_handle_t *) Heap_QMalloc (sizeof (sys_handle_t));

	if (!h)
	{
		Sys_Error ("findhandle: failed to alloc a file handle");
		return NULL;
	}

	// link it in
	h->next = active_handles;
	active_handles = h;

	Con_DPrintf ("Allocated %i handles\n", num_handles);

	// fill in props
	h->file = NULL;
	h->num = num_handles++;

	// return the handle we got
	return h;
}


/*
================
filelength
================
*/
int filelength (FILE *f)
{
	int		pos;
	int		end;

	pos = ftell (f);
	fseek (f, 0, SEEK_END);
	end = ftell (f);
	fseek (f, pos, SEEK_SET);

	return end;
}

int Sys_FileOpenRead (char *path, int *hndl)
{
	int		retval;
	sys_handle_t *h;

	h = findhandle ();

	h->file = fopen (path, "rb");

	if (!h->file)
	{
		*hndl = -1;
		retval = -1;
	}
	else
	{
		*hndl = h->num;
		retval = filelength (h->file);
	}

	return retval;
}

// Read-only FILE over a memory block. The block must stay valid until fclose().
FILE *Sys_MemoryFile (const void *data, int size)
{
	if (size <= 0)
		return tmpfile ();   // fmemopen() rejects an empty buffer

#ifdef _WIN32
	// no fmemopen() on Windows: copy the data into an anonymous temporary file
	FILE *f = tmpfile ();

	if (f)
	{
		fwrite (data, 1, size, f);
		rewind (f);
	}
	return f;
#else
	return fmemopen (const_cast<void *> (data), size, "rb");
#endif
}

// Handle version of Sys_MemoryFile, used by the file-handle based COM_ functions
int Sys_FileOpenMemory (const void *data, int size, int *hndl)
{
	sys_handle_t *h = findhandle ();

	h->file = Sys_MemoryFile (data, size);

	if (!h->file)
	{
		*hndl = -1;
		return -1;
	}

	*hndl = h->num;
	return size;
}

int Sys_FileOpenWrite (char *path)
{
	sys_handle_t *h;

	h = findhandle ();

	h->file = fopen (path, "wb");

	if (!h->file)
		Sys_Error ("Error opening %s: %s", path, strerror (errno));

	return h->num;
}

void Sys_FileClose (int handle)
{
	sys_handle_t *h = findhandle (handle);

	// prevent double-close
	if (h->file)
	{
		// null it as well so that it becomes valid for a future findhandle ()
		fclose (h->file);
		h->file = NULL;
	}
}

void Sys_FileSeek (int handle, int position)
{
	sys_handle_t *h = findhandle (handle);

	if (!h->file)
	{
		Sys_Error ("Sys_FileSeek: file not open");
		return;
	}

	fseek (h->file, position, SEEK_SET);
}

int Sys_FileRead (int handle, void *dest, int count)
{
	int x;
	sys_handle_t *h = findhandle (handle);

	if (!h->file)
	{
		Sys_Error ("Sys_FileRead: file not open");
		return -1;
	}

	x = fread (dest, 1, count, h->file);
	return x;
}

int Sys_FileWrite (int handle, void *data, int count)
{
	int x;
	sys_handle_t *h = findhandle (handle);

	if (!h->file)
	{
		Sys_Error ("Sys_FileWrite: file not open");
		return -1;
	}

	x = fwrite (data, 1, count, h->file);
	return x;
}


int Sys_FileTime (char *path)
{
	FILE	*f;
	int		retval;

	f = fopen (path, "rb");

	if (f)
	{
		fclose (f);
		retval = 1;
	}
	else
	{
		retval = -1;
	}

	return retval;
}

void Sys_mkdir (char *path)
{
	char fullpath[1024];

	sprintf (fullpath, "%s/%s", com_gamedir, path);

	// single level only, same as the Win32 call it replaces
	mkdir (fullpath, 0755);
}


/*
===============================================================================

SYSTEM IO

===============================================================================
*/

void Sys_MakeCodeWriteable (unsigned long startaddr, unsigned long length)
{
	// no-op on the platforms we target; pages are RWX by default
	UNUSED (startaddr);
	UNUSED (length);
}


void Sys_SetFPCW (void)
{
}

void Sys_PushFPCW_SetHigh (void)
{
}

void Sys_PopFPCW (void)
{
}

void MaskExceptions (void)
{
}

void Sys_LowFPPrecision (void)
{
}

void Sys_HighFPPrecision (void)
{
}


/*
================
Sys_Init
================
*/
void Sys_Init (void)
{
	MaskExceptions ();
	Sys_SetFPCW ();
	Sys_InitFloatTime ();
}


void Sys_Error (char *error, ...)
{
	va_list		argptr;
	char		text[1024];
	static int	in_sys_error0 = 0;
	static int	in_sys_error1 = 0;
	static int	in_sys_error2 = 0;

	va_start (argptr, error);
	vsnprintf (text, sizeof (text), error, argptr);
	va_end (argptr);

	fprintf (stderr, "ERROR: %s\n", text);
	fflush (stderr);

	if (isDedicated)
	{
		double starttime = Sys_FloatTime ();

		sc_return_on_enter = true;	// so Enter will get us out of here

		// give a remote console a chance to notice
		while (!Sys_ConsoleInput () && ((Sys_FloatTime () - starttime) < CONSOLE_ERROR_TIMEOUT))
		{
		}
	}
	else
	{
		// if a window is up, show it as a message box so the message is readable
		if ((!in_sys_error0) && vid_initialized)
		{
			in_sys_error0 = 1;
			IN_DeactivateMouse ();
			SDL_ShowSimpleMessageBox (SDL_MESSAGEBOX_ERROR, "Quake Error", text, NULL);
		}
	}

	if (!in_sys_error1)
	{
		in_sys_error1 = 1;
		Host_Shutdown ();
	}

	if (!in_sys_error2)
	{
		in_sys_error2 = 1;
	}

	SDL_Quit ();
	exit (1);
}

void Sys_Printf (char *fmt, ...)
{
	va_list		argptr;
	char		text[1024];

	va_start (argptr, fmt);
	vsnprintf (text, sizeof (text), fmt, argptr);
	va_end (argptr);

	// on this platform there's no separate Win32 debugger console: the engine's own
	// console is the only output, so mirror everything to stdout as well (which the
	// Win32 build did when launched from a shell).
	fputs (text, stdout);
	fflush (stdout);
}

void Sys_Quit (void)
{
	Host_Shutdown ();
	SDL_Quit ();
	exit (0);
}


/*
================
Sys_FloatTime
================
*/
double Sys_FloatTime (void)
{
	static double		curtime = 0.0;
	static double		lastcurtime = 0.0;
	static int			sametimecount;
	static Uint64		oldtime;
	static bool			first = true;

	Uint64 temp = SDL_GetPerformanceCounter ();

	if (first)
	{
		oldtime = temp;
		first = false;
	}
	else if (temp != oldtime)
	{
		// SDL's counter is monotonic; convert the delta to seconds
		curtime += (double) (temp - oldtime) / (double) SDL_GetPerformanceFrequency ();
		oldtime = temp;

		if (curtime == lastcurtime)
		{
			sametimecount++;

			if (sametimecount > 100000)
			{
				curtime += 1.0;
				sametimecount = 0;
			}
		}
		else
		{
			sametimecount = 0;
		}

		lastcurtime = curtime;
	}

	return curtime;
}


/*
================
Sys_InitFloatTime
================
*/
void Sys_InitFloatTime (void)
{
	int		j;

	Sys_FloatTime ();

	j = COM_CheckParm ("-starttime");

	if (j)
	{
		// nothing to do here - the time base is fixed now; the command line
		// parameter is honoured by starting the counter below on request
	}
}


/*
================
Sys_ConsoleInput

Dedicated server console input, driven from stdin.
================
*/
char *Sys_ConsoleInput (void)
{
	static char	text[256];
	static int	len;
	int			ch;

	if (!isDedicated)
		return NULL;

	while ((ch = fgetc (stdin)) != EOF)
	{
		if (ch == '\n' || ch == '\r')
		{
			if (len)
			{
				text[len] = 0;
				len = 0;
				return text;
			}
			else if (sc_return_on_enter)
			{
				// special case to allow exiting from the error handler on Enter
				text[0] = '\r';
				len = 0;
				return text;
			}

			continue;
		}

		if (ch == 8 || ch == 127)
		{
			if (len) len--;
			continue;
		}

		if (ch >= ' ')
		{
			text[len] = ch;
			len = (len + 1) & 0xff;
		}
	}

	return NULL;
}

void Sys_Sleep (void)
{
	SDL_Delay (1);
}


void Sys_MSleep (int ms)
{
	if (ms > 0) SDL_Delay (ms);
}


void Sys_SendKeyEvents (void)
{
	// all events (including key events) are pumped from IN_ProcessEvents
	IN_ProcessEvents ();

	// some events (window close, input) always make us redraw
	scr_skipupdate = 0;
}


void Sys_ThreadCatchup (void)
{
	// yield the remainder of the timeslice to any other ready thread
	SDL_Delay (0);
}


/*
==============================================================================

 MAIN

==============================================================================
*/

void Splash_Init (void *hInstance);

static char *empty_string = "";

int main (int argc, char **argv)
{
	quakeparms_t	parms;
	double			time, oldtime, newtime;
	static char		cwd[1024];
	int				i;

	// init memory heap
	Heap_Init ();

	if (!getcwd (cwd, sizeof (cwd)))
		Sys_Error ("Couldn't determine current directory");

	if (cwd[Q_strlen (cwd) - 1] == '/')
		cwd[Q_strlen (cwd) - 1] = 0;

	parms.basedir = cwd;
	parms.cachedir = NULL;

	// the argv array is passed through as-is; COM_InitArgv copies it
	parms.argc = (argc > MAX_NUM_ARGVS ? MAX_NUM_ARGVS : argc);

	static char *qargv[MAX_NUM_ARGVS];

	for (i = 0; i < parms.argc; i++)
		qargv[i] = argv[i];

	if (!parms.argc)
	{
		qargv[0] = empty_string;
		parms.argc = 1;
	}

	parms.argv = qargv;

	COM_InitArgv (parms.argc, parms.argv);

	parms.argc = com_argc;
	parms.argv = com_argv;

	isDedicated = (COM_CheckParm ("-dedicated") != 0);

	Sys_Init ();

	Sys_Printf ("Host_Init\n");
	Host_Init (&parms);

	oldtime = Sys_FloatTime ();

	// -bench <frames>: run the real main loop for a fixed number of frames, report the
	// rate and quit (used to measure the frame rate limiter without a visible window)
	extern int host_benchframes;

	double benchstart = Sys_FloatTime ();

	// main loop
	while (1)
	{
		if (isDedicated)
		{
			newtime = Sys_FloatTime ();
			time = newtime - oldtime;

			while (time < sys_ticrate.value)
			{
				Sys_Sleep ();
				newtime = Sys_FloatTime ();
				time = newtime - oldtime;
			}
		}
		else
		{
			// yield the CPU for a little while when paused, minimized, or not the focus
			if ((cl.paused && !ActiveApp) || Minimized || block_drawing)
			{
				SDL_Delay (PAUSE_SLEEP);
				scr_skipupdate = 1;		// no point in bothering to draw
			}
			else if (!ActiveApp)
			{
				SDL_Delay (NOT_FOCUS_SLEEP);
			}

			newtime = Sys_FloatTime ();
			time = newtime - oldtime;
		}

		Host_Frame (time);
		oldtime = newtime;

		if (host_benchframes > 0 && host_framecount >= host_benchframes)
		{
			double elapsed = Sys_FloatTime () - benchstart;

			if (elapsed <= 0.0) elapsed = 0.000001;

			Sys_Printf ("bench: %i frames in %.3f s (%.1f fps) [vid_maxfps %g]\n",
				host_benchframes, elapsed, host_benchframes / elapsed, Cvar_VariableValue ("vid_maxfps"));

			Sys_Quit ();
		}

		// allow other threads spawned by the application to grab a timeslice
		Sys_ThreadCatchup ();
	}

	return 0;
}
