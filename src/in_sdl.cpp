// in_sdl.cpp -- SDL2 mouse, keyboard and joystick code
//
// Replacement for in_win.cpp.  The DirectInput/SetCursorPos machinery becomes
// SDL relative mouse mode; all events are pumped from IN_ProcessEvents (which the
// main loop calls from Sys_SendKeyEvents).

#include "quakedef.h"
#include "winquake.h"

// mouse variables
cvar_t m_filter ("m_filter", "0");
cvar_t m_look ("m_look", "1", CVAR_ARCHIVE);
cvar_t m_boost ("m_boost", "1", CVAR_ARCHIVE);
cvar_t m_directinput ("m_directinput", "1", CVAR_ARCHIVE);

// consistency with stock Win/GL Quake
cvar_t m_accellevel ("m_accellevel", "0", CVAR_ARCHIVE);
cvar_t m_accelthreshold1 ("m_accelthreshold1", "0", CVAR_ARCHIVE);
cvar_t m_accelthreshold2 ("m_accelthreshold2", "0", CVAR_ARCHIVE);

int		mouse_buttons;
int		mouse_oldbuttonstate;
int		mouse_x, mouse_y, old_mouse_x, old_mouse_y, mx_accum, my_accum;

bool	mouseactive;
static bool	mouseshowtoggle = 1;
static bool	mouseactivatetoggle = false;

// joystick
cvar_t	in_joystick ("joystick", "0", CVAR_ARCHIVE);
cvar_t	joy_name ("joyname", "joystick");
cvar_t	joy_advanced ("joyadvanced", "0");
cvar_t	joy_advaxisx ("joyadvaxisx", "0");
cvar_t	joy_advaxisy ("joyadvaxisy", "0");
cvar_t	joy_advaxisz ("joyadvaxisz", "0");
cvar_t	joy_advaxisr ("joyadvaxisr", "0");
cvar_t	joy_advaxisu ("joyadvaxisu", "0");
cvar_t	joy_advaxisv ("joyadvaxisv", "0");
cvar_t	joy_forwardthreshold ("joyforwardthreshold", "0.15");
cvar_t	joy_sidethreshold ("joysidethreshold", "0.15");
cvar_t	joy_pitchthreshold ("joypitchthreshold", "0.15");
cvar_t	joy_yawthreshold ("joyyawthreshold", "0.15");
cvar_t	joy_forwardsensitivity ("joyforwardsensitivity", "-1.0");
cvar_t	joy_sidesensitivity ("joysidesensitivity", "-1.0");
cvar_t	joy_pitchsensitivity ("joypitchsensitivity", "1.0");
cvar_t	joy_yawsensitivity ("joyyawsensitivity", "-1.0");
cvar_t	joy_wwhack1 ("joywwhack1", "0.0");
cvar_t	joy_wwhack2 ("joywwhack2", "0.0");

bool	joy_avail = false;
static SDL_GameController *joy_controller = NULL;
static unsigned int joy_oldbuttonstate = 0;

void Joy_AdvancedUpdate_f (void);


/*
===========
Force_CenterView_f
===========
*/
void Force_CenterView_f (void)
{
	cl.viewangles[PITCH] = 0;
}


/*
===========
IN_UpdateClipCursor
===========
*/
void IN_UpdateClipCursor (void)
{
	// SDL relative mouse mode keeps the pointer inside the window for us
}


/*
===========
IN_ShowMouse / IN_HideMouse
===========
*/
void IN_ShowMouse (void)
{
	if (!mouseshowtoggle)
	{
		SDL_ShowCursor (SDL_ENABLE);
		mouseshowtoggle = 1;
	}
}


void IN_HideMouse (void)
{
	if (mouseshowtoggle)
	{
		SDL_ShowCursor (SDL_DISABLE);
		mouseshowtoggle = 0;
	}
}


