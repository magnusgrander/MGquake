
// sv_edict.c -- entity dictionary

#include "quakedef.h"

dprograms_t		*progs;
dfunction_t		*pr_functions;
char			*pr_strings;
ddef_t			*pr_fielddefs;
ddef_t			*pr_globaldefs;
dstatement_t	*pr_statements;
globalvars_t	*pr_global_struct;
float			*pr_globals;			// same as pr_global_struct
int				pr_edict_size;	// in bytes

unsigned short		pr_crc;

int		type_size[8] = {1,sizeof(string_t)/4,1,3,1,1,sizeof(func_t)/4,sizeof(void *)/4};

ddef_t *ED_FieldAtOfs (int ofs);

/*
=============
PR_BoundedCopy / PR_StringAt

The savegame writer and the entity-lump/savegame parser both work in fixed-size
buffers and used to sprintf game strings into them unchecked.  id1's strings are all
short so it never mattered; a mod can put an arbitrarily long string in an entity or
a global (level messages, dialogue, scoreboard blobs) and that aborted a save with
"buffer overflow detected" (or silently smashed the stack).  Everything below goes
through these two instead.
=============
*/
static char *PR_BoundedCopy (char *dest, const char *src, int destsize)
{
	int		i;

	if (destsize <= 0) return dest;

	for (i = 0 ; i < destsize - 1 && src[i] ; i++)
		dest[i] = src[i];

	dest[i] = 0;

	return dest;
}


// the string space: the progs strings followed by everything PR_SetString/ED_NewString
// added behind them (see "STRING SPACE" below).  declared up here because PR_StringAt
// has to know where it really ends.
static char *pr_stringpool = NULL;
static int pr_stringpool_size = 0;
static int pr_stringpool_used = 0;

// a string_t from a hacked savegame or a mismatched progs can be out of range.
// NOTE: the upper bound is the *used string space*, not progs->numstrings.  every model
// name (PF_setmodel), every string out of the entities lump (classname, target,
// targetname, message...) and the map name live behind the progs strings; bounding by
// numstrings made ED_Write/ED_WriteGlobals write all of them to savegames as "", which
// is what broke loading (nothing drawn because every "model" was empty, and
// SUB_UseTargets matching every entity because every "targetname" was empty).
static char *PR_StringAt (int ofs)
{
	if (ofs < 0 || ofs >= pr_stringpool_used) return (char *) "";
	return pr_strings + ofs;
}

bool	ED_ParseEpair (void *base, ddef_t *key, char *s);

cvar_t	nomonsters ("nomonsters", "0");
cvar_t	gamecfg ("gamecfg", "0");
cvar_t	scratch1 ("scratch1", "0");
cvar_t	scratch2 ("scratch2", "0");
cvar_t	scratch3 ("scratch3", "0");
cvar_t	scratch4 ("scratch4", "0");
cvar_t	savedgamecfg ("savedgamecfg", "0", CVAR_ARCHIVE);
cvar_t	saved1 ("saved1", "0", CVAR_ARCHIVE);
cvar_t	saved2 ("saved2", "0", CVAR_ARCHIVE);
cvar_t	saved3 ("saved3", "0", CVAR_ARCHIVE);
cvar_t	saved4 ("saved4", "0", CVAR_ARCHIVE);

#define	MAX_FIELD_LEN	64
#define GEFV_CACHESIZE	2

typedef struct {
	ddef_t	*pcache;
	char	field[MAX_FIELD_LEN];
} gefv_cache;

static gefv_cache	gefvCache[GEFV_CACHESIZE] = {{NULL, ""}, {NULL, ""}};

/*
=================
ED_ClearEdict

Sets everything to NULL
=================
*/
void ED_ClearEdict (edict_t *e)
{
	memset (&e->v, 0, progs->entityfields * 4);
	e->free = false;
}

/*
=================
ED_Alloc

Either finds a free edict, or allocates a new one.
Try to avoid reusing an entity that was recently freed, because it
can cause the client to think the entity morphed into something else
instead of being removed and recreated, which can cause interpolated
angles and bad trails.
=================
*/
edict_t *ED_Alloc (void)
{
	int			i;
	edict_t		*e;

	// start on the edict after the clients
	for (i = svs.maxclients + 1; i < sv.num_edicts; i++)
	{
		e = EDICT_NUM (i);

		// the first couple seconds of server time can involve a lot of
		// freeing and allocating, so relax the replacement policy
		if (e->free && (e->freetime < 2 || sv.time - e->freetime > 0.5))
		{
			ED_ClearEdict (e);
			return e;
		}
	}

	if (i == MAX_EDICTS)
	{
		// if we hit the absolute upper limit just pick the one with the lowest free time
		float bestfree = sv.time;
		int bestedict = -1;

		for (i = svs.maxclients + 1; i < sv.num_edicts; i++)
		{
			e = EDICT_NUM (i);

			if (e->free && e->freetime < bestfree)
			{
				bestedict = i;
				bestfree = e->freetime;
			}
		}

		if (bestedict > -1)
		{
			e = EDICT_NUM (bestedict);
			ED_ClearEdict (e);

			return e;
		}

		// no free edicts at all!!!
		Sys_Error ("ED_Alloc: edict count at protocol maximum!");
	}

	// sv.edicts is allocated at its final size by SV_SpawnServer and must never be
	// reallocated (see the comment there), so growing it here is no longer possible.
	// If we get here the protocol limit has been reached.
	if (i >= sv.max_edicts)
		Sys_Error ("ED_Alloc: edict count at protocol maximum!");

	sv.num_edicts++;
	e = EDICT_NUM (i);
	ED_ClearEdict (e);

	return e;
}

