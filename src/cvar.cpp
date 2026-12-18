
// cvar.c -- dynamic variable tracking

#include "quakedef.h"

cvar_t	*cvar_vars;
char	*cvar_null_string = "";

/*
============
Cvar_FindVar
============
*/
cvar_t *Cvar_FindVar (char *var_name)
{
	cvar_t	*var;

	for (var=cvar_vars ; var ; var=var->next)
		if (!Q_strcmp (var_name, var->name))
			return var;

	return NULL;
}

/*
============
Cvar_VariableValue
============
*/
float Cvar_VariableValue (char *var_name)
{
	cvar_t	*var;
	
	var = Cvar_FindVar (var_name);

	if (!var) return 0;

	return Q_atof (var->string);
}


/*
============
Cvar_VariableString
============
*/
char *Cvar_VariableString (char *var_name)
{
	cvar_t *var;
	
	var = Cvar_FindVar (var_name);
	if (!var)
		return cvar_null_string;
	return var->string;
}


/*
============
Cvar_CompleteVariable
============
*/
char *Cvar_CompleteVariable (char *partial)
{
	cvar_t		*cvar;
	int			len;
	
	len = Q_strlen(partial);
	
	if (!len)
		return NULL;
		
// check functions
	for (cvar=cvar_vars ; cvar ; cvar=cvar->next)
		if (!Q_strncmp (partial,cvar->name, len))
			return cvar->name;

	return NULL;
}


/*
============
Cvar_Set
============
*/
void Cvar_Set (cvar_t *var, char *value)
{
	bool changed;

	if (!var)
	{
		// there is an error in C code if this happens
		Con_Printf ("Cvar_Set: variable not found\n");
		return;
	}

	// reject set attempt
	if (var->usage & CVAR_READONLY)
	{
		Con_Printf ("Cvar_Set: var->usage & CVAR_READONLY\n");
		return;
	}

	changed = Q_strcmp (var->string, value);

	// store back to the cvar
	Q_strcpy (var->string, value);
	var->value = Q_atof (var->string);
	var->integer = (int) var->value;

	if ((var->usage & CVAR_SERVER) && changed)
	{
		if (sv.active)
			SV_BroadcastPrintf ("\"%s\" changed to \"%s\"\n", var->name, var->string);
	}
}


void Cvar_Set (cvar_t *var, float value)
{
	Cvar_Set (var, va ("%g", value));
}


void Cvar_Set (char *var_name, float value)
{
	Cvar_Set (Cvar_FindVar (var_name), va ("%g", value));
}


void Cvar_Set (char *var_name, char *value)
{
	Cvar_Set (Cvar_FindVar (var_name), value);
}


/*
============
Cvar_Register

Adds a freestanding variable to the variable list.
============
*/
static void Cvar_Register (cvar_t *variable)
{
	// these should never go through here but let's just be certain
	// (edit - actually it does - recursively - when setting up shadows; see below)
	if (variable->usage & CVAR_DUMMY) return;

	// first check to see if it has already been defined
	if (Cvar_FindVar (variable->name)) return;

	// check for overlap with a command
	if (Cmd_Exists (variable->name)) return;

	// store the value off
	variable->value = Q_atof (variable->string);
	variable->integer = (int) variable->value;

	// link the variable in
	variable->next = cvar_vars;
	cvar_vars = variable;
}


/*
============
Cvar_Command

Handles variable inspection and changing from the console
============
*/
bool Cvar_Command (void)
{
	cvar_t *v;

	// check variables
	if (!(v = Cvar_FindVar (Cmd_Argv(0)))) return false;

	// perform a variable print or set
	if (Cmd_Argc() == 1)
	{
		Con_Printf ("\"%s\" is \"%s\"\n", v->name, v->string);
		return true;
	}

	Cvar_Set (v->name, Cmd_Argv(1));
	return true;
}


/*
============
Cvar_WriteVariables

Writes lines containing "set variable value" for all variables
with the archive flag set to true.
============
*/
void Cvar_WriteVariables (FILE *f)
{
	cvar_t	*var;

	for (var = cvar_vars ; var ; var = var->next)
		if (var->usage & CVAR_ARCHIVE)
			fprintf (f, "%s \"%s\"\n", var->name, var->string);
}


