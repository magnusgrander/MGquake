


#include "quakedef.h"

#include <sys/stat.h>
#include <dirent.h>
#include <time.h>
#include "menu_common.h"
#include "winquake.h"


extern cvar_t host_savedir;
extern char *SkillNames[];

/*
========================================================================================================================

					SINGLE PLAYER MENU

========================================================================================================================
*/


void Menu_SPNewGame (void)
{
	if (sv.active)
		if (!Menu_MessageBox ("Are you sure you want to\nstart a new game?\n"))
			return;

	key_dest = key_game;

	if (sv.active) Cbuf_AddText ("disconnect\n");

	// ensure cvars are appropriate for SP
	Cvar_Set ("deathmatch", 0.0f);
	Cvar_Set ("coop", 0.0f);
	Cvar_Set ("teamplay", 0.0f);

	Cbuf_AddText ("maxplayers 1\n");
	Cbuf_AddText ("map start\n");
}


void Menu_InitSPMenu (void)
{
	menu_Singleplayer.AddOption (new CQMenuBanner ("menu/ttl_sgl.lmp"));
	menu_Singleplayer.AddOption (new CQMenuTitle ("Single Player Options"));
	menu_Singleplayer.AddOption (new CQMenuCommand ("Start a New Game", Menu_SPNewGame));
	menu_Singleplayer.AddOption (new CQMenuSpacer (DIVIDER_LINE));
	menu_Singleplayer.AddOption (new CQMenuSubMenu ("Load a Previously Saved Game", &menu_Load));
	menu_Singleplayer.AddOption (new CQMenuSpacer ());
	menu_Singleplayer.AddOption (new CQMenuSubMenu ("Save the Current Game", &menu_Save));
}


/*
========================================================================================================================

					SAVE/LOAD MENUS

========================================================================================================================
*/

#define MAX_SAVE_DISPLAY	20
int NumSaves = 0;

bool savelistchanged = true;

CScrollBoxProvider *SaveScrollbox = NULL;
CScrollBoxProvider *LoadScrollbox = NULL;
CScrollBoxProvider *ActiveScrollbox = NULL;

void Menu_SaveLoadOnDraw (int y, int itemnum);
void Menu_SaveLoadOnHover (int initialy, int y, int itemnum);
void Menu_SaveLoadOnEnter (int itemnum);


typedef struct save_game_info_s
{
	char mapname[SAVEGAME_COMMENT_LENGTH + 1];
	char kills[64];
	int skill;
	char time[64];
	char secrets[64];
	char savetime[64];
	char filename[MAX_OSPATH];
} save_game_info_t;


