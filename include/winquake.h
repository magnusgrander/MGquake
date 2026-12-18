// winquake.h -- platform layer interface
//
// Originally the Win32-specific Quake header.  In the SDL2/OpenGL port this header
// keeps its historical name (so that the game code that includes it still compiles)
// but describes the SDL2 platform: window, input, activation and video mode state.

#ifndef __WINQUAKE_H
#define __WINQUAKE_H

#include <SDL.h>

// set by the video layer once a window exists
extern SDL_Window		*vid_Window;
extern SDL_GLContext	 vid_GLContext;

extern bool				ActiveApp, Minimized;
extern bool				mouseinitialized;
extern bool				DDActive;
extern bool				vid_initialized;

extern int				window_center_x, window_center_y;
extern int				window_x, window_y, window_width, window_height;

typedef enum {MS_WINDOWED, MS_FULLSCREEN, MS_FULLDIB, MS_UNINIT} modestate_t;

extern modestate_t		modestate;

// input
void IN_ShowMouse (void);
void IN_DeactivateMouse (void);
void IN_HideMouse (void);
void IN_ActivateMouse (void);
void IN_RestoreOriginalMouseState (void);
void IN_SetQuakeMouseState (void);
void IN_MouseEvent (int mstate);
void IN_UpdateClipCursor (void);
void IN_Accumulate (void);
void IN_Move (usercmd_t *cmd);
void IN_Commands (void);
void IN_ClearStates (void);
void IN_Init (void);
void IN_Shutdown (void);
void IN_ProcessEvents (void);
void ClearAllStates (void);

// window state
void AppActivate (bool fActive, bool minimize);
void VID_UpdateWindowStatus (void);
void VID_SetDefaultMode (void);
void VID_Init (byte *palette);
void VID_Shutdown (void);
void VID_Restart (void);
void VID_CheckChanges (void);

// vid_probe.cpp: first-start hardware probe / recommended settings
void VID_AutoConfigure (bool force);
int VID_FindMode (int want_w, int want_h);

// video menu hooks
void Menu_VideoBuild (void);
int  Menu_VideoCustomDraw (int y);
void Menu_VideoCustomEnter (void);

extern unsigned int uiWheelMessage;

#endif