/*
===========
IN_ActivateMouse
===========
*/
void IN_ActivateMouse (void)
{
	mouseactivatetoggle = true;

	if (!mouseinitialized) return;

	SDL_SetRelativeMouseMode (SDL_TRUE);
	SDL_SetWindowGrab (vid_Window, SDL_TRUE);

	mouseactive = true;

	mx_accum = 0;
	my_accum = 0;
}


/*
===========
IN_SetQuakeMouseState
===========
*/
void IN_SetQuakeMouseState (void)
{
	if (mouseactivatetoggle)
		IN_ActivateMouse ();
}


/*
===========
IN_DeactivateMouse
===========
*/
void IN_DeactivateMouse (void)
{
	mouseactivatetoggle = false;

	if (!mouseinitialized) return;

	if (vid_Window)
	{
		SDL_SetRelativeMouseMode (SDL_FALSE);
		SDL_SetWindowGrab (vid_Window, SDL_FALSE);
	}

	mouseactive = false;
}


/*
===========
IN_RestoreOriginalMouseState
===========
*/
void IN_RestoreOriginalMouseState (void)
{
	if (mouseactivatetoggle)
	{
		IN_DeactivateMouse ();
		mouseactivatetoggle = true;
	}

	// flush any pending relative motion so we don't get a jump
	SDL_PumpEvents ();
	SDL_GetRelativeMouseState (NULL, NULL);
}


/*
===========
IN_KeyEvent
===========
*/
static void IN_KeyEvent (int key, bool down)
{
	// text input goes via SDL_TEXTINPUT (see IN_ProcessEvents); this handles the
	// physical keys so that binds and console editing behave as they did
	if (key) Key_Event (key, down);
}