/*
=================
ED_Free

Marks the edict as free
FIXME: walk all entities and NULL out references to this entity
=================
*/
void ED_Free (edict_t *ed)
{
	SV_UnlinkEdict (ed);		// unlink from world bsp

	ed->free = true;
	ed->v.model = 0;
	ed->v.takedamage = 0;
	ed->v.modelindex = 0;
	ed->v.colormap = 0;
	ed->v.skin = 0;
	ed->v.frame = 0;
	VectorCopy (vec3_origin, ed->v.origin);
	VectorCopy (vec3_origin, ed->v.angles);
	ed->v.nextthink = -1;
	ed->v.solid = 0;
	
	ed->freetime = sv.time;
}

//===========================================================================

/*
============
ED_GlobalAtOfs
============
*/
ddef_t *ED_GlobalAtOfs (int ofs)
{
	ddef_t		*def;
	int			i;
	
	for (i=0 ; i<progs->numglobaldefs ; i++)
	{
		def = &pr_globaldefs[i];
		if (def->ofs == ofs)
			return def;
	}
	return NULL;
}

/*
============
ED_FieldAtOfs
============
*/
ddef_t *ED_FieldAtOfs (int ofs)
{
	ddef_t		*def;
	int			i;
	
	for (i=0 ; i<progs->numfielddefs ; i++)
	{
		def = &pr_fielddefs[i];
		if (def->ofs == ofs)
			return def;
	}
	return NULL;
}

/*
============
ED_FindField
============
*/
ddef_t *ED_FindField (char *name)
{
	ddef_t		*def;
	int			i;
	
	for (i=0 ; i<progs->numfielddefs ; i++)
	{
		def = &pr_fielddefs[i];
		if (!strcmp(pr_strings + def->s_name,name) )
			return def;
	}
	return NULL;
}


/*
============
ED_FindGlobal
============
*/
ddef_t *ED_FindGlobal (char *name)
{
	ddef_t		*def;
	int			i;
	
	for (i=0 ; i<progs->numglobaldefs ; i++)
	{
		def = &pr_globaldefs[i];
		if (!strcmp(pr_strings + def->s_name,name) )
			return def;
	}
	return NULL;
}


/*
============
ED_FindFunction
============
*/
dfunction_t *ED_FindFunction (char *name)
{
	dfunction_t		*func;
	int				i;
	
	for (i=0 ; i<progs->numfunctions ; i++)
	{
		func = &pr_functions[i];
		if (!strcmp(pr_strings + func->s_name,name) )
			return func;
	}
	return NULL;
}


eval_t *GetEdictFieldValue(edict_t *ed, char *field)
{
	ddef_t			*def = NULL;
	int				i;
	static int		rep = 0;

	for (i=0 ; i<GEFV_CACHESIZE ; i++)
	{
		if (!strcmp(field, gefvCache[i].field))
		{
			def = gefvCache[i].pcache;
			goto Done;
		}
	}

	def = ED_FindField (field);

	if (strlen(field) < MAX_FIELD_LEN)
	{
		gefvCache[rep].pcache = def;
		strcpy (gefvCache[rep].field, field);
		rep ^= 1;
	}

Done:
	if (!def)
		return NULL;

	return (eval_t *)((char *)&ed->v + def->ofs*4);
}


/*
============
PR_ValueString

Returns a string describing *data in a type specific manner
=============
*/
char *PR_ValueString (etype_t type, eval_t *val)
{
	static char	line[256];
	ddef_t		*def;
	dfunction_t	*f;
	int			itype;

	itype = (int) type;	
	itype &= ~DEF_SAVEGLOBAL;

	switch (itype)
	{
	case ev_string:
		PR_BoundedCopy (line, PR_StringAt (val->string), sizeof (line));
		break;
	case ev_entity:	
		snprintf (line, sizeof (line), "entity %i", NUM_FOR_EDICT(PROG_TO_EDICT(val->edict)) );
		break;
	case ev_function:
		f = pr_functions + val->function;
		snprintf (line, sizeof (line), "%s()", PR_StringAt (f->s_name));
		break;
	case ev_field:
		def = ED_FieldAtOfs ( val->_int );
		snprintf (line, sizeof (line), ".%s", PR_StringAt (def->s_name));
		break;
	case ev_void:
		snprintf (line, sizeof (line), "void");
		break;
	case ev_float:
		snprintf (line, sizeof (line), "%5.1f", val->_float);
		break;
	case ev_vector:
		snprintf (line, sizeof (line), "'%5.1f %5.1f %5.1f'", val->vector[0], val->vector[1], val->vector[2]);
		break;
	case ev_pointer:
		snprintf (line, sizeof (line), "pointer");
		break;
	default:
		snprintf (line, sizeof (line), "bad type %i", itype);
		break;
	}
	
	return line;
}

