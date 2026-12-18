// cd_ogg.cpp -- OGG music playback (portable replacement for the Win32 MCI CD player)
//
// Quake's soundtrack lived on the game CD; svc_cdtrack tells the client which track
// number belongs to the current map.  Instead of driving a CD drive we stream
// music/trackNN.ogg (decoded by stb_vorbis, bundled in include/) and mix it straight
// into Quake's own paint buffer, so there is no second audio device, no extra
// library and the music sample rate is independent of the 11 kHz SFX mixer.

#include "quakedef.h"

#include "stb_vorbis.c"

extern portable_samplepair_t paintbuffer[];

#define MUS_RING_PAIRS	8192		// decoded stereo pairs held in the ring

static stb_vorbis	*mus_v;
static byte			*mus_filedata;
static short		 mus_ring[MUS_RING_PAIRS * 2];
static int			 mus_ringlen;		// decoded pairs sitting in the ring
static int			 mus_pos;			// pair the mixer reads next
static float		 mus_frac;			// sub-sample position between mus_pos and pos+1
static float		 mus_step = 1.0f;	// source rate / output rate
static int			 mus_rate;
static bool			 mus_playing;
static bool			 mus_looping;
static int			 mus_track = -1;
static char			 mus_name[MAX_QPATH];

static cvar_t		 cd_nocd ("cd_nocd", "0", 0);
static cvar_t		 cd_showtrack ("cd_showtrack", "1", 0);


/*
===============================================================================

FILE HANDLING

===============================================================================
*/

static void MUS_Close (void)
{
	if (mus_v)
	{
		stb_vorbis_close (mus_v);
		mus_v = NULL;
	}

	if (mus_filedata)
	{
		free (mus_filedata);
		mus_filedata = NULL;
	}

	mus_playing = false;
	mus_ringlen = 0;
	mus_pos = 0;
	mus_frac = 0.0f;
}


static bool MUS_Open (const char *name)
{
	FILE	*f;
	int		 len, err = 0;
	stb_vorbis_info info;

	MUS_Close ();

	// probing for a track that may not exist shouldn't spam the console
	{
		bool wasquiet = com_quietfile;

		com_quietfile = true;
		len = COM_FOpenFile ((char *) name, &f);
		com_quietfile = wasquiet;
	}

	if (len <= 0 || !f)
		return false;

	// the decoder reads straight out of this buffer, so it must outlive the stream
	mus_filedata = (byte *) malloc (len);

	if (!mus_filedata)
	{
		fclose (f);
		return false;
	}

	if ((int) fread (mus_filedata, 1, len, f) != len)
	{
		fclose (f);
		MUS_Close ();
		Con_DPrintf ("Music: short read on %s\n", name);
		return false;
	}

	fclose (f);

	mus_v = stb_vorbis_open_memory (mus_filedata, len, &err, NULL);

	if (!mus_v)
	{
		Con_Printf ("Music: %s is not a valid OGG file (error %i)\n", name, err);
		MUS_Close ();
		return false;
	}

	info = stb_vorbis_get_info (mus_v);

	mus_rate = info.sample_rate;

	// resample on the fly: the soundtrack is usually 44.1 kHz, the mixer is 11 kHz
	mus_step = (float) info.sample_rate / (float) (shm && shm->speed ? shm->speed : 11025);

	mus_ringlen = 0;
	mus_pos = 0;
	mus_frac = 0.0f;

	strncpy (mus_name, name, sizeof (mus_name) - 1);

	return true;
}


/*
===============================================================================

DECODING

===============================================================================
*/

static void MUS_Refill (void)
{
	bool	looped = false;

	if (!mus_v)
		return;

	while (mus_ringlen < MUS_RING_PAIRS)
	{
		int got = stb_vorbis_get_samples_short_interleaved (mus_v, 2, mus_ring + mus_ringlen * 2,
														   (MUS_RING_PAIRS - mus_ringlen) * 2);

		if (got > 0)
		{
			mus_ringlen += got;
			looped = false;
			continue;
		}

		// end of stream
		if (mus_looping && !looped)
		{
			looped = true;

			if (stb_vorbis_seek_start (mus_v))
				continue;

			break;
		}

		mus_playing = false;
		break;
	}
}


// shift the unread part of the ring back to the front so decoding has room again
static void MUS_Compact (void)
{
	if (mus_pos <= 0)
		return;

	mus_ringlen -= mus_pos;

	if (mus_ringlen > 0)
		memmove (mus_ring, mus_ring + mus_pos * 2, mus_ringlen * 2 * sizeof (short));

	mus_pos = 0;
}