void GetSaveInfo (FILE *f, char *filename, save_game_info_t *si)
{
	int		j;
	char	name[MAX_OSPATH];
	int		version;
	float	dummy;
	int		stuff_total;
	int		stuff_done;

	// copy the file name
	strcpy (si->filename, filename);

	// read the header comment
	fscanf (f, "%79s\n", name);

	// change _ to space
	for (j = 0; j < SAVEGAME_COMMENT_LENGTH; j++)
		if (name[j] == '_') name[j] = ' ';

	// strip out "kills"
	// (note: per Host_SavegameComment kills always starts at position 22)
	name[22] = 0;

	// copy in the map name
	strncpy (si->mapname, name, SAVEGAME_COMMENT_LENGTH);

	// parse out number of kills
	// (note: per Host_SavegameComment number of kills always starts at position 28)
	sscanf (&name[28], "%i/%i", &stuff_done, &stuff_total);

	// copy to kills
	// note: we did it this way so that we could strip out the whitespace from it.
	// kills numbers are written as %3i, but parsing the array would break if there was > 999 of either
	sprintf (si->kills, "%i/%i", stuff_done, stuff_total);

	// read and skip over spawn parms
	for (j = 0; j < NUM_SPAWN_PARMS; j++)
		fscanf (f, "%f\n", &dummy);

	// read skill as a float, and convert to int
	fscanf (f, "%f\n", &dummy);
	si->skill = (int) (dummy + 0.1);

	// sanity check (in case the save is manually hacked...)
	if (si->skill > 3) si->skill = 3;
	if (si->skill < 0) si->skill = 0;

	// read bsp mapname
	fscanf (f, "%s\n", name);

	if (!si->mapname[0] || si->mapname[0] == 32)
	{
		// not every map has a friendly name
		strncpy (si->mapname, name, SAVEGAME_COMMENT_LENGTH);
		si->mapname[22] = 0;
	}

	// now read time for real as a float
	fscanf (f, "%f\n", &dummy);

	// convert dummy time to real time
	sprintf (si->time, "%02i:%02i", ((int) dummy) / 60, (int) dummy - (((int) dummy) / 60) * 60);

	// initially nothing (differentiate from 0 as there may be genuinely 0)
	stuff_total = -1;
	stuff_done = -1;

	// now parse the rest of the file looking for the other stuff we need
	// NOTE: a single token in the body of a savegame can be far longer than the
	// 64 bytes of si->secrets (a custom mod's "_wad" list, long entity strings,
	// etc) and "fscanf (%s)" has no bounds at all, so scan into a big local
	// buffer with an explicit width instead - the old code smashed the heap
	// while scanning the save directory at startup
	char token[1024];

	while (1)
	{
		// scan into the scratch buffer as a dummy
		if (fscanf (f, "%1023s", token) != 1) break;

		if (!strcmp (token, "\"stuff_total\"") && stuff_total == -1)
		{
			// scan again to get the data
			if (fscanf (f, "%1023s", token) != 1) break;

			// these are stored as floats, so we terminate at the .
			for (j = 0; ; j++)
			{
				if (token[j] == '.' || !token[j])
				{
					token[j] = 0;
					break;
				}
			}

			stuff_total = Q_atoi (&token[1]);
		}

		if (!strcmp (token, "\"stuff_done\"") && stuff_done == -1)
		{
			// scan again to get the data
			if (fscanf (f, "%1023s", token) != 1) break;

			// these are stored as floats, so we terminate at the .
			for (j = 0; ; j++)
			{
				if (token[j] == '.' || !token[j])
				{
					token[j] = 0;
					break;
				}
			}

			stuff_done = Q_atoi (&token[1]);
		}

		// eof
		if (feof (f)) break;

		// got them all
		if (!(stuff_total == -1 || stuff_done == -1)) break;
	}

	if (stuff_total == -1) stuff_total = 0;
	if (stuff_done == -1) stuff_done = 0;

	if (stuff_done > stuff_total) stuff_done = stuff_total;

	sprintf (si->secrets, "%i/%i", stuff_done, stuff_total);

	fclose (f);

	char name2[256];

	// set up the file name for opening
	sprintf (name2, "%s/%s/%s", com_gamedir, host_savedir.string, filename);

	struct stat st;

	if (stat (name2, &st) != 0) return;

	struct tm *lt = localtime (&st.st_mtime);

	sprintf (si->savetime, "%04i-%02i-%02i %02i:%02i", lt->tm_year + 1900, lt->tm_mon + 1, lt->tm_mday, lt->tm_hour, lt->tm_min);
}


class CSaveInfo
{
public:
	CSaveInfo (FILE *f, char *filename)
	{
		GetSaveInfo (f, filename, &this->SaveInfo);
		NumSaves++;
	}

	void UpdateItem (void)
	{
		if (!this->SaveInfo.filename[0]) return;

		// update anything that could change (fixme - also update time when we fix it up above)
		sprintf (this->SaveInfo.kills, "%i/%i", cl.stats[STAT_MONSTERS], cl.stats[STAT_TOTALMONSTERS]);
		sprintf (this->SaveInfo.mapname, "%s", cl.levelname);
		sprintf (this->SaveInfo.secrets, "%i/%i", cl.stats[STAT_SECRETS], cl.stats[STAT_TOTALSECRETS]);
		this->SaveInfo.skill = (int) skill.value;
		sprintf (this->SaveInfo.time, "%02i:%02i", (int) (cl.time / 60), (int) (cl.time - (int) (cl.time / 60) * 60));
	}

