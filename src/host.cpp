
// host.c -- coordinates spawning and killing of local servers

#include "quakedef.h"
#include "winquake.h"
#include "sv_tick.h"

void GL_ReleaseAliasGPUData (void);

extern cvar_t	vid_maxfps;		// vid_gl.cpp (0 = uncapped)

// caches that live in per-map (tag 101+) memory and are dropped by Host_ClearMemory
void S_ClearSounds (void);
void R_ResetParticles (void);

/*

A server can allways be started, even if the system started out as a client
to a remote system.

A client can NOT be started if the system started as a dedicated server.

Memory is cleared / released when a server or client begins, not when they end.

*/

quakeparms_t host_parms;

bool	host_initialized;		// true if into command execution

double		host_frametime;
double		host_time;
double		realtime;				// without any filtering or bounding
double		oldrealtime;			// last frame run
int			host_framecount;

client_t	*host_client;			// current client

jmp_buf 	host_abortserver;

byte		*host_basepal;
byte		*host_colormap;

cvar_t	host_savedir ("host_savedir", "save", CVAR_ARCHIVE);

cvar_t	host_framerate ("host_framerate","0");	// set for slow motion

// the world is simulated in fixed steps (sv_tickrate per second) so that physics
// doesn't change with the render frame rate; sv_fixedstep 0 restores the old
// "one step per frame" behaviour
// set once the default bindings have been handed out, so that a player who unbinds one
// of them on purpose doesn't get it back on the next launch (it is saved with the config)
cvar_t	in_bindsinitialized ("in_bindsinitialized", "0", CVAR_ARCHIVE);
cvar_t	sv_fixedstep ("sv_fixedstep", "1", CVAR_ARCHIVE);
cvar_t	sv_tickrate ("sv_tickrate", "72", CVAR_ARCHIVE);
cvar_t	host_speeds ("host_speeds","0");			// set for running times

cvar_t	sys_ticrate ("sys_ticrate","0.05");
cvar_t	serverprofile ("serverprofile","0");

cvar_t	fraglimit ("fraglimit","0",CVAR_SERVER);
cvar_t	timelimit ("timelimit","0",CVAR_SERVER);
cvar_t	teamplay ("teamplay","0",CVAR_SERVER);

cvar_t	samelevel ("samelevel","0");
cvar_t	noexit ("noexit","0",CVAR_SERVER);

cvar_t	developer ("developer","0");

cvar_t	skill ("skill","1");						// 0 - 3
cvar_t	deathmatch ("deathmatch","0");			// 0, 1, or 2
cvar_t	coop ("coop","0");			// 0 or 1

cvar_t	pausable ("pausable","1");

cvar_t	temp1 ("temp1", "0");
cvar_t	temp2 ("temp2", "0");
cvar_t	temp3 ("temp3", "0");
cvar_t	temp4 ("temp4", "0");


/*
================
Host_EndGame
================
*/
void Host_EndGame (char *message, ...)
{
	va_list		argptr;
	char		string[1024];
	
	va_start (argptr,message);
	vsprintf (string,message,argptr);
	va_end (argptr);
	Con_DPrintf ("Host_EndGame: %s\n",string);
	
	if (sv.active)
		Host_ShutdownServer (false);

	if (cls.state == ca_dedicated)
		Sys_Error ("Host_EndGame: %s\n",string);	// dedicated servers exit
	
	if (cls.demonum != -1)
		CL_NextDemo ();
	else
		CL_Disconnect ();

	longjmp (host_abortserver, 1);
}

/*
================
Host_Error

This shuts down both the client and server
================
*/
void Host_Error (char *error, ...)
{
	va_list		argptr;
	char		string[1024];
	static	bool inerror = false;
	
	if (inerror)
		Sys_Error ("Host_Error: recursively entered");
	inerror = true;
	
	SCR_EndLoadingPlaque ();		// reenable screen updates

	va_start (argptr,error);
	vsprintf (string,error,argptr);
	va_end (argptr);
	Con_Printf ("Host_Error: %s\n",string);
	
	if (sv.active)
		Host_ShutdownServer (false);

	if (cls.state == ca_dedicated)
		Sys_Error ("Host_Error: %s\n",string);	// dedicated servers exit

	CL_Disconnect ();
	cls.demonum = -1;

	inerror = false;

	longjmp (host_abortserver, 1);
}

