// mp3_null.cpp -- background music stub
//
// dshow_mp3.cpp used DirectShow to stream the Quake II style MP3 soundtrack.  The
// port keeps the interface so that the menu code still works, but there is no
// playback backend.

#include "quakedef.h"

cvar_t ds_musicdir ("ds_musicdir", "music", CVAR_ARCHIVE);

void DS_Init (void) {}
void DS_Shutdown (void) {}
bool DS_Play (int track, bool looping) { UNUSED (track); UNUSED (looping); return false; }
void DS_Stop (void) {}
void DS_Pause (void) {}
void DS_Resume (void) {}
void DS_ChangeVolume (void) {}
void DS_Event (void) {}