/*
===========
MapKey -- SDL scancode to a Quake key number
===========
*/
int MapKey (int scancode)
{
	switch (scancode)
	{
	case SDL_SCANCODE_TAB:			return K_TAB;
	case SDL_SCANCODE_RETURN:		return K_ENTER;
	case SDL_SCANCODE_KP_ENTER:		return K_ENTER;
	case SDL_SCANCODE_ESCAPE:		return K_ESCAPE;
	case SDL_SCANCODE_SPACE:		return K_SPACE;
	case SDL_SCANCODE_BACKSPACE:	return K_BACKSPACE;
	case SDL_SCANCODE_UP:			return K_UPARROW;
	case SDL_SCANCODE_DOWN:			return K_DOWNARROW;
	case SDL_SCANCODE_LEFT:			return K_LEFTARROW;
	case SDL_SCANCODE_RIGHT:		return K_RIGHTARROW;
	case SDL_SCANCODE_LALT:			return K_ALT;
	case SDL_SCANCODE_RALT:			return K_ALT;
	case SDL_SCANCODE_LCTRL:		return K_CTRL;
	case SDL_SCANCODE_RCTRL:		return K_CTRL;
	case SDL_SCANCODE_LSHIFT:		return K_SHIFT;
	case SDL_SCANCODE_RSHIFT:		return K_SHIFT;
	case SDL_SCANCODE_F1:			return K_F1;
	case SDL_SCANCODE_F2:			return K_F2;
	case SDL_SCANCODE_F3:			return K_F3;
	case SDL_SCANCODE_F4:			return K_F4;
	case SDL_SCANCODE_F5:			return K_F5;
	case SDL_SCANCODE_F6:			return K_F6;
	case SDL_SCANCODE_F7:			return K_F7;
	case SDL_SCANCODE_F8:			return K_F8;
	case SDL_SCANCODE_F9:			return K_F9;
	case SDL_SCANCODE_F10:			return K_F10;
	case SDL_SCANCODE_F11:			return K_F11;
	case SDL_SCANCODE_F12:			return K_F12;
	case SDL_SCANCODE_INSERT:		return K_INS;
	case SDL_SCANCODE_DELETE:		return K_DEL;
	case SDL_SCANCODE_PAGEDOWN:		return K_PGDN;
	case SDL_SCANCODE_PAGEUP:		return K_PGUP;
	case SDL_SCANCODE_HOME:			return K_HOME;
	case SDL_SCANCODE_END:			return K_END;
	case SDL_SCANCODE_PAUSE:		return K_PAUSE;

	case SDL_SCANCODE_0:			return '0';
	case SDL_SCANCODE_1:			return '1';
	case SDL_SCANCODE_2:			return '2';
	case SDL_SCANCODE_3:			return '3';
	case SDL_SCANCODE_4:			return '4';
	case SDL_SCANCODE_5:			return '5';
	case SDL_SCANCODE_6:			return '6';
	case SDL_SCANCODE_7:			return '7';
	case SDL_SCANCODE_8:			return '8';
	case SDL_SCANCODE_9:			return '9';

	case SDL_SCANCODE_A:			return 'a';
	case SDL_SCANCODE_B:			return 'b';
	case SDL_SCANCODE_C:			return 'c';
	case SDL_SCANCODE_D:			return 'd';
	case SDL_SCANCODE_E:			return 'e';
	case SDL_SCANCODE_F:			return 'f';
	case SDL_SCANCODE_G:			return 'g';
	case SDL_SCANCODE_H:			return 'h';
	case SDL_SCANCODE_I:			return 'i';
	case SDL_SCANCODE_J:			return 'j';
	case SDL_SCANCODE_K:			return 'k';
	case SDL_SCANCODE_L:			return 'l';
	case SDL_SCANCODE_M:			return 'm';
	case SDL_SCANCODE_N:			return 'n';
	case SDL_SCANCODE_O:			return 'o';
	case SDL_SCANCODE_P:			return 'p';
	case SDL_SCANCODE_Q:			return 'q';
	case SDL_SCANCODE_R:			return 'r';
	case SDL_SCANCODE_S:			return 's';
	case SDL_SCANCODE_T:			return 't';
	case SDL_SCANCODE_U:			return 'u';
	case SDL_SCANCODE_V:			return 'v';
	case SDL_SCANCODE_W:			return 'w';
	case SDL_SCANCODE_X:			return 'x';
	case SDL_SCANCODE_Y:			return 'y';
	case SDL_SCANCODE_Z:			return 'z';

	case SDL_SCANCODE_MINUS:		return '-';
	case SDL_SCANCODE_EQUALS:		return '=';
	case SDL_SCANCODE_LEFTBRACKET:	return '[';
	case SDL_SCANCODE_RIGHTBRACKET:	return ']';
	case SDL_SCANCODE_BACKSLASH:	return '\\';
	case SDL_SCANCODE_SEMICOLON:	return ';';
	case SDL_SCANCODE_APOSTROPHE:	return '\'';
	case SDL_SCANCODE_GRAVE:		return '`';
	case SDL_SCANCODE_COMMA:		return ',';
	case SDL_SCANCODE_PERIOD:		return '.';
	case SDL_SCANCODE_SLASH:		return '/';

	case SDL_SCANCODE_KP_0:			return '0';
	case SDL_SCANCODE_KP_1:			return '1';
	case SDL_SCANCODE_KP_2:			return '2';
	case SDL_SCANCODE_KP_3:			return '3';
	case SDL_SCANCODE_KP_4:			return '4';
	case SDL_SCANCODE_KP_5:			return '5';
	case SDL_SCANCODE_KP_6:			return '6';
	case SDL_SCANCODE_KP_7:			return '7';
	case SDL_SCANCODE_KP_8:			return '8';
	case SDL_SCANCODE_KP_9:			return '9';
	case SDL_SCANCODE_KP_PERIOD:	return '.';
	case SDL_SCANCODE_KP_DIVIDE:	return '/';
	case SDL_SCANCODE_KP_MULTIPLY:	return '*';
	case SDL_SCANCODE_KP_MINUS:		return '-';
	case SDL_SCANCODE_KP_PLUS:		return '=';

	default:
		return 0;
	}
}