/*
================
Host_FindMaxClients
================
*/
void Host_FindMaxClients (void)
{
	int		i;

	svs.maxclients = 1;

	i = COM_CheckParm ("-dedicated");

	// check for a dedicated server
	if (i)
	{
		cls.state = ca_dedicated;

		if (i != (com_argc - 1))
			svs.maxclients = Q_atoi (com_argv[i + 1]);
		else svs.maxclients = 8;
	}
	else cls.state = ca_disconnected;

	i = COM_CheckParm ("-listen");

	// check for a listen server
	if (i)
	{
		if (cls.state == ca_dedicated)
			Sys_Error ("Only one of -dedicated or -listen can be specified");

		if (i != (com_argc - 1))
			svs.maxclients = Q_atoi (com_argv[i + 1]);
		else svs.maxclients = 8;
	}

	// don't let silly values go in
	if (svs.maxclients < 1)
		svs.maxclients = 8;
	else if (svs.maxclients > MAX_SCOREBOARD)
		svs.maxclients = MAX_SCOREBOARD;

	svs.maxclientslimit = svs.maxclients;

	if (svs.maxclientslimit < 4)
		svs.maxclientslimit = 4;

	// allocate space for the max clients
	svs.clients = (client_s *) Heap_TagAlloc (TAG_STARTUP, svs.maxclientslimit * sizeof (client_t));

	// if we request more than 1 client we set the appropriate game mode
	if (svs.maxclients > 1)
		Cvar_Set ("deathmatch", 1.0);
	else Cvar_Set ("deathmatch", 0.0);
}


/*
=======================
Host_InitLocal
======================
*/
void Host_InitLocal (void)
{
	Host_InitCommands ();

	Host_FindMaxClients ();
	
	host_time = 1.0;		// so a think at time 0 won't get called
}


/*
===============
Host_WriteConfiguration

Writes key bindings and archived cvars to the one config file this session owns
(see COM_ConfigPath in common.cpp).

The file is written to a temporary file first and only replaces config.cfg when the
contents actually differ.  Two things follow from that: quitting the game can no longer
truncate the config if the process dies halfway through the write, and a config the
player has edited by hand - or a session where nothing was changed - leaves the file
untouched instead of rewriting it with whatever the engine happens to hold.

Only live, archived variables are written, in a stable (sorted) order, so settings that
a build no longer has disappear from the file instead of accumulating in it forever.
===============
*/
extern cvar_t hud_defaulthud;
extern cvar_t hud_autosave;

#define MAX_CONFIG_CVARS 1024

static int Host_ConfigSortCompare (const void *l, const void *r)
{
	const cvar_t	*a = *(cvar_t * const *) l;
	const cvar_t	*b = *(cvar_t * const *) r;

	return stricmp (a->name, b->name);
}


// byte-for-byte compare of two files; a missing file is never equal to an existing one
static bool Host_FilesMatch (const char *a, const char *b)
{
	FILE *fa = fopen (a, "rb");
	FILE *fb = fopen (b, "rb");
	bool same = (fa && fb);

	if (!fa || !fb)
	{
		if (fa) fclose (fa);
		if (fb) fclose (fb);
		return false;
	}

	for (;;)
	{
		int ca = fgetc (fa);
		int cb = fgetc (fb);

		if (ca != cb) { same = false; break; }
		if (ca == EOF) break;
	}

	fclose (fa);
	fclose (fb);
	return same;
}