/*
============
Cvar_ArchivedList

Fills out[] with every variable that has the archive flag set and returns how many
there are (which may be more than max; nothing is written past max).  host.cpp sorts
this before it writes config.cfg so that the file keeps the same layout from run to
run - with a stable order an unchanged config is byte-identical and never has to be
rewritten at all.
============
*/
int Cvar_ArchivedList (cvar_t **out, int max)
{
	cvar_t	*var;
	int		count = 0;

	for (var = cvar_vars ; var ; var = var->next)
	{
		if (!(var->usage & CVAR_ARCHIVE)) continue;

		if (count < max) out[count] = var;
		count++;
	}

	return count;
}


cvar_t::cvar_t (char *cvarname, char *initialval, int useflags)
{
	// copy in the data
	strcpy (this->name, cvarname);
	strcpy (this->string, initialval);
	this->usage = useflags;

	// self-register the cvar at construction time
	Cvar_Register (this);
}


cvar_t::cvar_t (char *cvarname, float initialval, int useflags)
{
	// copy in the data
	strcpy (this->name, cvarname);
	sprintf (this->string, "%g", initialval);
	this->usage = useflags;

	// self-register the cvar at construction time
	Cvar_Register (this);
}


cvar_t::cvar_t (void)
{
	this->name[0] = 0;
	this->string[0] = 0;
	this->value = 0;
	this->usage = CVAR_DUMMY;
	this->integer = 0;
	this->next = NULL;
}


/*
============
Cvar_List_f

cvarlist [filter] -- lists every variable with its value and flags:
  A archive (saved to config.cfg)   S server   R read-only   H hud
A filter shows only the names that contain its text.
============
*/
static void Cvar_List_f (void)
{
	cvar_t	*var;
	char	*filter = Cmd_Argv (1);
	char	flags[8];
	int		n, shown = 0, total = 0;

	for (var = cvar_vars ; var ; var = var->next)
	{
		total++;
		if (!Cmd_NameContains (var->name, filter))
			continue;

		n = 0;
		if (var->usage & CVAR_ARCHIVE)	flags[n++] = 'A';
		if (var->usage & CVAR_SERVER)	flags[n++] = 'S';
		if (var->usage & CVAR_READONLY)	flags[n++] = 'R';
		if (var->usage & CVAR_HUD)		flags[n++] = 'H';
		flags[n] = 0;

		Con_Printf ("%-28s %-16s %s\n", var->name, var->string, flags);
		shown++;
	}

	Con_Printf ("%i of %i variables\n", shown, total);
}


/*
============
Cvar_Set_f

set <name> [value] -- prints a variable, or sets it. Values may contain spaces.
Works from the console, from +set on the command line and from exec'd files.
============
*/
static void Cvar_Set_f (void)
{
	cvar_t	*var;
	char	value[1024];
	int		i;

	if (Cmd_Argc () < 2)
	{
		Con_Printf ("usage: set <name> [value]   (cvarlist shows all variables)\n");
		return;
	}

	var = Cvar_FindVar (Cmd_Argv (1));
	if (!var)
	{
		Con_Printf ("unknown variable \"%s\" (cvarlist shows all variables)\n", Cmd_Argv (1));
		return;
	}

	if (Cmd_Argc () == 2)
	{
		Con_Printf ("\"%s\" is \"%s\"\n", var->name, var->string);
		return;
	}

	if (var->usage & CVAR_READONLY)
	{
		Con_Printf ("\"%s\" is read-only\n", var->name);
		return;
	}

	value[0] = 0;
	for (i = 2 ; i < Cmd_Argc () ; i++)
	{
		if (i > 2)
			strncat (value, " ", sizeof (value) - strlen (value) - 1);
		strncat (value, Cmd_Argv (i), sizeof (value) - strlen (value) - 1);
	}

	Cvar_Set (var, value);
}

cmd_t Cvar_List_Cmd ("cvarlist", Cvar_List_f);
cmd_t Cvar_Set_Cmd ("set", Cvar_Set_f);