/*
============
PR_UglyValueString

Returns a string describing *data in a type specific manner
Easier to parse than PR_ValueString
=============
*/
char *PR_UglyValueString (etype_t type, eval_t *val)
{
	static char	line[256];
	ddef_t		*def;
	dfunction_t	*f;
	int			itype;
	
	itype = (int) type;
	itype &= ~DEF_SAVEGLOBAL;

	switch (itype)
	{
	case ev_string:
		PR_BoundedCopy (line, PR_StringAt (val->string), sizeof (line));
		break;
	case ev_entity:	
		snprintf (line, sizeof (line), "%i", NUM_FOR_EDICT(PROG_TO_EDICT(val->edict)));
		break;
	case ev_function:
		f = pr_functions + val->function;
		PR_BoundedCopy (line, PR_StringAt (f->s_name), sizeof (line));
		break;
	case ev_field:
		def = ED_FieldAtOfs ( val->_int );
		PR_BoundedCopy (line, PR_StringAt (def->s_name), sizeof (line));
		break;
	case ev_void:
		snprintf (line, sizeof (line), "void");
		break;
	case ev_float:
		snprintf (line, sizeof (line), "%f", val->_float);
		break;
	case ev_vector:
		snprintf (line, sizeof (line), "%f %f %f", val->vector[0], val->vector[1], val->vector[2]);
		break;
	default:
		snprintf (line, sizeof (line), "bad type %i", itype);
		break;
	}
	
	return line;
}

/*
============
PR_GlobalString

Returns a string with a description and the contents of a global,
padded to 20 field width
============
*/
char *PR_GlobalString (int ofs)
{
	char	*s;
	int		i;
	ddef_t	*def;
	void	*val;
	static char	line[128];
	
	val = (void *)&pr_globals[ofs];
	def = ED_GlobalAtOfs(ofs);
	if (!def)
		sprintf (line,"%i(???)", ofs);
	else
	{
		s = PR_ValueString ((etype_t) def->type, (eval_t *) val);
		sprintf (line,"%i(%s)%s", ofs, pr_strings + def->s_name, s);
	}
	
	i = strlen(line);
	for ( ; i<20 ; i++)
		strcat (line," ");
	strcat (line," ");
		
	return line;
}

char *PR_GlobalStringNoContents (int ofs)
{
	int		i;
	ddef_t	*def;
	static char	line[128];
	
	def = ED_GlobalAtOfs(ofs);
	if (!def)
		sprintf (line,"%i(???)", ofs);
	else
		sprintf (line,"%i(%s)", ofs, pr_strings + def->s_name);
	
	i = strlen(line);
	for ( ; i<20 ; i++)
		strcat (line," ");
	strcat (line," ");
		
	return line;
}


/*
=============
ED_Print

For debugging
=============
*/
void ED_Print (edict_t *ed)
{
	int		l;
	ddef_t	*d;
	int		*v;
	int		i, j;
	char	*name;
	int		type;

	if (ed->free)
	{
		Con_Printf ("FREE\n");
		return;
	}

	Con_Printf("\nEDICT %i:\n", NUM_FOR_EDICT(ed));
	for (i=1 ; i<progs->numfielddefs ; i++)
	{
		d = &pr_fielddefs[i];
		name = pr_strings + d->s_name;
		if (name[strlen(name)-2] == '_')
			continue;	// skip _x, _y, _z vars
			
		v = (int *)((char *)&ed->v + d->ofs*4);

	// if the value is still all 0, skip the field
		type = d->type & ~DEF_SAVEGLOBAL;
		
		for (j=0 ; j<type_size[type] ; j++)
			if (v[j])
				break;
		if (j == type_size[type])
			continue;
	
		Con_Printf ("%s",name);
		l = strlen (name);
		while (l++ < 15)
			Con_Printf (" ");

		Con_Printf ("%s\n", PR_ValueString((etype_t) d->type, (eval_t *)v));		
	}
}

/*
=============
ED_Write

For savegames
=============
*/
void ED_Write (FILE *f, edict_t *ed)
{
	ddef_t	*d;
	int		*v;
	int		i, j;
	char	*name;
	int		type;

	fprintf (f, "{\n");

	if (ed->free)
	{
		fprintf (f, "}\n");
		return;
	}
	
	for (i=1 ; i<progs->numfielddefs ; i++)
	{
		d = &pr_fielddefs[i];
		name = PR_StringAt (d->s_name);
		if (strlen (name) >= 2 && name[strlen(name)-2] == '_')
			continue;	// skip _x, _y, _z vars
			
		v = (int *)((char *)&ed->v + d->ofs*4);

	// if the value is still all 0, skip the field
		type = d->type & ~DEF_SAVEGLOBAL;
		for (j=0 ; j<type_size[type] ; j++)
			if (v[j])
				break;
		if (j == type_size[type])
			continue;
	
		fprintf (f,"\"%s\" ",name);

		// string fields go straight to the file: PR_UglyValueString formats into a
		// fixed 256-byte buffer, and a mod entity string longer than that aborted the
		// save with "buffer overflow detected"
		if (type == ev_string)
			fprintf (f,"\"%s\"\n", PR_StringAt (v[0]));
		else
			fprintf (f,"\"%s\"\n", PR_UglyValueString((etype_t) d->type, (eval_t *)v));
	}

	fprintf (f, "}\n");
}