	CSaveInfo (void)
	{
		strcpy (this->SaveInfo.mapname, "<< New SaveGame >>");

		// hack - we'll use this to identift this item in the OnHover function
		this->SaveInfo.filename[0] = 0;
		NumSaves++;
	}

	~CSaveInfo ()
	{
		// cascade destructors along the list
		if (this->Next)
		{
			delete this->Next;
			this->Next = NULL;
		}
	}

	CSaveInfo *Next;
	save_game_info_t SaveInfo;
};


CSaveInfo *SaveInfoList = NULL;
CSaveInfo **SaveInfoArray = NULL;
CSaveInfo **ActiveSaveInfoArray = NULL;


void Menu_SaveLoadAddSave (char *savefile)
{

	// attempt to open it
	// FUCK YOU!  I forgot to add in host_savedir here...
	FILE *f = fopen (va ("%s/%s/%s", com_gamedir, host_savedir.string, savefile), "r");
	int version;

	// failed to open (we don't expect this to happen)
	if (!f) return;

	// check the version
	fscanf (f, "%i\n", &version);

	// check the version
	if (version != SAVEGAME_VERSION)
	{
		fclose (f);
		return;
	}

	CSaveInfo *si = new CSaveInfo (f, savefile);

	// chain in reverse order so that most recent will be on top
	si->Next = SaveInfoList;
	SaveInfoList = si;
}


void Menu_SaveLoadScanSaves (void)
{
	if (!savelistchanged) return;

	// destroy the previous list
	if (SaveInfoList)
	{
		delete SaveInfoList;
		SaveInfoList = NULL;
	}

	if (SaveInfoArray)
	{
		Heap_QFreeFast (SaveInfoArray);
		SaveInfoArray = NULL;
		ActiveSaveInfoArray = NULL;
	}

	if (SaveScrollbox)
	{
		delete SaveScrollbox;
		SaveScrollbox = NULL;
	}

	if (LoadScrollbox)
	{
		delete LoadScrollbox;
		LoadScrollbox = NULL;
	}

	ActiveScrollbox = NULL;

	// no saves yet
	NumSaves = 0;

	// make the save directory
	COM_CheckContentDirectory (&host_savedir, true);

	// look for the save files
	DIR *savedir = opendir (va ("%s/%s", com_gamedir, host_savedir.string));

	if (savedir)
	{
		struct dirent *ent;

		while ((ent = readdir (savedir)) != NULL)
		{
			int len = strlen (ent->d_name);

			if (len < 5) continue;
			if (stricmp (ent->d_name + len - 4, ".sav")) continue;

			Menu_SaveLoadAddSave (ent->d_name);
		}

		closedir (savedir);
	}

	// add the first item for the new save item
	CSaveInfo *si = new CSaveInfo ();
	si->Next = SaveInfoList;
	SaveInfoList = si;

	// now put them all in an array for easy access
	SaveInfoArray = (CSaveInfo **) Heap_QMalloc (sizeof (CSaveInfo *) * NumSaves);
	int SaveIndex = 0;

	for (CSaveInfo *si = SaveInfoList; si; si = si->Next)
	{
		SaveInfoArray[SaveIndex] = si;
		SaveIndex++;
	}

	// create the scrollbox providers
	// save and load need separate providers as they have slightly different lists
	SaveScrollbox = new CScrollBoxProvider (NumSaves, MAX_SAVE_DISPLAY, 22);
	SaveScrollbox->SetDrawItemCallback (Menu_SaveLoadOnDraw);
	SaveScrollbox->SetHoverItemCallback (Menu_SaveLoadOnHover);
	SaveScrollbox->SetEnterItemCallback (Menu_SaveLoadOnEnter);

	// note that numsaves is *always* guaranteed to be at least 1 as we added the "new savegame" item
	LoadScrollbox = new CScrollBoxProvider (NumSaves - 1, MAX_SAVE_DISPLAY, 22);
	LoadScrollbox->SetDrawItemCallback (Menu_SaveLoadOnDraw);
	LoadScrollbox->SetHoverItemCallback (Menu_SaveLoadOnHover);
	LoadScrollbox->SetEnterItemCallback (Menu_SaveLoadOnEnter);

	// same list now
	savelistchanged = false;
}


