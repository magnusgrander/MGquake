// snd_sdl.cpp -- SDL2 audio output device
//
// Replacement for snd_win.cpp.  DirectSound's locked streaming buffer becomes
// SDL_QueueAudio; the rest of the mixer (snd_mix.cpp/snd_dma.cpp) is unchanged in
// behaviour: it mixes ahead of the play cursor and hands the samples to us.

#include "quakedef.h"

extern int desired_speed;
#include "winquake.h"

static SDL_AudioDeviceID	snd_device = 0;
static SDL_AudioSpec		snd_obtained;

// number of sample pairs we will let queue up before the mixer stops running ahead
#define SND_QUEUE_PAIRS		2048

int SNDDMA_QueuedPairs (void)
{
	if (!snd_device) return 0;

	// 2 channels * 2 bytes per sample pair
	return (int) (SDL_GetQueuedAudioSize (snd_device) / 4);
}


void SNDDMA_Clear (void)
{
	if (!snd_device) return;

	SDL_ClearQueuedAudio (snd_device);
}


void SNDDMA_Queue (const short *samples, int pairs)
{
	if (!snd_device || pairs <= 0) return;

	// drop anything over our high-water mark rather than growing without bound
	if (SNDDMA_QueuedPairs () > SND_QUEUE_PAIRS * 4)
		return;

	SDL_QueueAudio (snd_device, samples, pairs * 4);
}


bool SNDDMA_Init (void)
{
	SDL_AudioSpec want;

	if (snd_device)
	{
		SDL_CloseAudioDevice (snd_device);
		snd_device = 0;
	}

	if (SDL_InitSubSystem (SDL_INIT_AUDIO) != 0)
	{
		Con_Printf ("SNDDMA_Init: %s\n", SDL_GetError ());
		return false;
	}

	Q_memset (&want, 0, sizeof (want));

	want.freq = desired_speed;
	want.format = AUDIO_S16SYS;
	want.channels = 2;
	want.samples = 1024;
	want.callback = NULL;			// we push with SDL_QueueAudio

	snd_device = SDL_OpenAudioDevice (NULL, 0, &want, &snd_obtained, 0);

	if (!snd_device)
	{
		Con_Printf ("SNDDMA_Init: %s\n", SDL_GetError ());
		return false;
	}

	SDL_PauseAudioDevice (snd_device, 0);

	// fill in the shared memory descriptor
	shm = &sn;

	shm->channels = 2;
	shm->samplebits = 16;
	shm->speed = snd_obtained.freq;
	shm->samples = SND_QUEUE_PAIRS * shm->channels;
	shm->samplepos = 0;
	shm->submission_chunk = 1;
	shm->buffer = NULL;

	Con_Printf ("%5d stereo\n", shm->channels - 1);
	Con_Printf ("%5d samples\n", shm->samples);
	Con_Printf ("%5d samplepos\n", shm->samplepos);
	Con_Printf ("%5d samplebits\n", shm->samplebits);
	Con_Printf ("%5d submission_chunk\n", shm->submission_chunk);
	Con_Printf ("%5d speed\n", shm->speed);

	return true;
}


int SNDDMA_GetDMAPos (void)
{
	// total number of sample pairs the device has consumed
	int played = paintedtime - SNDDMA_QueuedPairs ();

	if (played < 0) played = 0;

	return played;
}


void SNDDMA_Shutdown (void)
{
	if (snd_device)
	{
		SDL_ClearQueuedAudio (snd_device);
		SDL_CloseAudioDevice (snd_device);
		snd_device = 0;
	}

	shm = 0;
}