void ED_PrintNum (int ent)
{
	ED_Print (EDICT_NUM(ent));
}

/*
=============
ED_PrintEdicts

For debugging, prints all the entities in the current server
=============
*/
void ED_PrintEdicts (void)
{
	int		i;
	
	Con_Printf ("%i entities\n", sv.num_edicts);
	for (i=0 ; i<sv.num_edicts ; i++)
		ED_PrintNum (i);
}

/*
=============
ED_PrintEdict_f

For debugging, prints a single edicy
=============
*/
void ED_PrintEdict_f (void)
{
	int		i;
	
	i = Q_atoi (Cmd_Argv(1));
	if (i >= sv.num_edicts)
	{
		Con_Printf("Bad edict number\n");
		return;
	}
	ED_PrintNum (i);
}

/*
=============
ED_Count

For debugging
=============
*/
void ED_Count (void)
{
	int		i;
	edict_t	*ent;
	int		active, models, solid, step;

	active = models = solid = step = 0;
	for (i=0 ; i<sv.num_edicts ; i++)
	{
		ent = EDICT_NUM(i);
		if (ent->free)
			continue;
		active++;
		if (ent->v.solid)
			solid++;
		if (ent->v.model)
			models++;
		if (ent->v.movetype == MOVETYPE_STEP)
			step++;
	}

	Con_Printf ("num_edicts:%3i\n", sv.num_edicts);
	Con_Printf ("active    :%3i\n", active);
	Con_Printf ("view      :%3i\n", models);
	Con_Printf ("touch     :%3i\n", solid);
	Con_Printf ("step      :%3i\n", step);

}

/*
==============================================================================

					ARCHIVING GLOBALS

FIXME: need to tag constants, doesn't really work
==============================================================================
*/

/*
=============
ED_WriteGlobals
=============
*/
void ED_WriteGlobals (FILE *f)
{
	ddef_t		*def;
	int			i;
	char		*name;
	int			type;

	fprintf (f,"{\n");
	for (i=0 ; i<progs->numglobaldefs ; i++)
	{
		def = &pr_globaldefs[i];
		type = def->type;
		if ( !(def->type & DEF_SAVEGLOBAL) )
			continue;
		type &= ~DEF_SAVEGLOBAL;

		if (type != ev_string
		&& type != ev_float
		&& type != ev_entity)
			continue;

		name = PR_StringAt (def->s_name);
		fprintf (f,"\"%s\" ",name);

		// see ED_Write: never route strings through the fixed 256-byte formatter
		if (type == ev_string)
			fprintf (f,"\"%s\"\n", PR_StringAt (G_INT (def->ofs)));
		else
			fprintf (f,"\"%s\"\n", PR_UglyValueString((etype_t) type, (eval_t *)&pr_globals[def->ofs]));
	}
	fprintf (f,"}\n");
}

/*
=============
ED_ParseGlobals
=============
*/
void ED_ParseGlobals (char *data)
{
	char	keyname[256];
	ddef_t	*key;

	while (1)
	{	
	// parse key
		data = COM_Parse (data);
		if (com_token[0] == '}')
			break;
		if (!data)
			Sys_Error ("ED_ParseEntity: EOF without closing brace");

		PR_BoundedCopy (keyname, com_token, sizeof (keyname));

	// parse value	
		data = COM_Parse (data);
		if (!data)
			Sys_Error ("ED_ParseEntity: EOF without closing brace");

		if (com_token[0] == '}')
			Sys_Error ("ED_ParseEntity: closing brace without data");

		key = ED_FindGlobal (keyname);
		if (!key)
		{
			Con_Printf ("'%s' is not a global\n", keyname);
			continue;
		}

		if (!ED_ParseEpair ((void *)pr_globals, key, com_token))
			Host_Error ("ED_ParseGlobals: parse error");
	}
}

//============================================================================


/*
=============
ED_NewString
=============
*/
/*
==============================================================================

STRING POOL

Progs strings are stored in the progs block and refered to by an offset from
pr_strings.  The engine has always extended the string space by simply taking
the difference between a string elsewhere in memory and pr_strings, which only
works while that difference fits in a 32 bit int - it does not on a 64 bit
build, so everything that needs a new string now copies it into a pool that
lives next to the progs strings, making the offsets real offsets.

==============================================================================
*/

#define PR_STRINGPOOL_EXTRA	(1024 * 1024)