void Menu_SaveLoadCheckSavedir (void)
{
	static char oldsavedir[128] = {0};

	// no change here
	if (!stricmp (oldsavedir, host_savedir.string)) return;

	// copy out
	strncpy (oldsavedir, host_savedir.string, 127);

	// dirty the list
	savelistchanged = true;
}


void Menu_SaveCustomEnter (void)
{
	if (!sv.active || cl.intermission || svs.maxclients != 1 || cl.stats[STAT_HEALTH] <= 0)
	{
		// can't save
		menu_soundlevel = m_sound_deny;
		return;
	}

	// scan the saves
	Menu_SaveLoadCheckSavedir ();
	Menu_SaveLoadScanSaves ();

	// set the active array to the full list
	ActiveSaveInfoArray = SaveInfoArray;
	ActiveScrollbox = SaveScrollbox;
}


void Menu_LoadCustomEnter (void)
{
	// scan the saves
	Menu_SaveLoadCheckSavedir ();
	Menu_SaveLoadScanSaves ();

	// begin the active array at the second item (skip over the "new savegame" item)
	ActiveSaveInfoArray = &SaveInfoArray[1];
	ActiveScrollbox = LoadScrollbox;

	// check number of saves - if 0, sound a deny
	if (!SaveInfoList) menu_soundlevel = m_sound_deny;
}


void Draw_Mapshot (char *name, int x, int y);

void Menu_SaveLoadOnHover (int initialy, int y, int itemnum)
{
	// highlight bar
	Menu_HighlightBar (-174, y, 172);

	// hack - used to identify the "new savegame" item
	if (!ActiveSaveInfoArray[itemnum]->SaveInfo.filename[0])
	{
		// new savegame
		Draw_Mapshot (NULL, (vid.width - 320) / 2 + 208, initialy + 8);
		Menu_PrintWhite (220, initialy + 145, "Current Stats");
		Menu_Print (218, initialy + 160, DIVIDER_LINE);
		Menu_Print (220, initialy + 175, va ("Kills:   %i/%i", cl.stats[STAT_MONSTERS], cl.stats[STAT_TOTALMONSTERS]));
		Menu_Print (220, initialy + 187, va ("Secrets: %i/%i", cl.stats[STAT_SECRETS], cl.stats[STAT_TOTALSECRETS]));
		Menu_Print (220, initialy + 199, va ("Skill:   %s", SkillNames[(int) skill.value]));
		Menu_Print (220, initialy + 211, va ("Time:    %02i:%02i", (int) (cl.time / 60), (int) (cl.time - (int) (cl.time / 60) * 60)));
	}
	else
	{
		// existing save game
		Draw_Mapshot (va ("%s/%s", host_savedir.string, ActiveSaveInfoArray[itemnum]->SaveInfo.filename), (vid.width - 320) / 2 + 208, initialy + 8);
		Menu_PrintWhite (220, initialy + 145, "Savegame Info");
		Menu_Print (218, initialy + 160, DIVIDER_LINE);
		Menu_Print (220, initialy + 175, va ("Kills:   %s", ActiveSaveInfoArray[itemnum]->SaveInfo.kills));
		Menu_Print (220, initialy + 187, va ("Secrets: %s", ActiveSaveInfoArray[itemnum]->SaveInfo.secrets));
		Menu_Print (220, initialy + 199, va ("Skill:   %s", SkillNames[ActiveSaveInfoArray[itemnum]->SaveInfo.skill]));
		Menu_Print (220, initialy + 211, va ("Time:    %s", ActiveSaveInfoArray[itemnum]->SaveInfo.time));
		Menu_Print (220, initialy + 221, va ("%s", ActiveSaveInfoArray[itemnum]->SaveInfo.savetime));
	}
}