void Host_WriteConfiguration (void)
{
	// dedicated servers initialize the host but don't parse and set the config.cfg cvars
	if (host_initialized && !isDedicated)
	{
		static cvar_t	*list[MAX_CONFIG_CVARS];
		char			tmppath[MAX_OSPATH];
		int				count = Cvar_ArchivedList (list, MAX_CONFIG_CVARS);
		FILE			*f;

		if (count > MAX_CONFIG_CVARS) count = MAX_CONFIG_CVARS;

		qsort (list, count, sizeof (cvar_t *), Host_ConfigSortCompare);

		snprintf (tmppath, sizeof (tmppath), "%s.tmp", COM_ConfigPath ());

		if (!(f = fopen (tmppath, "w")))
		{
			// a read-only game directory (a game installed under Program Files, an
			// optical disc, a locked-down share): fall back to the base directory,
			// which sits on the search path, so the settings are still remembered
			char	fallback[MAX_OSPATH];

			snprintf (fallback, sizeof (fallback), "%s/config.cfg", com_basedir);

			if (stricmp (fallback, COM_ConfigPath ()) && com_basedir[0])
			{
				Con_Printf ("Couldn't write %s, using %s instead\n", COM_ConfigPath (), fallback);

				strcpy (com_configpath, fallback);
				snprintf (tmppath, sizeof (tmppath), "%s.tmp", COM_ConfigPath ());

				f = fopen (tmppath, "w");
			}

			if (!f)
			{
				Con_Printf ("Couldn't write %s - settings will not be saved\n", COM_ConfigPath ());
				return;
			}
		}

		fprintf (f, "// mgquake settings - written by the engine.  Only archived variables are kept\n"
			"// here, and a line for something this build does not have is dropped when the\n"
			"// file is saved.  Use the options menu, the console or \"writeconfig\" to save.\n\n");

		Key_WriteBindings (f);

		fprintf (f, "\n");

		for (int i = 0; i < count; i++)
			fprintf (f, "%s \"%s\"\n", list[i]->name, list[i]->string);

		if (fclose (f) != 0)
			Con_Printf ("Couldn't write %s - settings will not be saved\n", COM_ConfigPath ());

		// only replace the real file when something changed; an unchanged config is
		// exactly what the player already has, so touching it would be pointless
		if (Host_FilesMatch (tmppath, COM_ConfigPath ()))
		{
			remove (tmppath);
			Con_DPrintf ("%s is unchanged\n", COM_ConfigPath ());
		}
		else if (rename (tmppath, COM_ConfigPath ()) == 0)
		{
			Con_Printf ("Wrote %s\n", COM_ConfigPath ());
		}
		else
		{
			// rename fails across file systems; copy instead
			FILE *src = fopen (tmppath, "rb");
			FILE *dst = fopen (COM_ConfigPath (), "wb");

			if (src && dst)
			{
				int c;

				while ((c = fgetc (src)) != EOF) fputc (c, dst);

				Con_Printf ("Wrote %s\n", COM_ConfigPath ());
			}
			else Con_Printf ("Couldn't write %s - settings will not be saved\n", COM_ConfigPath ());

			if (src) fclose (src);
			if (dst) fclose (dst);
			remove (tmppath);
		}
	}

	if (hud_autosave.value)
	{
		// save out the user's HUD cfg as well
		Cbuf_InsertText (va ("savehud %s\n", hud_defaulthud.string));
		Cbuf_Execute ();
	}
}


/*
===============
Host_WriteConfig_f

"writeconfig" - saves the settings now instead of only on the way out, so a player can
experiment in the console and keep the result without leaving the game.
===============
*/
static void Host_WriteConfig_f (void)
{
	if (isDedicated)
	{
		Con_Printf ("a dedicated server has no config file to write\n");
		return;
	}

	Host_WriteConfiguration ();
}

cmd_t Host_WriteConfig_f_Cmd ("writeconfig", Host_WriteConfig_f);


/*
=================
SV_ClientPrintf

Sends text across to be displayed 
FIXME: make this just a stuffed echo?
=================
*/
void SV_ClientPrintf (char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];
	
	va_start (argptr,fmt);
	vsprintf (string, fmt,argptr);
	va_end (argptr);
	
	MSG_WriteByte (&host_client->message, svc_print);
	MSG_WriteString (&host_client->message, string);
}

/*
=================
SV_BroadcastPrintf

Sends text to all active clients
=================
*/
void SV_BroadcastPrintf (char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];
	int			i;
	
	va_start (argptr,fmt);
	vsprintf (string, fmt,argptr);
	va_end (argptr);
	
	for (i=0 ; i<svs.maxclients ; i++)
		if (svs.clients[i].active && svs.clients[i].spawned)
		{
			MSG_WriteByte (&svs.clients[i].message, svc_print);
			MSG_WriteString (&svs.clients[i].message, string);
		}
}

/*
=================
Host_ClientCommands

Send text over to the client to be executed
=================
*/
void Host_ClientCommands (char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];

	va_start (argptr,fmt);
	vsprintf (string, fmt,argptr);
	va_end (argptr);

	MSG_WriteByte (&host_client->message, svc_stufftext);
	MSG_WriteString (&host_client->message, string);
}