// (pr_stringpool, pr_stringpool_size and pr_stringpool_used are declared at the top of the file)

// the pool lives in a per-map tag allocation and is freed by Host_ClearMemory between
// maps, so the cached pointer must be dropped at the same time (otherwise the next
// map's PR_InitStringPool happily memcpys the progs strings into freed memory)
// ftos/vtos/etos results rotate through a few fixed slots (see PR_SetTempString)
#define PR_TEMPSTRINGS		16
#define PR_TEMPSTRING_SIZE	128

static int pr_tempstrings = 0;		// string_t of the first slot, 0 = not allocated yet
static int pr_tempstring_next = 0;

void PR_ClearStringPool (void)
{
	pr_stringpool = NULL;
	pr_stringpool_size = 0;
	pr_stringpool_used = 0;
	pr_tempstrings = 0;
}


// called once per progs load, after the progs block has been byte swapped
void PR_InitStringPool (void)
{
	int need = progs->numstrings + PR_STRINGPOOL_EXTRA;

	// reuse the block when the next map has the same progs (the usual case)
	if (!pr_stringpool || need > pr_stringpool_size)
	{
		pr_stringpool_size = need;
		pr_stringpool = (char *) Heap_TagAlloc (TAG_PROGS, pr_stringpool_size);
	}

	memcpy (pr_stringpool, (byte *) progs + progs->ofs_strings, progs->numstrings);

	// string offsets are relative to the start of the pool from now on
	pr_strings = pr_stringpool;
	pr_stringpool_used = (progs->numstrings + 3) & ~3;
	pr_tempstrings = 0;
}


static char *PR_PoolAlloc (int len)
{
	if (pr_stringpool_used + len > pr_stringpool_size)
		Sys_Error ("PR_PoolAlloc: out of string space (%i needed, %i free)",
			len, pr_stringpool_size - pr_stringpool_used);

	char *ret = pr_stringpool + pr_stringpool_used;

	pr_stringpool_used += (len + 3) & ~3;

	return ret;
}


// copy a foreign string into the string space and return its offset
int PR_SetString (const char *string)
{
	if (!string) string = "";

	char *copy = PR_PoolAlloc (strlen (string) + 1);

	strcpy (copy, string);

	return (int) (copy - pr_strings);
}


char *ED_NewString (char *string)
{
	char	*newstring, *new_p;
	int		i,l;

	l = strlen(string) + 1;
	newstring = PR_PoolAlloc (l);
	new_p = newstring;

	for (i=0 ; i< l ; i++)
	{
		if (string[i] == '\\' && i < l-1)
		{
			i++;
			if (string[i] == 'n')
				*new_p++ = '\n';
			else
				*new_p++ = '\\';
		}
		else
			*new_p++ = string[i];
	}
	
	return newstring;
}


/*
=============
ED_ParseEval

Can parse either fields or globals
returns false if error
=============
*/
bool ED_ParseEpair (void *base, ddef_t *key, char *s)
{
	int		i;
	char	string[128];
	ddef_t	*def;
	char	*v, *w;
	void	*d;
	dfunction_t	*func;
	
	d = (void *)((int *)base + key->ofs);

	switch (key->type & ~DEF_SAVEGLOBAL)
	{
	case ev_string:
		*(string_t *)d = (string_t) (ED_NewString (s) - pr_strings);	// ED_NewString already put it in the string space
		break;

	case ev_float:
		*(float *)d = atof (s);
		break;
		
	case ev_vector:
		PR_BoundedCopy (string, s, sizeof (string));
		v = string;
		w = string;
		for (i=0 ; i<3 ; i++)
		{
			while (*v && *v != ' ')
				v++;
			*v = 0;
			((float *)d)[i] = atof (w);
			w = v = v+1;
		}
		break;
		
	case ev_entity:
		*(int *)d = EDICT_TO_PROG(EDICT_NUM(atoi (s)));
		break;
		
	case ev_field:
		def = ED_FindField (s);
		if (!def)
		{
			Con_Printf ("Can't find field %s\n", s);
			return false;
		}
		*(int *)d = G_INT(def->ofs);
		break;
	
	case ev_function:
		func = ED_FindFunction (s);
		if (!func)
		{
			Con_Printf ("Can't find function %s\n", s);
			return false;
		}
		*(func_t *)d = func - pr_functions;
		break;
		
	default:
		break;
	}
	return true;
}