void Menu_SaveLoadOnDraw (int y, int itemnum)
{
	int xxx = 0;

	// draw the item (not every savegame has a map name)
	if (ActiveSaveInfoArray[itemnum]->SaveInfo.mapname[0] == 32)
		Menu_Print (-8, y, ActiveSaveInfoArray[itemnum]->SaveInfo.filename);
	else if (ActiveSaveInfoArray[itemnum]->SaveInfo.mapname[0])
		Menu_Print (-8, y, ActiveSaveInfoArray[itemnum]->SaveInfo.mapname);
	else Menu_Print (-8, y, ActiveSaveInfoArray[itemnum]->SaveInfo.filename);
}


void Draw_InvalidateMapshot (void);
void Host_DoSavegame (char *savename);

void Menu_SaveLoadOnEnter (int itemnum)
{
	// ensure the folder exists
	COM_CheckContentDirectory (&host_savedir, true);

	if (m_state == m_save)
	{
		if (itemnum == 0)
		{
			int i;

			// generate a new save name
			for (i = 0; i < 99999; i++)
			{
				FILE *f = fopen (va ("%s/%s/save_%05i.sav", com_gamedir, host_savedir.string, i), "r");

				if (!f)
				{
					// save to this one
					Host_DoSavegame (va ("save_%05i", i));

					// dirty the save list
					savelistchanged = true;

					// rescan here and now
					// (note - we should try to position the selection on this item also)
					Menu_SaveLoadScanSaves ();
					break;
				}

				fclose (f);
			}

			if (i == 100000)
				Con_Printf ("Menu_SaveLoadOnEnter: Failed to find a free savegame slot\n");

			// exit menus
			m_state = m_none;
			key_dest = key_game;
			return;
		}

		// overwrite save
		// this message was annoying
		//if (Menu_MessageBox (va ("%s\n\nAre you sure that you want to overwrite this save?", ActiveSaveInfoArray[itemnum]->SaveInfo.filename)))
		{
			// save it
			Host_DoSavegame (ActiveSaveInfoArray[itemnum]->SaveInfo.filename);

			// execute the command buffer now so that we have the save file as valid for the next step
			Cbuf_Execute ();

			// rather than dirtying the entire list we will just update the item
			ActiveSaveInfoArray[itemnum]->UpdateItem ();

			// need to invalidate the mapshot for it too!
			Draw_InvalidateMapshot ();

			// exit menus
			m_state = m_none;
			key_dest = key_game;
		}

		return;
	}

	// exit menus
	m_state = m_none;
	key_dest = key_game;

	// Host_Loadgame_f can't bring up the loading plaque because too much
	// stack space has been used, so do it now
	SCR_BeginLoadingPlaque ();

	// to do - check if client status has changed and if so, display a warning
	Cbuf_AddText (va ("load %s\n", ActiveSaveInfoArray[itemnum]->SaveInfo.filename));
}


void Menu_DirtySaveLoadMenu (void)
{
	// intended to be used when a save is issued from the command line or from QC
	// note - we *COULD* pass this a char * of the save name, check it against
	// the array contents and only update if it's a replacement item...
	savelistchanged = true;
}