/*
===============================================================================

MIXING (called from S_PaintChannels, right before the DMA transfer)

===============================================================================
*/

void S_Music_Paint (int pairs)
{
	int		i, vol;
	float	l, r, fl, fr;

	if (!mus_playing || !mus_v)
		return;

	vol = (int) (bgmvolume.value * 256.0f);

	if (vol <= 0)
		return;							// muted: hold position, don't decode

	if (vol > 512)
		vol = 512;

	MUS_Refill ();

	for (i = 0; i < pairs; i++)
	{
		// need the pair at mus_pos and the one after it for interpolation
		if (mus_pos + 1 >= mus_ringlen)
		{
			MUS_Compact ();
			MUS_Refill ();

			if (mus_pos + 1 >= mus_ringlen)
			{
				mus_playing = false;	// ran dry (end of track)
				break;
			}
		}

		fl = (float) mus_ring[mus_pos * 2 + 0];
		fr = (float) mus_ring[mus_pos * 2 + 1];
		l = fl + ((float) mus_ring[(mus_pos + 1) * 2 + 0] - fl) * mus_frac;
		r = fr + ((float) mus_ring[(mus_pos + 1) * 2 + 1] - fr) * mus_frac;

		paintbuffer[i].left  += ((int) (l * vol)) >> 8;
		paintbuffer[i].right += ((int) (r * vol)) >> 8;

		mus_frac += mus_step;

		while (mus_frac >= 1.0f)
		{
			mus_frac -= 1.0f;
			mus_pos++;
		}
	}
}


/*
===============================================================================

CD AUDIO INTERFACE

===============================================================================
*/

void CDAudio_Play (byte track, bool looping)
{
	char	name[MAX_QPATH];
	if (cd_nocd.integer)
		return;

	// track 0 (or 255) means "no music for this map"
	if (track == 0 || track == 255)
	{
		CDAudio_Stop ();
		return;
	}

	// already playing it - keep going across level changes
	if (track == mus_track && mus_playing)
	{
		mus_looping = looping;
		return;
	}

	snprintf (name, sizeof (name), "music/track%02i.ogg", track);

	// a missing song is not an error: plenty of maps have no music
	if (!MUS_Open (name))
	{
		Con_DPrintf ("CDAudio: no %s\n", name);
		return;
	}

	mus_track = track;
	mus_looping = looping;
	mus_playing = true;

	if (cd_showtrack.integer)
		Con_Printf ("Music: %s (%i Hz, %i ch)\n", name, mus_rate, stb_vorbis_get_info (mus_v).channels);
	else
		Con_DPrintf ("Music: %s\n", name);
}


void CDAudio_Stop (void)
{
	MUS_Close ();
	mus_track = -1;
}


void CDAudio_Pause (void)
{
	mus_playing = false;
}


void CDAudio_Resume (void)
{
	if (mus_v)
		mus_playing = true;
}


void CDAudio_Update (void)
{
	// the mixer pulls from us in S_Music_Paint; nothing to poll here
}


int CDAudio_Init (void)
{
	// cd_nocd / cd_showtrack register themselves in their constructors
	return 0;
}


void CDAudio_Shutdown (void)
{
	MUS_Close ();
}


/*
===============================================================================

console command

===============================================================================
*/

static void Music_f (void)
{
	char *arg;

	if (Cmd_Argc () < 2)
	{
		if (mus_playing)
			Con_Printf ("Playing %s (track %i, %s)\n", mus_name, mus_track, mus_looping ? "looping" : "once");
		else
			Con_Printf ("No music playing.  Usage: music <track> | music off\n"
						"      Files are looked up as music/trackNN.ogg (NN = 02..99)\n");
		return;
	}

	arg = Cmd_Argv (1);

	if (!Q_strcasecmp (arg, "off") || !Q_strcasecmp (arg, "stop"))
	{
		CDAudio_Stop ();
		Con_Printf ("Music stopped\n");
		return;
	}

	if (!Q_strcasecmp (arg, "next"))
	{
		if (mus_track > 0)
			CDAudio_Play ((byte) (mus_track + 1), true);
		return;
	}

	CDAudio_Play ((byte) atoi (arg), true);
}

cmd_t Music_Cmd ("music", Music_f);