/*
====================
ED_ParseEdict

Parses an edict out of the given string, returning the new position
ed should be a properly initialized empty edict.
Used for initial level load and for savegames.
====================
*/
char *ED_ParseEdict (char *data, edict_t *ent)
{
	ddef_t		*key;
	bool	anglehack;
	bool	init;
	char		keyname[256];
	int			n;

	init = false;

	// clear it
	if (ent != sv.edicts)	// hack
		memset (&ent->v, 0, progs->entityfields * 4);

	// go through all the dictionary pairs
	while (1)
	{	
	// parse key
		data = COM_Parse (data);
		if (com_token[0] == '}')
			break;
		if (!data)
			Sys_Error ("ED_ParseEntity: EOF without closing brace");
		
		// anglehack is to allow QuakeEd to write single scalar angles
		// and allow them to be turned into vectors. (FIXME...)
		if (!strcmp(com_token, "angle"))
		{
			strcpy (com_token, "angles");
			anglehack = true;
		}
		else
			anglehack = false;

		// FIXME: change light to _light to get rid of this hack
		if (!strcmp(com_token, "light"))
			strcpy (com_token, "light_lev");	// hack for single light def

		PR_BoundedCopy (keyname, com_token, sizeof (keyname));

		// another hack to fix heynames with trailing spaces
		n = strlen(keyname);
		while (n && keyname[n-1] == ' ')
		{
			keyname[n-1] = 0;
			n--;
		}

		// parse value	
		data = COM_Parse (data);
		if (!data)
			Sys_Error ("ED_ParseEntity: EOF without closing brace");

		if (com_token[0] == '}')
			Sys_Error ("ED_ParseEntity: closing brace without data");

		init = true;	

		// keynames with a leading underscore are used for utility comments,
		// and are immediately discarded by quake
		if (keyname[0] == '_')
			continue;
		
		key = ED_FindField (keyname);

		if (!key)
		{
			// the user doesn't need to see this
			Con_DPrintf ("'%s' is not a field\n", keyname);
			continue;
		}

		if (anglehack)
		{
			char	temp[32];
			strcpy (temp, com_token);
			sprintf (com_token, "0 %s 0", temp);
		}

		if (!ED_ParseEpair ((void *)&ent->v, key, com_token))
			Host_Error ("ED_ParseEdict: parse error");
	}

	if (!init)
		ent->free = true;

	return data;
}


/*
================
ED_LoadFromFile

The entities are directly placed in the array, rather than allocated with
ED_Alloc, because otherwise an error loading the map would have entity
number references out of order.

Creates a server's entity / program execution context by
parsing textual entity definitions out of an ent file.

Used for both fresh maps and savegame loads.  A fresh map would also need
to call ED_CallSpawnFunctions () to let the objects initialize themselves.
================
*/
void ED_LoadFromFile (char *data)
{	
	edict_t		*ent;
	int			inhibit;
	dfunction_t	*func;

	ent = NULL;
	inhibit = 0;
	pr_global_struct->time = sv.time;

	int ed_warning = 0;

	// parse ents
	while (1)
	{
		// parse the opening brace	
		data = COM_Parse (data);
		if (!data)
			break;
		if (com_token[0] != '{')
			Sys_Error ("ED_LoadFromFile: found %s when expecting {",com_token);

		if (!ent)
			ent = EDICT_NUM(0);
		else
			ent = ED_Alloc ();

		data = ED_ParseEdict (data, ent);

		// remove things from different skill levels or deathmatch
		if (deathmatch.value)
		{
			if (((int)ent->v.spawnflags & SPAWNFLAG_NOT_DEATHMATCH))
			{
				ED_Free (ent);	
				inhibit++;
				continue;
			}
		}
		else if ((current_skill == 0 && ((int)ent->v.spawnflags & SPAWNFLAG_NOT_EASY))
				|| (current_skill == 1 && ((int)ent->v.spawnflags & SPAWNFLAG_NOT_MEDIUM))
				|| (current_skill >= 2 && ((int)ent->v.spawnflags & SPAWNFLAG_NOT_HARD)) )
		{
			ED_Free (ent);	
			inhibit++;
			continue;
		}

		// immediately call spawn function
		if (!ent->v.classname)
		{
			// made the console spamming developer only...
			Con_DPrintf ("No classname for:\n");
			ed_warning++;
			if (developer.value) ED_Print (ent);
			ED_Free (ent);
			continue;
		}

		// look for the spawn function
		func = ED_FindFunction ( pr_strings + ent->v.classname );

		if (!func)
		{
			// made the console spamming developer only...
			Con_Printf ("No spawn function for:\n");
			ed_warning++;
			if (developer.value) ED_Print (ent);
			ED_Free (ent);
			continue;
		}

		pr_global_struct->self = EDICT_TO_PROG(ent);
		PR_ExecuteProgram (func - pr_functions);
	}	

	if (ed_warning)
	{
		// simplified warning for non-developers
		Con_Printf ("Could not find classname and/or spawn functions for %i entities\n", ed_warning);
		Con_Printf ("Progs.dat may be invalid for current game\n");
		Con_Printf ("Use developer 1 and reload map for full list\n");
	}

	Con_DPrintf ("%i entities inhibited\n", inhibit);
}