/*
=====================
SV_DropClient

Called when the player is getting totally kicked off the host
if (crash = true), don't bother sending signofs
=====================
*/
void SV_DropClient (bool crash)
{
	int		saveSelf;
	int		i;
	client_t *client;

	if (!crash)
	{
		// send any final messages (don't check for errors)
		if (NET_CanSendMessage (host_client->netconnection))
		{
			MSG_WriteByte (&host_client->message, svc_disconnect);
			NET_SendMessage (host_client->netconnection, &host_client->message);
		}
	
		if (host_client->edict && host_client->spawned)
		{
		// call the prog function for removing a client
		// this will set the body to a dead frame, among other things
			saveSelf = pr_global_struct->self;
			pr_global_struct->self = EDICT_TO_PROG(host_client->edict);
			PR_ExecuteProgram (pr_global_struct->ClientDisconnect);
			pr_global_struct->self = saveSelf;
		}

		Sys_Printf ("Client %s removed\n",host_client->name);
	}

// break the net connection
	NET_Close (host_client->netconnection);
	host_client->netconnection = NULL;

// free the client (the body stays around)
	host_client->active = false;
	host_client->name[0] = 0;
	host_client->old_frags = -999999;
	net_activeconnections--;

// send notification to all clients
	for (i=0, client = svs.clients ; i<svs.maxclients ; i++, client++)
	{
		if (!client->active)
			continue;
		MSG_WriteByte (&client->message, svc_updatename);
		MSG_WriteByte (&client->message, host_client - svs.clients);
		MSG_WriteString (&client->message, "");
		MSG_WriteByte (&client->message, svc_updatefrags);
		MSG_WriteByte (&client->message, host_client - svs.clients);
		MSG_WriteShort (&client->message, 0);
		MSG_WriteByte (&client->message, svc_updatecolors);
		MSG_WriteByte (&client->message, host_client - svs.clients);
		MSG_WriteByte (&client->message, 0);
	}
}