/*
===========
IN_ProcessEvents
===========
*/
void IN_ProcessEvents (void)
{
	SDL_Event event;

	// while the app is in the background we still pump (so that focus changes are
	// seen) but we discard the input
	while (SDL_PollEvent (&event))
	{
		switch (event.type)
		{
		case SDL_QUIT:
			Sys_Quit ();
			break;

		case SDL_WINDOWEVENT:
			switch (event.window.event)
			{
			case SDL_WINDOWEVENT_FOCUS_GAINED:
				AppActivate (true, false);
				break;

			case SDL_WINDOWEVENT_FOCUS_LOST:
				AppActivate (false, false);
				break;

			case SDL_WINDOWEVENT_MINIMIZED:
				Minimized = true;
				break;

			case SDL_WINDOWEVENT_RESTORED:
				Minimized = false;
				break;

			case SDL_WINDOWEVENT_SIZE_CHANGED:
			case SDL_WINDOWEVENT_RESIZED:
				glwidth = event.window.data1;
				glheight = event.window.data2;
				window_width = glwidth;
				window_height = glheight;
				VID_UpdateWindowStatus ();
				vid.recalc_refdef = 1;
				break;

			case SDL_WINDOWEVENT_MOVED:
				window_x = event.window.data1;
				window_y = event.window.data2;
				break;

			case SDL_WINDOWEVENT_CLOSE:
				// the SDL_QUIT event handles the shutdown
				break;
			}
			break;

		case SDL_KEYDOWN:
			if (event.key.repeat) break;	// Quake does its own key repeat
			{
				int key = MapKey (event.key.keysym.scancode);
				if (key) IN_KeyEvent (key, true);
			}
			break;

		case SDL_KEYUP:
			{
				int key = MapKey (event.key.keysym.scancode);
				if (key) IN_KeyEvent (key, false);
			}
			break;

		case SDL_TEXTINPUT:
			// character input for the console and chat; keys.cpp handles ASCII only
			if (key_dest != key_game)
			{
				for (char *c = event.text.text; *c; c++)
				{
					if ((byte) *c >= 32 && (byte) *c < 127)
						Key_Event ((byte) *c, true);
				}
			}
			break;

		case SDL_MOUSEMOTION:
			// relative mode reports motion as xrel/yrel; accumulate and apply in IN_Move
			if (mouseactive)
			{
				mx_accum += event.motion.xrel;
				my_accum += event.motion.yrel;
			}
			break;

		case SDL_MOUSEBUTTONDOWN:
		case SDL_MOUSEBUTTONUP:
			{
				int button = 0;

				switch (event.button.button)
				{
				case SDL_BUTTON_LEFT:	button = 0; break;
				case SDL_BUTTON_RIGHT:	button = 1; break;
				case SDL_BUTTON_MIDDLE:	button = 2; break;
				case SDL_BUTTON_X1:		button = 3; break;
				case SDL_BUTTON_X2:		button = 4; break;
				}

				bool down = (event.type == SDL_MOUSEBUTTONDOWN);

				// always track button state, so that releasing the mouse while a
				// button is held doesn't leave it stuck down
				if (down) mouse_oldbuttonstate |= (1 << button);
				else mouse_oldbuttonstate &= ~(1 << button);

				if (down || mouseactive)
					Key_Event (K_MOUSE1 + button, down);
			}
			break;

		case SDL_MOUSEWHEEL:
			if (event.wheel.y > 0)
			{
				Key_Event (K_MWHEELUP, true);
				Key_Event (K_MWHEELUP, false);
			}
			else if (event.wheel.y < 0)
			{
				Key_Event (K_MWHEELDOWN, true);
				Key_Event (K_MWHEELDOWN, false);
			}
			break;

		case SDL_CONTROLLERBUTTONDOWN:
		case SDL_CONTROLLERBUTTONUP:
			Key_Event (K_JOY1 + event.cbutton.button, event.type == SDL_CONTROLLERBUTTONDOWN);
			break;
		}
	}
}


/*
===========
IN_MouseEvent
===========
*/
/*
===========
IN_Commands

button state is fed straight to Key_Event from the event pump, so there's
nothing to poll here
===========
*/
void IN_Commands (void)
{
}