/*
===============
PR_LoadProgs
===============
*/
void PR_LoadProgs (void)
{
	int		i;

	// flush the non-C variable lookup cache
	for (i=0 ; i<GEFV_CACHESIZE ; i++)
		gefvCache[i].field[0] = 0;

	CRC_Init (&pr_crc);

	int progslen;
	FILE *progsfile;

	progslen = COM_FOpenFile ("progs.dat", &progsfile);

	if (!progsfile)
		Sys_Error ("PR_LoadProgs: couldn't load progs.dat");
	Con_DPrintf ("Programs occupy %iK.\n", progslen / 1024);

	// alloc a heap block
	progs = (dprograms_t *) Heap_TagAlloc (TAG_PROGS, progslen);

	// read it all in
	fread (progs, progslen, 1, progsfile);

	// done with the file
	fclose (progsfile);

	// CRC the progs
	for (i = 0; i < progslen; i++)
		CRC_ProcessByte (&pr_crc, ((byte *) progs)[i]);

	// byte swap the header
	for (i = 0; i < sizeof (*progs) / 4; i++)
		((int *) progs)[i] = LittleLong (((int *) progs)[i]);

	if (progs->version != PROG_VERSION) Sys_Error ("progs.dat has wrong version number (%i should be %i)", progs->version, PROG_VERSION);
	if (progs->crc != PROGHEADER_CRC) Sys_Error ("progs.dat system vars have been modified, progdefs.h is out of date");

	pr_functions = (dfunction_t *)((byte *)progs + progs->ofs_functions);
	pr_strings = (char *)progs + progs->ofs_strings;
	pr_globaldefs = (ddef_t *)((byte *)progs + progs->ofs_globaldefs);
	pr_fielddefs = (ddef_t *)((byte *)progs + progs->ofs_fielddefs);
	pr_statements = (dstatement_t *)((byte *)progs + progs->ofs_statements);

	pr_global_struct = (globalvars_t *)((byte *)progs + progs->ofs_globals);
	pr_globals = (float *)pr_global_struct;

	pr_edict_size = progs->entityfields * 4 + sizeof (edict_t) - sizeof(entvars_t);

	// byte swap the lumps
	for (i=0 ; i<progs->numstatements ; i++)
	{
		pr_statements[i].op = LittleShort(pr_statements[i].op);
		pr_statements[i].a = LittleShort(pr_statements[i].a);
		pr_statements[i].b = LittleShort(pr_statements[i].b);
		pr_statements[i].c = LittleShort(pr_statements[i].c);
	}

	for (i=0 ; i<progs->numfunctions; i++)
	{
		pr_functions[i].first_statement = LittleLong (pr_functions[i].first_statement);
		pr_functions[i].parm_start = LittleLong (pr_functions[i].parm_start);
		pr_functions[i].s_name = LittleLong (pr_functions[i].s_name);
		pr_functions[i].s_file = LittleLong (pr_functions[i].s_file);
		pr_functions[i].numparms = LittleLong (pr_functions[i].numparms);
		pr_functions[i].locals = LittleLong (pr_functions[i].locals);
	}	

	for (i=0 ; i<progs->numglobaldefs ; i++)
	{
		pr_globaldefs[i].type = LittleShort (pr_globaldefs[i].type);
		pr_globaldefs[i].ofs = LittleShort (pr_globaldefs[i].ofs);
		pr_globaldefs[i].s_name = LittleLong (pr_globaldefs[i].s_name);
	}

	for (i=0 ; i<progs->numfielddefs ; i++)
	{
		pr_fielddefs[i].type = LittleShort (pr_fielddefs[i].type);
		if (pr_fielddefs[i].type & DEF_SAVEGLOBAL)
			Sys_Error ("PR_LoadProgs: pr_fielddefs[i].type & DEF_SAVEGLOBAL");
		pr_fielddefs[i].ofs = LittleShort (pr_fielddefs[i].ofs);
		pr_fielddefs[i].s_name = LittleLong (pr_fielddefs[i].s_name);
	}

	for (i=0 ; i<progs->numglobals ; i++)
		((int *)pr_globals)[i] = LittleLong (((int *)pr_globals)[i]);

	// the string space lives beside the progs strings from here on
	PR_InitStringPool ();
}


/*
===============
PR_Init
===============
*/
cmd_t ED_PrintEdict_f_Cmd ("edict", ED_PrintEdict_f);
cmd_t ED_PrintEdicts_Cmd ("edicts", ED_PrintEdicts);
cmd_t ED_Count_Cmd ("edictcount", ED_Count);
cmd_t PR_Profile_f_Cmd ("profile", PR_Profile_f);

void PR_Init (void)
{
}


edict_t *EDICT_NUM(int n)
{
	if (n < 0 || n >= sv.max_edicts)
		Sys_Error ("EDICT_NUM: bad number %i", n);
	return (edict_t *)((byte *)sv.edicts+ (n)*pr_edict_size);
}

int NUM_FOR_EDICT(edict_t *e)
{
	int		b;
	
	b = (byte *)e - (byte *)sv.edicts;
	b = b / pr_edict_size;
	
	if (b < 0 || b >= sv.num_edicts)
		Sys_Error ("NUM_FOR_EDICT: bad pointer");
	return b;
}


// is this pointer somewhere in the string space?  used to catch bad offsets
// instead of taking a segfault in strlen
int PR_StringValid (const char *s)
{
	return s >= pr_stringpool && s < pr_stringpool + pr_stringpool_used;
}


