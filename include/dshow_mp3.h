// dshow_mp3.h -- background music player interface
//
// The original implementation streamed MP3s through DirectShow.  The interface is
// kept so the menu code is unchanged; see src/mp3_null.cpp.

void DS_Init (void);
void DS_Shutdown (void);
bool DS_Play (int track, bool looping);
void DS_Stop (void);
void DS_Pause (void);
void DS_Resume (void);
void DS_ChangeVolume (void);
void DS_Event (void);