void IN_MouseEvent (int mstate)
{
	int i;

	if (mouseactive)
	{
		// perform button actions
		for (i = 0; i < mouse_buttons; i++)
		{
			if ((mstate & (1 << i)) && !(mouse_oldbuttonstate & (1 << i))) Key_Event (K_MOUSE1 + i, true);
			if (!(mstate & (1 << i)) && (mouse_oldbuttonstate & (1 << i))) Key_Event (K_MOUSE1 + i, false);
		}

		mouse_oldbuttonstate = mstate;
	}
}


/*
===========
IN_MouseMove
===========
*/
void IN_MouseMove (usercmd_t *cmd)
{
	int	mx, my;

	if (!mouseactive) return;

	// take the accumulated relative motion
	mx = mx_accum * m_boost.value;
	my = my_accum * m_boost.value;

	mx_accum = 0;
	my_accum = 0;

	// don't update if not in-game (possible cheat potential)
	if (key_dest == key_game)
	{
		// add acceleration parameters
		if (m_accellevel.integer > 0)
		{
			int oldmx = mx;
			int oldmy = my;

			if (oldmx > m_accelthreshold1.integer) mx *= 2;
			if (oldmx < -m_accelthreshold1.integer) mx *= 2;
			if (oldmy > m_accelthreshold1.integer) my *= 2;
			if (oldmy < -m_accelthreshold1.integer) my *= 2;

			if (m_accellevel.integer > 1)
			{
				if (oldmx > m_accelthreshold2.integer) mx *= 2;
				if (oldmx < -m_accelthreshold2.integer) mx *= 2;
				if (oldmy > m_accelthreshold2.integer) my *= 2;
				if (oldmy < -m_accelthreshold2.integer) my *= 2;
			}
		}

		if (m_filter.value)
		{
			mouse_x = (mx + old_mouse_x) * 0.5;
			mouse_y = (my + old_mouse_y) * 0.5;
		}
		else
		{
			mouse_x = mx;
			mouse_y = my;
		}

		old_mouse_x = mx;
		old_mouse_y = my;

		mouse_x *= sensitivity.value;
		mouse_y *= sensitivity.value;

		// add mouse X/Y movement to cmd
		if ((in_strafe.state & 1) || (lookstrafe.value && ((in_mlook.state & 1) || m_look.value)))
			cmd->sidemove += m_side.value * mouse_x;
		else cl.viewangles[YAW] -= m_yaw.value * mouse_x;

		// don't drift pitch back if freelooking
		if ((in_mlook.state & 1) || m_look.value) V_StopPitchDrift ();

		// allow cvar controlled free-looking as well as by using +mlook
		if (((in_mlook.state & 1) || m_look.value) && !(in_strafe.state & 1))
		{
			cl.viewangles[PITCH] += m_pitch.value * mouse_y;

			if (cl.viewangles[PITCH] > 80) cl.viewangles[PITCH] = 80;
			if (cl.viewangles[PITCH] < -70) cl.viewangles[PITCH] = -70;
		}
		else
		{
			if ((in_strafe.state & 1) && noclip_anglehack)
				cmd->upmove -= m_forward.value * mouse_y;
			else cmd->forwardmove -= m_forward.value * mouse_y;
		}
	}
}


/*
===========
IN_Move
===========
*/
static void IN_JoyMove (usercmd_t *cmd);

void IN_Move (usercmd_t *cmd)
{
	if (ActiveApp && !Minimized)
	{
		IN_MouseMove (cmd);
		IN_JoyMove (cmd);
	}
}


/*
===========
IN_Accumulate
===========
*/
void IN_Accumulate (void)
{
	// relative motion is accumulated from the event stream; nothing to do here
}


/*
===================
IN_ClearStates
===================
*/
void IN_ClearStates (void)
{
	if (mouseactive)
	{
		mx_accum = 0;
		my_accum = 0;
		mouse_oldbuttonstate = 0;
	}

	SDL_PumpEvents ();
	SDL_GetRelativeMouseState (NULL, NULL);
}