/*
=============
PR_SetTempString

For strings a builtin hands back to QC (ftos, vtos, etos).  Stock Quake keeps one
static buffer for these.  Here they have to live in the string space, but taking a
new piece of it on every call never gives it back - a mod that prints a counter each
frame runs the pool dry - so they rotate through a few fixed slots instead.
=============
*/
int PR_SetTempString (const char *string)
{
	char	*slot;

	if (!pr_tempstrings)
		pr_tempstrings = (int) (PR_PoolAlloc (PR_TEMPSTRINGS * PR_TEMPSTRING_SIZE) - pr_strings);

	slot = pr_strings + pr_tempstrings + pr_tempstring_next * PR_TEMPSTRING_SIZE;
	pr_tempstring_next = (pr_tempstring_next + 1) % PR_TEMPSTRINGS;

	strncpy (slot, string ? string : "", PR_TEMPSTRING_SIZE - 1);
	slot[PR_TEMPSTRING_SIZE - 1] = 0;

	return (int) (slot - pr_strings);
}


/*
==============================================================================

SAVEGAMES THAT LOST THEIR STRINGS

Savegames written before PR_StringAt was fixed hold "" in place of every string that
lived behind the progs strings: every model name and everything that came out of the
entities lump (classname, target, targetname, message, the map name...).  Loaded as
they are, nothing is drawn (SV_WriteEntitiesToClient skips an empty model) and the
first trigger that fires ends the game with a "runaway loop" Host_Error, because
SUB_UseTargets finds a match in every entity.

Host_Loadgame_f has just spawned the map again when it reads the savegame though, so
most of what was lost is sitting in the edicts it is about to overwrite.
==============================================================================
*/

// in the savegame, but empty.  a string_t of 0 (string_null; the model of a picked up
// item for example) was never written and must stay 0.
static bool PR_StringLost (string_t s)
{
	return s && !PR_StringAt (s)[0];
}


/*
=============
ED_RestoreLostStrings

ent has just been parsed out of a savegame that lost its strings; spawned holds the
fields the same edict had after SV_SpawnServer (NULL if the map did not spawn it).

 - a map entity keeps its edict number for the whole map, so an edict that comes back
   with the classname the map has just spawned in that slot - or with an empty one,
   which means it came out of the entities lump - is that entity: each string the
   savegame holds as "" takes the spawned value back.
 - what is left of the model names (the player, missiles, gibs, the model an item
   keeps in mdl to respawn with) is named by modelindex; SV_SpawnServer has built the
   same precache list the savegame was written with.
 - a target, killtarget or targetname that could not be put back is cleared; left as
   "" it would match every entity without a targetname.

Returns the number of strings put back.
=============
*/
int ED_RestoreLostStrings (edict_t *ent, const void *spawned)
{
	const entvars_t	*was = (const entvars_t *) spawned;
	bool	same = false;
	int		restored = 0;

	if (was && PR_StringAt (was->classname)[0])
		same = PR_StringLost (ent->v.classname) || !strcmp (PR_StringAt (ent->v.classname), PR_StringAt (was->classname));

	for (int i = 1; i < progs->numfielddefs; i++)
	{
		ddef_t	*d = &pr_fielddefs[i];

		if ((d->type & ~DEF_SAVEGLOBAL) != ev_string) continue;

		string_t	*now = (string_t *) ((int *) &ent->v + d->ofs);

		if (!PR_StringLost (*now)) continue;

		if (same && PR_StringAt (((const string_t *) spawned)[d->ofs])[0])
		{
			*now = ((const string_t *) spawned)[d->ofs];
			restored++;
			continue;
		}

		char	*field = PR_StringAt (d->s_name);

		if (!strcmp (field, "model") || !strcmp (field, "mdl"))
		{
			int		num = (int) ent->v.modelindex;

			if (num > 0 && num < MAX_MODELS && sv.model_precache[num])
			{
				char	*name = sv.model_precache[num];

				// the world and the inline models are not named out of the string space
				*now = PR_StringValid (name) ? (string_t) (name - pr_strings) : PR_SetString (name);
				restored++;
			}
		}
		else if (!strcmp (field, "target") || !strcmp (field, "killtarget") || !strcmp (field, "targetname"))
			*now = 0;
	}

	return restored;
}


/*
=============
ED_RestoreLostGlobalStrings

The same for the globals (mapname): spawned is a copy of the globals from before
ED_ParseGlobals.
=============
*/
int ED_RestoreLostGlobalStrings (const void *spawned)
{
	int		restored = 0;

	for (int i = 0; i < progs->numglobaldefs; i++)
	{
		ddef_t	*def = &pr_globaldefs[i];

		// ED_WriteGlobals only writes these
		if (def->type != (DEF_SAVEGLOBAL | ev_string)) continue;

		string_t	*now = (string_t *) &pr_globals[def->ofs];
		string_t	then = ((const string_t *) spawned)[def->ofs];

		if (PR_StringLost (*now) && PR_StringAt (then)[0])
		{
			*now = then;
			restored++;
		}
	}

	return restored;
}