/*
==================
Host_ShutdownServer

This only happens at the end of a game, not between levels
==================
*/
void Host_ShutdownServer(bool crash)
{
	int		i;
	int		count;
	sizebuf_t	buf;
	char		message[4];
	double	start;

	if (!sv.active)
		return;

	sv.active = false;

// stop all client sounds immediately
	if (cls.state == ca_connected)
		CL_Disconnect ();

// flush any pending messages - like the score!!!
	start = Sys_FloatTime();
	do
	{
		count = 0;
		for (i=0, host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
		{
			if (host_client->active && host_client->message.cursize)
			{
				if (NET_CanSendMessage (host_client->netconnection))
				{
					NET_SendMessage(host_client->netconnection, &host_client->message);
					SZ_Clear (&host_client->message);
				}
				else
				{
					NET_GetMessage(host_client->netconnection);
					count++;
				}
			}
		}
		if ((Sys_FloatTime() - start) > 3.0)
			break;
	}
	while (count);

// make sure all the clients know we're disconnecting
	buf.data = (byte *) message;
	buf.maxsize = 4;
	buf.cursize = 0;
	MSG_WriteByte(&buf, svc_disconnect);
	count = NET_SendToAll(&buf, 5);
	if (count)
		Con_Printf("Host_ShutdownServer: NET_SendToAll failed for %u clients\n", count);

	for (i=0, host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
		if (host_client->active)
			SV_DropClient(crash);

//
// clear structures
//
	memset (&sv, 0, sizeof(sv));
	memset (svs.clients, 0, svs.maxclientslimit*sizeof(client_t));
}


/*
================
Host_ClearMemory

This clears all the memory used by both the client and server, but does
not reinitialize anything.
================
*/
void Host_ClearMemory (void)
{
	// clear anything that needs to be cleared specifically
	S_StopAllSounds (true);

	// everything tagged 101 or above is released below, so every cache that lives in
	// that memory has to be dropped first.  S_ClearSounds drops the per-map sfx caches
	// (the ambient loops reload themselves on demand) and R_ResetParticles drops the
	// particle free/active lists - without this the next map mixes from, and spawns
	// particles into, freed blocks.
	S_ClearSounds ();
	R_ResetParticles ();

	D_FlushCaches ();
	Mod_ClearAll ();

	// the per-model GPU buffers (alias model poses and triangle lists) are not in the
	// heap, so nothing else frees them: without this every map leaks three GL objects
	// and a few hundred KB of buffer per alias model
	GL_ReleaseAliasGPUData ();

	// free everything with a tag allocation of 101 or above
	PR_ClearStringPool ();
	Heap_Free101Plus ();

	cls.signon = 0;

	// wipe the client and server structs
	memset (&sv, 0, sizeof (sv));
	memset (&cl, 0, sizeof (cl));
}


//============================================================================


/*
===================
Host_FilterTime

Returns false if the time is too short to run a frame
===================
*/
bool Host_FilterTime (float time)
{
	realtime += time;

	// frame rate cap; 0 means "as fast as the card can go" and vsync (vid_wait) still
	// applies in the driver.  timedemos always run uncapped.
	if (!cls.timedemo && vid_maxfps.value > 0)
	{
		float cap = vid_maxfps.value;

		if (cap > 1000.0f) cap = 1000.0f;
		if (cap < 10.0f) cap = 10.0f;

		float target = 1.0f / cap;

		if (realtime - oldrealtime < target)
		{
			// sleep off the bulk of the wait instead of spinning for a whole frame; the
			// main loop comes straight back here so the remaining fraction stays exact
			float wait = target - (realtime - oldrealtime);

			if (wait > 0.002f) Sys_MSleep ((int) ((wait - 0.001f) * 1000.0f));

			return false;		// framerate is too high
		}
	}

	host_frametime = realtime - oldrealtime;
	oldrealtime = realtime;

	if (host_framerate.value > 0)
		host_frametime = host_framerate.value;
	else
	{
		// don't allow really long or short frames.  the lower limit used to be 1ms
		// because the frame rate was capped at 72; uncapped it has to be far lower or
		// a 500 fps client would advance its clock twice as fast as real time
		if (host_frametime > 0.1) host_frametime = 0.1;
		if (host_frametime < 0.0001) host_frametime = 0.0001;
	}
	
	return true;
}


/*
===================
Host_GetConsoleCommands

Add them exactly as if they had been typed at the console
===================
*/
void Host_GetConsoleCommands (void)
{
	char	*cmd;

	while (1)
	{
		cmd = Sys_ConsoleInput ();
		if (!cmd)
			break;
		Cbuf_AddText (cmd);
	}
}

/*
==================
Host_ServerFrame

The world runs in fixed steps (sv_tickrate per second).  host_frametime is real time and
is what the client side and the renderer use; inside a step it is temporarily replaced by
the step length so that everything that integrates over it (friction, gravity, movers,
thinks) behaves the same at any render frame rate.
==================
*/
static float sv_stepaccum = 0;


static void Host_ServerStep (float step)
{
	float	saved = host_frametime;

	host_frametime = step;
	pr_global_struct->frametime = step;

// read client messages
	SV_RunClients ();

// move things around and think
// always pause in single player if in console or menus
	if (!sv.paused && (svs.maxclients > 1 || key_dest == key_game) )
		SV_Physics ();

	host_frametime = saved;
}


void Host_ServerFrame (void)
{
// clear the general datagram
	SV_ClearDatagram ();
	
// check for new clients
	SV_CheckForNewClients ();

	// the single step path is used for demos/timedemos (which have to replay at the rate
	// they were recorded) and when the world is paused or the client isn't in the game,
	// where banking time would only queue up a burst for the moment play resumes
	bool singlestep = !sv_fixedstep.value || host_framerate.value > 0 || cls.timedemo
		|| cls.demoplayback || sv.paused || (svs.maxclients <= 1 && key_dest != key_game);

	if (singlestep)
	{
		sv_stepaccum = 0;
		Host_ServerStep (host_frametime);
	}
	else
	{
		float tickrate = sv_tickrate.value;

		if (tickrate < 10.0f) tickrate = 10.0f;
		if (tickrate > 250.0f) tickrate = 250.0f;

		float steptime = 1.0f / tickrate;

		// never simulate more than 100ms of world per frame (the same limit the old
		// host_frametime clamp used); a frame later than that is a hitch and its backlog
		// is dropped rather than run as a burst.  8 steps at the default 72 hz keeps the
		// simulation at real time down to about 8 fps.
		int maxsteps = (int) (0.1f * tickrate) + 1;

		int steps = SV_TickSteps (&sv_stepaccum, host_frametime, steptime, maxsteps);

		for (int i = 0; i < steps; i++)
			Host_ServerStep (steptime);
	}

// send all messages to the clients
	SV_SendClientMessages ();
}


/*
==================
Host_Frame

Runs all active servers
==================
*/
void _Host_Frame (float time)
{
	static double		time1 = 0;
	static double		time2 = 0;
	static double		time3 = 0;
	int			pass1, pass2, pass3;

	if (setjmp (host_abortserver) )
		return;			// something bad happened, or the server disconnected

// keep the random time dependent
	rand ();

// decide the simulation time
	if (!Host_FilterTime (time))
		return;			// don't run too fast, or packets will flood out

// get new key events
	Sys_SendKeyEvents ();

// allow mice or other external controllers to add commands
	IN_Commands ();

// process console commands
	Cbuf_Execute ();

	// the configs are read from the command buffer, so this is the first point where we
	// know what the player's own bindings are: hand out the standard movement keys for
	// anything the config left unbound (a config.cfg written by an older build starts
	// with "unbindall" and may have no movement binds at all).  once it has been done the
	// flag is saved with the config, so unbinding a key on purpose sticks
	{
		static bool bindschecked = false;

		if (!bindschecked && host_initialized)
		{
			bindschecked = true;

			// one-time hardware probe: picks a video preset on a fresh install
			VID_AutoConfigure (false);

			if (!in_bindsinitialized.value)
			{
				Key_SetDefaultBinds (true);
				Cvar_Set ("in_bindsinitialized", "1");
			}
		}
	}

// the menu and the console only set cvars, and the config files are read from the command
// buffer, so new video modes/gamma are applied here - between frames, after both
	VID_CheckChanges ();

	NET_Poll();

// if running the server locally, make intentions now
	if (sv.active)
		CL_SendCmd ();

//-------------------
//
// server operations
//
//-------------------

// check for commands typed to the host
	Host_GetConsoleCommands ();
	
	if (sv.active)
		Host_ServerFrame ();

//-------------------
//
// client operations
//
//-------------------

// if running the server remotely, send intentions now after
// the incoming messages have been read
	if (!sv.active)
		CL_SendCmd ();

	host_time += host_frametime;

// fetch results from server
	if (cls.state == ca_connected)
		CL_ReadFromServer ();

// update video
	if (host_speeds.value)
		time1 = Sys_FloatTime ();

	SCR_UpdateScreen ();

	if (host_speeds.value)
		time2 = Sys_FloatTime ();
		
// update audio
	if (cls.signon == SIGNONS)
	{
		S_Update (r_origin, vpn, vright, vup);

		CL_DecayLights ();
	}
	else
		S_Update (vec3_origin, vec3_origin, vec3_origin, vec3_origin);
	
	CDAudio_Update();

	if (host_speeds.value)
	{
		pass1 = (time1 - time3)*1000;
		time3 = Sys_FloatTime ();
		pass2 = (time2 - time1)*1000;
		pass3 = (time3 - time2)*1000;
		Con_Printf ("%3i tot %3i server %3i gfx %3i snd\n",
					pass1+pass2+pass3, pass1, pass2, pass3);
	}
	
	host_framecount++;
}

void Host_Frame (float time)
{
	double	time1, time2;
	static double	timetotal;
	static int		timecount;
	int		i, c, m;

	if (!serverprofile.value)
	{
		_Host_Frame (time);
		return;
	}
	
	time1 = Sys_FloatTime ();
	_Host_Frame (time);
	time2 = Sys_FloatTime ();	
	
	timetotal += time2 - time1;
	timecount++;
	
	if (timecount < 1000)
		return;

	m = timetotal*1000/timecount;
	timecount = 0;
	timetotal = 0;
	c = 0;
	for (i=0 ; i<svs.maxclients ; i++)
	{
		if (svs.clients[i].active)
			c++;
	}

	Con_Printf ("serverprofile: %2i clients %2i msec\n",  c,  m);
}

//============================================================================


extern int vcrFile;
#define	VCR_SIGNATURE	0x56435231
// "VCR1"

void Host_InitVCR (quakeparms_t *parms)
{
	int		i, len, n;
	char	*p;
	
	if (COM_CheckParm("-playback"))
	{
		if (com_argc != 2)
			Sys_Error("No other parameters allowed with -playback\n");

		Sys_FileOpenRead("quake.vcr", &vcrFile);
		if (vcrFile == -1)
			Sys_Error("playback file not found\n");

		Sys_FileRead (vcrFile, &i, sizeof(int));
		if (i != VCR_SIGNATURE)
			Sys_Error("Invalid signature in vcr file\n");

		Sys_FileRead (vcrFile, &com_argc, sizeof(int));
		com_argv = (char **) Heap_QMalloc (com_argc * sizeof(char *));
		com_argv[0] = parms->argv[0];
		for (i = 0; i < com_argc; i++)
		{
			Sys_FileRead (vcrFile, &len, sizeof(int));
			p = (char *) Heap_QMalloc (len);
			Sys_FileRead (vcrFile, p, len);
			com_argv[i+1] = p;
		}
		com_argc++; /* add one for arg[0] */
		parms->argc = com_argc;
		parms->argv = com_argv;
	}

	if ( (n = COM_CheckParm("-record")) != 0)
	{
		vcrFile = Sys_FileOpenWrite("quake.vcr");

		i = VCR_SIGNATURE;
		Sys_FileWrite(vcrFile, &i, sizeof(int));
		i = com_argc - 1;
		Sys_FileWrite(vcrFile, &i, sizeof(int));
		for (i = 1; i < com_argc; i++)
		{
			if (i == n)
			{
				len = 10;
				Sys_FileWrite(vcrFile, &len, sizeof(int));
				Sys_FileWrite(vcrFile, (void *) "-playback", len);
				continue;
			}
			len = Q_strlen(com_argv[i]) + 1;
			Sys_FileWrite(vcrFile, &len, sizeof(int));
			Sys_FileWrite(vcrFile, (void *) com_argv[i], len);
		}
	}
	
}

/*
==================
Host_ExecConfigFile

Reads a config file by path and queues it.  It deliberately does not go through
COM_FOpenFile: the search path can hold more than one config.cfg (a copy in the base
directory next to id1, one in a mod directory, one in a pak), and the file the player's
settings are saved to has to be the file that is read back, whatever else is lying
around.

Returns the number of lines that name a variable or command this build doesn't have.
Those lines are ignored while the file is executed and are dropped the next time it is
saved; saying so out loud beats carrying them around forever.
==================
*/
static int Host_ExecConfigFile (const char *path, bool report)
{
	FILE	*f = fopen (path, "rb");
	size_t	len;
	int		unknown = 0, shown = 0;
	char	names[8][48];

	if (!f) return 0;

	{
		static char buf[128 * 1024];

		len = fread (buf, 1, sizeof (buf) - 1, f);
		fclose (f);
		buf[len] = 0;

		if (!len) return 0;

		Cbuf_AddText (buf);

		// look for lines that name something that no longer exists
		for (char *p = buf ; *p ; )
		{
			char	name[64];
			int		n = 0;

			while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
			if (!*p) break;

			if (p[0] == '/' && p[1] == '/')
			{
				while (*p && *p != '\n') p++;
				continue;
			}

			while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && n < (int) sizeof (name) - 1)
				name[n++] = *p++;

			name[n] = 0;

			while (*p && *p != '\n') p++;		// drop the rest of the line

			if (!name[0]) continue;
			if (Cvar_FindVar (name) || Cmd_Exists (name)) continue;

			unknown++;

			if (shown < 8)
			{
				strncpy (names[shown], name, sizeof (names[0]) - 1);
				names[shown][sizeof (names[0]) - 1] = 0;
				shown++;
			}
		}
	}

	if (unknown && report)
	{
		Con_Printf ("%s: %i setting%s this build does not have", path, unknown,
			(unknown == 1) ? "" : "s");

		for (int i = 0 ; i < shown ; i++)
			Con_Printf ("%s%s", (i == 0) ? ": " : ", ", names[i]);

		Con_Printf ("%s - dropped when the file is next saved\n",
			(unknown > shown) ? ", ..." : "");
	}

	return unknown;
}


/*
==================
Host_ExecStartupConfig

Real Quake runs "stuffcmds" from quake.rc, and stuffcmds is what turns the +commands on
the command line into console commands.  A bare id1 has no quake.rc, so without this the
+map / +cvar commands would silently never run.

On the final pass the player's own config file is always executed last, so that a
quake.rc (or anything else that runs on the way up) cannot leave the engine holding
something other than what the player's settings file says.
==================
*/
static void Host_ExecStartupConfig (bool finalpass)
{
	FILE *f = NULL;
	bool wasquiet = com_quietfile;

	com_quietfile = true;
	COM_FOpenFile ("quake.rc", &f);
	com_quietfile = wasquiet;

	if (f)
	{
		fclose (f);
		Cbuf_InsertText ((char *) "exec quake.rc\n");
	}
	else if (finalpass)
	{
		// no quake.rc (an install without the pak, or a dev tree): run the +commands from
		// the command line and then the config, which is what quake.rc does on a normal
		// install.  only on the final pass - the early pass at the top of Host_Init runs
		// before several of the subsystems that own the cvars are up, and doing it twice
		// would run +map twice

		// first run (no config file yet): start from the shipped defaults, queued before
		// stuffcmds so a +cvar on the command line still beats them
		if (!COM_ConfigExisted ())
		{
			FILE	*cf = NULL;
			bool	wasquietcf = com_quietfile;

			com_quietfile = true;
			COM_FOpenFile ("default.cfg", &cf);
			com_quietfile = wasquietcf;

			if (cf)
			{
				fclose (cf);
				Cbuf_AddText ((char *) "exec default.cfg\n");
			}
		}

		Cbuf_AddText ((char *) "stuffcmds\n");
	}

	if (!finalpass)
		return;

	// the console exists now, so say where the settings come from - it is the first
	// thing to look at when a setting seems to be forgotten
	if (COM_ConfigMigrating ())
		Con_Printf ("Config: using %s, settings are saved to %s from now on\n",
			COM_ConfigReadPath (), COM_ConfigPath ());

	// stuffcmds has run by now, so the +cvars from the command line are in place and
	// the player's saved settings get the last word, exactly like a real quake.rc
	Host_ExecConfigFile (COM_ConfigReadPath (), true);
}


/*
====================
Host_Init
====================
*/
void D3D_VidInit (byte *palette);
bool full_initialized = false;

// headless screenshot harness (-shot <frames> [<file>])
int host_shotframes = 0;
char host_shotname[MAX_QPATH] = {0};

// -bench <frames>: run a fixed number of whole host frames and report the rate (used to
// measure the frame rate limiter and the renderer without a GL window of any kind)
int host_benchframes = 0;

static void Host_ParseShotArgs (void)
{
	int p = COM_CheckParm ("-shot");

	if (p)
	{
		if (p + 1 < com_argc) host_shotframes = Q_atoi (com_argv[p + 1]);
		if (p + 2 < com_argc) strncpy (host_shotname, com_argv[p + 2], MAX_QPATH - 1);
	}

	p = COM_CheckParm ("-bench");

	if (p && p + 1 < com_argc) host_benchframes = Q_atoi (com_argv[p + 1]);
}
extern cvar_t hud_defaulthud;
void Menu_CommonInit (void);
void PR_InitBuiltIns (void);

void Host_Init (quakeparms_t *parms)
{
	// hold back some things until we're fully up
	full_initialized = false;

	// headless screenshot harness
	Host_ParseShotArgs ();

	host_parms = *parms;

	com_argc = parms->argc;
	com_argv = parms->argv;

	PR_InitBuiltIns ();
	Cbuf_Init ();
	Cmd_Init ();	
	V_Init ();
	Chase_Init ();
	Host_InitVCR (parms);
	COM_Init (parms->basedir);

	// as soon as the filesystem comes up we want to load the configs so that cvars will have correct
	// values before we proceed with anything else.  this is possible to do as we've made our cvars
	// self-registering, so we don't need to worry about subsequent registrations or cvars that don't exist.
	Host_ExecStartupConfig (false);

	// execute immediately rather than deferring
	Cbuf_Execute ();

	Host_InitLocal ();
	W_LoadWadFile ("gfx.wad");
	Key_Init ();
	Con_Init ();
	Menu_CommonInit ();
	PR_Init ();
	Mod_Init ();
	NET_Init ();
	SV_Init ();

	Con_Printf ("Exe: "__TIME__" "__DATE__"\n");

	R_InitTextures ();		// needed even for dedicated servers
 
	if (cls.state != ca_dedicated)
	{
		host_basepal = (byte *) COM_LoadHunkFile ("gfx/palette.lmp");
		if (!host_basepal) Sys_Error ("Couldn't load gfx/palette.lmp");
		host_colormap = (byte *) COM_LoadHunkFile ("gfx/colormap.lmp");
		if (!host_colormap) Sys_Error ("Couldn't load gfx/colormap.lmp");

		D3D_VidInit (host_basepal);

		Draw_Init ();
		SCR_Init ();
		R_Init ();
		// FIXME: doesn't use the new one-window approach yet
		S_Init ();
		DS_Init ();
		CDAudio_Init ();
		HUD_Init ();
		CL_Init ();
		IN_Init ();
	}

	// deterministic 2D regression harness (see gl_2dtest.cpp); used to byte-compare the
	// 2D path before and after the batching change, so it runs after every subsystem
	// that owns a texture is up
	if (!isDedicated && COM_CheckParm ("-2dtest"))
	{
		void SCR_2DRegressionTest (void);
		SCR_2DRegressionTest ();
	}

	// everythings up now
	full_initialized = true;

	// load the configs fully
	Host_ExecStartupConfig (true);

	// anything allocated after this point will be cleared between maps
	host_initialized = true;
	
	Sys_Printf ("========Quake Initialized=========\n");	
}


/*
===============
Host_Shutdown

FIXME: this is a callback from Sys_Quit and Sys_Error.  It would be better
to run quit through here before the final handoff to the sys code.
===============
*/
void Host_ShutdownGame (void)
{
	// keep Con_Printf from trying to update the screen
	scr_disabled_for_loading = true;

	Host_WriteConfiguration ();

	CDAudio_Shutdown ();
	DS_Shutdown ();
	NET_Shutdown ();
	S_Shutdown();
	IN_Shutdown ();

	if (cls.state != ca_dedicated) VID_Shutdown();
}


void Host_Shutdown (void)
{
	static bool isdown = false;

	if (isdown) return;

	isdown = true;

	Host_ShutdownGame ();
}