int Menu_SaveLoadCustomDraw (int y)
{
	// check for validity, report and get out
	if (m_state == m_save)
	{
		// false if a save cannot be done at this time
		bool validsave = true;

		if (!sv.active)
		{
			Menu_PrintCenter (y + 10, "You cannot save with an inactive local server");
			validsave = false;
		}

		if (cl.intermission)
		{
			Menu_PrintCenter (y + 10, "You cannot save during an intermission");
			validsave = false;
		}

		if (svs.maxclients != 1)
		{
			Menu_PrintCenter (y + 10, "You cannot save a multiplayer game");
			validsave = false;
		}

		if (cl.stats[STAT_HEALTH] <= 0)
		{
			Menu_PrintCenter (y + 10, "You cannot save with a dead player");
			validsave = false;
		}

		if (!validsave)
		{
			Menu_PrintCenter (y + 30, "Press ESC to Exit this Menu");
			return y + 40;
		}
	}
	else
	{
		if (!SaveInfoList)
		{
			Menu_PrintCenter (y + 10, "There are no Saved Games to Load from");
			Menu_PrintCenter (y + 30, "Press ESC to Exit this Menu");
			return y + 40;
		}
	}

	if (ActiveScrollbox)
		y = ActiveScrollbox->DrawItems ((vid.width - 320) / 2 - 24, y);

	return y;
}


void Menu_SaveLoadCustomKey (int key)
{
	if (!SaveInfoList) return;
	if (!ActiveScrollbox) return;

	// get what the position is when we come in here
	int oldcurr = ActiveScrollbox->GetCurrent ();

	switch (key)
	{
	case K_DOWNARROW:
	case K_UPARROW:
		menu_soundlevel = m_sound_nav;

	case K_ENTER:
		// fall through to default here as ActiveScrollbox might go to NULL
		// position don't change anyway so it's cool
		ActiveScrollbox->KeyFunc (key);

	default:
		// position won't change
		return;
	}

	// get what the position is now
	int newcurr = ActiveScrollbox->GetCurrent ();

	// hasn't changed
	if (oldcurr == newcurr) return;

	// fix up the scrollboxes so that the current items track each other
	if (m_state == m_save)
	{
		// load item is one less
		LoadScrollbox->SetCurrent (newcurr - 1);
	}
	else
	{
		// save item is one less
		SaveScrollbox->SetCurrent (newcurr + 1);
	}
}


void Menu_InitSaveLoadMenu (void)
{
	menu_Save.AddOption (new CQMenuBanner ("menu/p_save.lmp"));
	menu_Save.AddOption (new CQMenuTitle ("Save the Current Game"));
	menu_Save.AddOption (new CQMenuCustomEnter (Menu_SaveCustomEnter));
	menu_Save.AddOption (new CQMenuCustomDraw (Menu_SaveLoadCustomDraw));
	menu_Save.AddOption (new CQMenuCustomKey (K_UPARROW, Menu_SaveLoadCustomKey));
	menu_Save.AddOption (new CQMenuCustomKey (K_DOWNARROW, Menu_SaveLoadCustomKey));
	menu_Save.AddOption (new CQMenuCustomKey (K_ENTER, Menu_SaveLoadCustomKey));

	menu_Load.AddOption (new CQMenuBanner ("menu/p_load.lmp"));
	menu_Load.AddOption (new CQMenuTitle ("Load a Previously Saved Game"));
	menu_Load.AddOption (new CQMenuCustomEnter (Menu_LoadCustomEnter));
	menu_Load.AddOption (new CQMenuCustomDraw (Menu_SaveLoadCustomDraw));
	menu_Load.AddOption (new CQMenuCustomKey (K_UPARROW, Menu_SaveLoadCustomKey));
	menu_Load.AddOption (new CQMenuCustomKey (K_DOWNARROW, Menu_SaveLoadCustomKey));
	menu_Load.AddOption (new CQMenuCustomKey (K_ENTER, Menu_SaveLoadCustomKey));

	// the initial scan at runtime can be slow owing to filesystem first access, so
	// run a pre-scan to speed that up a little...
	Menu_SaveLoadCheckSavedir ();
	Menu_SaveLoadScanSaves ();
}


void Menu_SaveLoadInvalidate (void)
{
	// dirty the lists
	savelistchanged = true;

	// rescan
	Menu_SaveLoadCheckSavedir ();
	Menu_SaveLoadScanSaves ();
}