/*
===============
IN_StartupJoystick
===============
*/
void IN_StartupJoystick (void)
{
	joy_avail = false;

	if (COM_CheckParm ("-nojoy")) return;

	if (SDL_InitSubSystem (SDL_INIT_GAMECONTROLLER) != 0)
	{
		Con_Printf ("\njoystick not found -- %s\n\n", SDL_GetError ());
		return;
	}

	int numjoys = SDL_NumJoysticks ();

	for (int i = 0; i < numjoys && !joy_avail; i++)
	{
		if (!SDL_IsGameController (i)) continue;

		joy_controller = SDL_GameControllerOpen (i);

		if (joy_controller)
		{
			joy_avail = true;
			Con_Printf ("\njoystick detected: %s\n\n", SDL_GameControllerName (joy_controller));
		}
	}

	if (!joy_avail)
		Con_Printf ("\njoystick not found\n\n");
}


void Joy_AdvancedUpdate_f (void)
{
}


/*
===========
RawValuePointer / IN_JoyMove
===========
*/
void IN_JoyMove (usercmd_t *cmd)
{
	if (!joy_avail || !joy_controller || !in_joystick.integer) return;

	// sticks
	float lx = SDL_GameControllerGetAxis (joy_controller, SDL_CONTROLLER_AXIS_LEFTX) / 32768.0f;
	float ly = SDL_GameControllerGetAxis (joy_controller, SDL_CONTROLLER_AXIS_LEFTY) / 32768.0f;
	float rx = SDL_GameControllerGetAxis (joy_controller, SDL_CONTROLLER_AXIS_RIGHTX) / 32768.0f;
	float ry = SDL_GameControllerGetAxis (joy_controller, SDL_CONTROLLER_AXIS_RIGHTY) / 32768.0f;

	if (fabs (ly) > joy_forwardthreshold.value)
		cmd->forwardmove += ly * joy_forwardsensitivity.value * 200;

	if (fabs (lx) > joy_sidethreshold.value)
		cmd->sidemove += lx * joy_sidesensitivity.value * 200;

	if (fabs (rx) > joy_yawthreshold.value)
		cl.viewangles[YAW] -= rx * joy_yawsensitivity.value;

	if (fabs (ry) > joy_pitchthreshold.value)
		cl.viewangles[PITCH] += ry * joy_pitchsensitivity.value;

	// buttons are delivered as events; nothing to poll here
}


/*
===========
IN_Init / IN_Shutdown
===========
*/
cmd_t Force_CenterView_f_Cmd ("force_centerview", Force_CenterView_f);
cmd_t Joy_AdvancedUpdate_f_Cmd ("joyadvancedupdate", Joy_AdvancedUpdate_f);

void IN_Init (void)
{
	if (!COM_CheckParm ("-nomouse"))
	{
		mouseinitialized = true;
		mouse_buttons = 8;
	}

	IN_StartupJoystick ();

	// if a fullscreen video mode was set before the mouse was initialized,
	// set the mouse state appropriately
	if (mouseactivatetoggle) IN_ActivateMouse ();
}


void IN_Shutdown (void)
{
	IN_DeactivateMouse ();
	IN_ShowMouse ();

	if (joy_controller)
	{
		SDL_GameControllerClose (joy_controller);
		joy_controller = NULL;
	}
}


/*
===========
AppActivate
===========
*/
void AppActivate (bool fActive, bool minimize)
{
	static bool sound_active;

	ActiveApp = fActive;
	Minimized = minimize;

	// the mixer keeps running; SDL pauses the device for us while we're in the
	// background on most platforms, and Quake itself pauses its own sounds
	if (!ActiveApp) sound_active = false;
	else sound_active = true;

	if (fActive)
	{
		IN_ActivateMouse ();
		IN_HideMouse ();

		// needed to reestablish the correct viewports
		vid.recalc_refdef = 1;
	}
	else
	{
		IN_DeactivateMouse ();
		IN_ShowMouse ();
	}
}
