
// common.c -- misc functions used in client and server

#include <ctype.h>
#include "quakedef.h"
#include "zip_loader.h"

#include <dirent.h>


#define NUM_SAFE_ARGVS  7

static char     *largv[MAX_NUM_ARGVS + NUM_SAFE_ARGVS + 1];
static char     *argvdummy = " ";

static char     *safeargvs[NUM_SAFE_ARGVS] =
	{"-stdvid", "-nolan", "-nosound", "-nocdaudio", "-nojoy", "-nomouse", "-dibonly"};

cvar_t  registered ("registered","0");
cvar_t  cmdline ("cmdline","0", CVAR_SERVER);

int             static_registered = 1;  // only for startup check, then set

bool		msg_suppress_1 = 0;

void COM_InitFilesystem (void);

// if a packfile directory differs from this, it is assumed to be hacked
#define PAK0_COUNT              339
#define PAK0_CRC                32981

char	com_token[1024];
int		com_argc;
char	**com_argv;

#define CMDLINE_LENGTH	256
char	com_cmdline[CMDLINE_LENGTH];

bool		standard_quake = true, rogue = false, hipnotic = false, quoth = false;

cvar_t com_hipnotic ("com_hipnotic", 0.0f);
cvar_t com_rogue ("com_rogue", 0.0f);
cvar_t com_quoth ("com_quoth", 0.0f);

// this graphic needs to be in the pak file to use registered features
unsigned short pop[] =
{
 0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000
,0x0000,0x0000,0x6600,0x0000,0x0000,0x0000,0x6600,0x0000
,0x0000,0x0066,0x0000,0x0000,0x0000,0x0000,0x0067,0x0000
,0x0000,0x6665,0x0000,0x0000,0x0000,0x0000,0x0065,0x6600
,0x0063,0x6561,0x0000,0x0000,0x0000,0x0000,0x0061,0x6563
,0x0064,0x6561,0x0000,0x0000,0x0000,0x0000,0x0061,0x6564
,0x0064,0x6564,0x0000,0x6469,0x6969,0x6400,0x0064,0x6564
,0x0063,0x6568,0x6200,0x0064,0x6864,0x0000,0x6268,0x6563
,0x0000,0x6567,0x6963,0x0064,0x6764,0x0063,0x6967,0x6500
,0x0000,0x6266,0x6769,0x6a68,0x6768,0x6a69,0x6766,0x6200
,0x0000,0x0062,0x6566,0x6666,0x6666,0x6666,0x6562,0x0000
,0x0000,0x0000,0x0062,0x6364,0x6664,0x6362,0x0000,0x0000
,0x0000,0x0000,0x0000,0x0062,0x6662,0x0000,0x0000,0x0000
,0x0000,0x0000,0x0000,0x0061,0x6661,0x0000,0x0000,0x0000
,0x0000,0x0000,0x0000,0x0000,0x6500,0x0000,0x0000,0x0000
,0x0000,0x0000,0x0000,0x0000,0x6400,0x0000,0x0000,0x0000
};

bool IsTimeout (float *PrevTime, float WaitTime)
{
	float CurrTime;

	CurrTime = Sys_FloatTime ();

	if (*PrevTime && CurrTime - *PrevTime < WaitTime)
		return false;

	*PrevTime = CurrTime;

	return true;
}

/*


All of Quake's data access is through a hierchal file system, but the contents of the file system can be transparently merged from several sources.

The "base directory" is the path to the directory holding the quake.exe and all game directories.  The sys_* files pass this to host_init in quakeparms_t->basedir.  This can be overridden with the "-basedir" command line parm to allow code debugging in a different directory.  The base directory is
only used during filesystem initialization.

The "game directory" is the first tree on the search path and directory that all generated files (savegames, screenshots, demos, config files) will be saved to.  This can be overridden with the "-game" command line parameter.  The game directory can never be changed while quake is executing.  This is a precacution against having a malicious server instruct clients to write files over areas they shouldn't.


FIXME:
The file "parms.txt" will be read out of the game directory and appended to the current command line arguments to allow different games to initialize startup parms differently.  This could be used to add a "-sspeed 22050" for the high quality sound edition.  Because they are added at the end, they will not override an explicit setting on the original command line.

*/

//============================================================================


// ClearLink is used for new headnodes
void ClearLink (link_t *l)
{
	l->prev = l->next = l;
}

void RemoveLink (link_t *l)
{
	l->next->prev = l->prev;
	l->prev->next = l->next;
}

void InsertLinkBefore (link_t *l, link_t *before)
{
	l->next = before;
	l->prev = before->prev;
	l->prev->next = l;
	l->next->prev = l;
}
void InsertLinkAfter (link_t *l, link_t *after)
{
	l->next = after->next;
	l->prev = after;
	l->prev->next = l;
	l->next->prev = l;
}

/*
============================================================================

					LIBRARY REPLACEMENT FUNCTIONS

============================================================================
*/

void Q_memset (void *dest, int fill, int count)
{
	int             i;
	
	if ( (((long)dest | count) & 3) == 0)
	{
		count >>= 2;
		fill = fill | (fill<<8) | (fill<<16) | (fill<<24);
		for (i=0 ; i<count ; i++)
			((int *)dest)[i] = fill;
	}
	else
		for (i=0 ; i<count ; i++)
			((byte *)dest)[i] = fill;
}

void Q_memcpy (void *dest, void *src, int count)
{
	int             i;
	
	if (( ( (long)dest | (long)src | count) & 3) == 0 )
	{
		count>>=2;
		for (i=0 ; i<count ; i++)
			((int *)dest)[i] = ((int *)src)[i];
	}
	else
		for (i=0 ; i<count ; i++)
			((byte *)dest)[i] = ((byte *)src)[i];
}

int Q_memcmp (void *m1, void *m2, int count)
{
	while(count)
	{
		count--;
		if (((byte *)m1)[count] != ((byte *)m2)[count])
			return -1;
	}
	return 0;
}

void Q_strcpy (char *dest, char *src)
{
	while (*src)
	{
		*dest++ = *src++;
	}
	*dest++ = 0;
}

void Q_strncpy (char *dest, char *src, int count)
{
	if (count <= 0)
		return;

	// copy at most count-1 chars so the terminator always fits inside dest[count-1]
	while (*src && --count)
		*dest++ = *src++;
	*dest = 0;
}

int Q_strlen (char *str)
{
	int             count;
	
	count = 0;
	while (str[count])
		count++;

	return count;
}

char *Q_strrchr(char *s, char c)
{
    int len = Q_strlen(s);
    s += len;
    while (len--)
	if (*--s == c) return s;
    return 0;
}

void Q_strcat (char *dest, char *src)
{
	dest += Q_strlen(dest);
	Q_strcpy (dest, src);
}

int Q_strcmp (char *s1, char *s2)
{
	while (1)
	{
		if (*s1 != *s2)
			return -1;              // strings not equal    
		if (!*s1)
			return 0;               // strings are equal
		s1++;
		s2++;
	}
	
	return -1;
}

int Q_strncmp (char *s1, char *s2, int count)
{
	while (1)
	{
		if (!count--)
			return 0;
		if (*s1 != *s2)
			return -1;              // strings not equal    
		if (!*s1)
			return 0;               // strings are equal
		s1++;
		s2++;
	}
	
	return -1;
}

int Q_strncasecmp (char *s1, char *s2, int n)
{
	int             c1, c2;
	
	while (1)
	{
		c1 = *s1++;
		c2 = *s2++;

		if (!n--)
			return 0;               // strings are equal until end point
		
		if (c1 != c2)
		{
			if (c1 >= 'a' && c1 <= 'z')
				c1 -= ('a' - 'A');
			if (c2 >= 'a' && c2 <= 'z')
				c2 -= ('a' - 'A');
			if (c1 != c2)
				return -1;              // strings not equal
		}
		if (!c1)
			return 0;               // strings are equal
//              s1++;
//              s2++;
	}
	
	return -1;
}

int Q_strcasecmp (char *s1, char *s2)
{
	return Q_strncasecmp (s1, s2, 99999);
}

int Q_atoi (char *str)
{
	int             val;
	int             sign;
	int             c;
	
	if (*str == '-')
	{
		sign = -1;
		str++;
	}
	else
		sign = 1;
		
	val = 0;

//
// check for hex
//
	if (str[0] == '0' && (str[1] == 'x' || str[1] == 'X') )
	{
		str += 2;
		while (1)
		{
			c = *str++;
			if (c >= '0' && c <= '9')
				val = (val<<4) + c - '0';
			else if (c >= 'a' && c <= 'f')
				val = (val<<4) + c - 'a' + 10;
			else if (c >= 'A' && c <= 'F')
				val = (val<<4) + c - 'A' + 10;
			else
				return val*sign;
		}
	}
	
//
// check for character
//
	if (str[0] == '\'')
	{
		return sign * str[1];
	}
	
//
// assume decimal
//
	while (1)
	{
		c = *str++;
		if (c <'0' || c > '9')
			return val*sign;
		val = val*10 + c - '0';
	}
	
	return 0;
}


float Q_atof (char *str)
{
	double			val;
	int             sign;
	int             c;
	int             decimal, total;
	
	if (*str == '-')
	{
		sign = -1;
		str++;
	}
	else
		sign = 1;
		
	val = 0;

//
// check for hex
//
	if (str[0] == '0' && (str[1] == 'x' || str[1] == 'X') )
	{
		str += 2;
		while (1)
		{
			c = *str++;
			if (c >= '0' && c <= '9')
				val = (val*16) + c - '0';
			else if (c >= 'a' && c <= 'f')
				val = (val*16) + c - 'a' + 10;
			else if (c >= 'A' && c <= 'F')
				val = (val*16) + c - 'A' + 10;
			else
				return val*sign;
		}
	}
	
//
// check for character
//
	if (str[0] == '\'')
	{
		return sign * str[1];
	}
	
//
// assume decimal
//
	decimal = -1;
	total = 0;
	while (1)
	{
		c = *str++;
		if (c == '.')
		{
			decimal = total;
			continue;
		}
		if (c <'0' || c > '9')
			break;
		val = val*10 + c - '0';
		total++;
	}

	if (decimal == -1)
		return val*sign;
	while (total > decimal)
	{
		val /= 10;
		total--;
	}
	
	return val*sign;
}

/*
============================================================================

					BYTE ORDER FUNCTIONS

============================================================================
*/

bool        bigendien;

short   (*BigShort) (short l);
short   (*LittleShort) (short l);
int     (*BigLong) (int l);
int     (*LittleLong) (int l);
float   (*BigFloat) (float l);
float   (*LittleFloat) (float l);

short   ShortSwap (short l)
{
	byte    b1,b2;

	b1 = l&255;
	b2 = (l>>8)&255;

	return (b1<<8) + b2;
}

short   ShortNoSwap (short l)
{
	return l;
}

int    LongSwap (int l)
{
	byte    b1,b2,b3,b4;

	b1 = l&255;
	b2 = (l>>8)&255;
	b3 = (l>>16)&255;
	b4 = (l>>24)&255;

	return ((int)b1<<24) + ((int)b2<<16) + ((int)b3<<8) + b4;
}

int     LongNoSwap (int l)
{
	return l;
}

float FloatSwap (float f)
{
	union
	{
		float   f;
		byte    b[4];
	} dat1, dat2;
	
	
	dat1.f = f;
	dat2.b[0] = dat1.b[3];
	dat2.b[1] = dat1.b[2];
	dat2.b[2] = dat1.b[1];
	dat2.b[3] = dat1.b[0];
	return dat2.f;
}

float FloatNoSwap (float f)
{
	return f;
}

/*
==============================================================================

			MESSAGE IO FUNCTIONS

Handles byte ordering and avoids alignment errors
==============================================================================
*/

//
// writing functions
//

void MSG_WriteChar (sizebuf_t *sb, int c)
{
	byte    *buf;

	buf = (byte *) SZ_GetSpace (sb, 1);
	buf[0] = c;
}

void MSG_WriteByte (sizebuf_t *sb, int c)
{
	byte    *buf;

	buf = (byte *) SZ_GetSpace (sb, 1);
	buf[0] = c;
}

void MSG_WriteShort (sizebuf_t *sb, int c)
{
	byte    *buf;

	buf = (byte *) SZ_GetSpace (sb, 2);
	buf[0] = c&0xff;
	buf[1] = c>>8;
}

void MSG_WriteLong (sizebuf_t *sb, int c)
{
	byte    *buf;
	
	buf = (byte *) SZ_GetSpace (sb, 4);
	buf[0] = c&0xff;
	buf[1] = (c>>8)&0xff;
	buf[2] = (c>>16)&0xff;
	buf[3] = c>>24;
}

void MSG_WriteFloat (sizebuf_t *sb, float f)
{
	union
	{
		float   f;
		int     l;
	} dat;
	
	
	dat.f = f;
	dat.l = LittleLong (dat.l);
	
	SZ_Write (sb, &dat.l, 4);
}

void MSG_WriteString (sizebuf_t *sb, char *s)
{
	if (!s)
		SZ_Write (sb, (void *) "", 1);
	else
		SZ_Write (sb, (void *) s, Q_strlen(s)+1);
}

void MSG_WriteCoord (sizebuf_t *sb, float f)
{
	MSG_WriteShort (sb, (int)(f*8));
}

void MSG_WriteAngle (sizebuf_t *sb, float f)
{
	MSG_WriteByte (sb, ((int)f*256/360) & 255);
}

//
// reading functions
//
int                     msg_readcount;
bool        msg_badread;

void MSG_BeginReading (void)
{
	msg_readcount = 0;
	msg_badread = false;
}

// returns -1 and sets msg_badread if no more characters are available
int MSG_ReadChar (void)
{
	int     c;
	
	if (msg_readcount+1 > net_message.cursize)
	{
		msg_badread = true;
		return -1;
	}
		
	c = (signed char)net_message.data[msg_readcount];
	msg_readcount++;
	
	return c;
}

int MSG_ReadByte (void)
{
	int     c;

	if (msg_readcount+1 > net_message.cursize)
	{
		msg_badread = true;
		return -1;
	}

	c = (unsigned char)net_message.data[msg_readcount];
	msg_readcount++;

	return c;
}

int MSG_ReadShort (void)
{
	int     c;
	
	if (msg_readcount+2 > net_message.cursize)
	{
		msg_badread = true;
		return -1;
	}
		
	c = (short)(net_message.data[msg_readcount]
	+ (net_message.data[msg_readcount+1]<<8));
	
	msg_readcount += 2;
	
	return c;
}

int MSG_ReadLong (void)
{
	int     c;
	
	if (msg_readcount+4 > net_message.cursize)
	{
		msg_badread = true;
		return -1;
	}
		
	c = net_message.data[msg_readcount]
	+ (net_message.data[msg_readcount+1]<<8)
	+ (net_message.data[msg_readcount+2]<<16)
	+ (net_message.data[msg_readcount+3]<<24);
	
	msg_readcount += 4;
	
	return c;
}

float MSG_ReadFloat (void)
{
	union
	{
		byte    b[4];
		float   f;
		int     l;
	} dat;
	
	dat.b[0] =      net_message.data[msg_readcount];
	dat.b[1] =      net_message.data[msg_readcount+1];
	dat.b[2] =      net_message.data[msg_readcount+2];
	dat.b[3] =      net_message.data[msg_readcount+3];
	msg_readcount += 4;
	
	dat.l = LittleLong (dat.l);

	return dat.f;   
}

char *MSG_ReadString (void)
{
	static char     string[2048];
	int             l,c;
	
	l = 0;
	do
	{
		c = MSG_ReadChar ();
		if (c == -1 || c == 0)
			break;
		if (l < sizeof(string)-1)
		{
			string[l] = c;
			l++;
		}
	} while (1);
	
	string[l] = 0;
	
	return string;
}

float MSG_ReadCoord (void)
{
	return MSG_ReadShort() * (1.0/8);
}

float MSG_ReadAngle (void)
{
	return MSG_ReadChar() * (360.0/256);
}



//===========================================================================

void SZ_Alloc (sizebuf_t *buf, int startsize)
{
	if (startsize < 256)
		startsize = 256;

	buf->data = (byte *) Heap_TagAlloc (TAG_SIZEBUF, startsize);
	buf->maxsize = startsize;
	buf->cursize = 0;
}


void SZ_Clear (sizebuf_t *buf)
{
	buf->cursize = 0;
}

void *SZ_GetSpace (sizebuf_t *buf, int length)
{
	void    *data;

	if (buf->cursize + length > buf->maxsize)
	{
		if (!buf->allowoverflow)
			Sys_Error ("SZ_GetSpace: overflow without allowoverflow set");
		
		if (length > buf->maxsize)
			Sys_Error ("SZ_GetSpace: %i is > full buffer size", length);
			
		buf->overflowed = true;
		Con_Printf ("SZ_GetSpace: overflow");
		SZ_Clear (buf); 
	}

	data = buf->data + buf->cursize;
	buf->cursize += length;
	
	return data;
}

void SZ_Write (sizebuf_t *buf, void *data, int length)
{
	Q_memcpy (SZ_GetSpace(buf,length),data,length);         
}

void SZ_Print (sizebuf_t *buf, char *data)
{
	int             len;
	
	len = Q_strlen(data)+1;

// byte * cast to keep VC++ happy
	if (buf->data[buf->cursize-1])
		Q_memcpy ((byte *)SZ_GetSpace(buf, len),data,len); // no trailing 0
	else
		Q_memcpy ((byte *)SZ_GetSpace(buf, len-1)-1,data,len); // write over trailing 0
}


//============================================================================


/*
============
COM_SkipPath
============
*/
char *COM_SkipPath (char *pathname)
{
	char    *last;
	
	last = pathname;
	while (*pathname)
	{
		if (*pathname=='/')
			last = pathname+1;
		pathname++;
	}
	return last;
}

/*
============
COM_StripExtension
============
*/
void COM_StripExtension (char *in, char *out)
{
	while (*in && *in != '.')
		*out++ = *in++;
	*out = 0;
}

/*
============
COM_FileExtension
============
*/
char *COM_FileExtension (char *in)
{
	static char exten[8];
	int             i;

	while (*in && *in != '.')
		in++;
	if (!*in)
		return "";
	in++;
	for (i=0 ; i<7 && *in ; i++,in++)
		exten[i] = *in;
	exten[i] = 0;
	return exten;
}

/*
============
COM_FileBase
============
*/
void COM_FileBase (char *in, char *out)
{
	char *s, *s2;

	s = in + strlen(in) - 1;

	while (s != in && *s != '.')
		s--;
	
	for (s2 = s ; *s2 && *s2 != '/' ; s2--)
	;
	
	if (s-s2 < 2)
		strcpy (out,"?model?");
	else
	{
		s--;
		strncpy (out,s2+1, s-s2);
		out[s-s2] = 0;
	}
}


/*
==================
COM_DefaultExtension
==================
*/
void COM_DefaultExtension (char *path, char *extension)
{
	char    *src;
//
// if path doesn't have a .EXT, append extension
// (extension should include the .)
//
	src = path + strlen(path) - 1;

	while (*src != '/' && src != path)
	{
		if (*src == '.')
			return;                 // it has an extension
		src--;
	}

	strcat (path, extension);
}


/*
==============
COM_Parse

Parse a token out of a string
==============
*/
char *COM_Parse (char *data)
{
#if 0
	// regular q1 version
	int             c;
	int             len;
	
	len = 0;
	com_token[0] = 0;
	
	if (!data)
		return NULL;
		
// skip whitespace
skipwhite:
	while ( (c = *data) <= ' ')
	{
		if (c == 0)
			return NULL;                    // end of file;
		data++;
	}
	
// skip // comments
	if (c=='/' && data[1] == '/')
	{
		while (*data && *data != '\n')
			data++;
		goto skipwhite;
	}
	

// handle quoted strings specially
	if (c == '\"')
	{
		data++;
		while (1)
		{
			c = *data++;
			if (c=='\"' || !c)
			{
				com_token[len] = 0;
				return data;
			}
			com_token[len] = c;
			len++;
		}
	}

// parse single characters
	if (c=='{' || c=='}'|| c==')'|| c=='(' || c=='\'' || c==':')
	{
		com_token[len] = c;
		len++;
		com_token[len] = 0;
		return data+1;
	}

// parse a regular word
	do
	{
		com_token[len] = c;
		data++;
		len++;
		c = *data;
	if (c=='{' || c=='}'|| c==')'|| c=='(' || c=='\'' || c==':')
			break;
	} while (c>32);
	
	com_token[len] = 0;
	return data;
#else
	// qw version
	int c;
	int len;

	len = 0;
	com_token[0] = 0;

	if (!data) return NULL;

	// skip whitespace
skipwhite:
	while ((c = *data) <= ' ')
	{
		// eof
		if (c == 0) return NULL;
		data++;
	}

	// skip // comments
	if (c=='/' && data[1] == '/')
	{
		while (*data && *data != '\n')
			data++;
		goto skipwhite;
	}

	// handle quoted strings specially
	if (c == '\"')
	{
		data++;

		while (1)
		{
			c = *data++;

			if (c == '\"' || !c)
			{
				com_token[len] = 0;
				return data;
			}

			com_token[len] = c;
			len++;
		}
	}

	// parse a regular word
	do
	{
		com_token[len] = c;
		data++;
		len++;
		c = *data;
	} while (c > 32);

	com_token[len] = 0;

	return data;
#endif
}


/*
================
COM_CheckParm

Returns the position (1 to argc-1) in the program's argument list
where the given parameter apears, or 0 if not present
================
*/
int COM_CheckParm (char *parm)
{
	int             i;
	
	for (i=1 ; i<com_argc ; i++)
	{
		if (!com_argv[i])
			continue;               // NEXTSTEP sometimes clears appkit vars.
		if (!Q_strcmp (parm,com_argv[i]))
			return i;
	}
		
	return 0;
}

/*
================
COM_CheckRegistered

Looks for the pop.txt file and verifies it.
Sets the "registered" cvar.
Immediately exits out if an alternate game was attempted to be started without
being registered.
================
*/
void COM_CheckRegistered (void)
{
	int             h;
	unsigned short  check[128];
	int                     i;

	// allow this in shareware too
	Cvar_Set ("cmdline", com_cmdline);

	COM_OpenFile ("gfx/pop.lmp", &h);
	static_registered = 0;

	if (h == -1)
	{
#if WINDED
		Sys_Error ("This dedicated server requires a full registered copy of Quake");
#endif
		Con_Printf ("Playing shareware version.\n");
		return;
	}

	Sys_FileRead (h, check, sizeof (check));
	COM_CloseFile (h);

	for (i = 0; i < 128; i++)
	{
		if (pop[i] != (unsigned short) BigShort (check[i]))
		{
			Con_Printf ("Corrupted pop.lmp file - reverting to shareware.");
			return;
		}
	}

	Cvar_Set ("registered", "1");
	static_registered = 1;
	Con_Printf ("Playing registered version.\n");
}


void COM_Path_f (void);


/*
================
COM_InitArgv
================
*/
void COM_InitArgv (int argc, char **argv)
{
	bool        safe;
	int             i, j, n;

	// reconstitute the command line for the cmdline externally visible cvar
	n = 0;

	for (j = 0; (j < MAX_NUM_ARGVS) && (j < argc); j++)
	{
		i = 0;

		while ((n < (CMDLINE_LENGTH - 1)) && argv[j][i])
			com_cmdline[n++] = argv[j][i++];

		if (n < (CMDLINE_LENGTH - 1))
			com_cmdline[n++] = ' ';
		else break;
	}

	com_cmdline[n] = 0;

	safe = false;

	for (com_argc = 0; (com_argc < MAX_NUM_ARGVS) && (com_argc < argc); com_argc++)
	{
		largv[com_argc] = argv[com_argc];

		if (!Q_strcmp ("-safe", argv[com_argc]))
			safe = true;
	}

	if (safe)
	{
		// force all the safe-mode switches. Note that we reserved extra space in
		// case we need to add these, so we don't need an overflow check
		for (i = 0; i < NUM_SAFE_ARGVS; i++)
		{
			largv[com_argc] = safeargvs[i];
			com_argc++;
		}
	}

	largv[com_argc] = argvdummy;
	com_argv = largv;
}


/*
================
COM_Init
================
*/
cmd_t COM_Path_f_Cmd ("path", COM_Path_f);

void COM_Init (char *basedir)
{
	byte    swaptest[2] = {1,0};

// set the byte swapping variables in a portable manner 
	if ( *(short *)swaptest == 1)
	{
		bigendien = false;
		BigShort = ShortSwap;
		LittleShort = ShortNoSwap;
		BigLong = LongSwap;
		LittleLong = LongNoSwap;
		BigFloat = FloatSwap;
		LittleFloat = FloatNoSwap;
	}
	else
	{
		bigendien = true;
		BigShort = ShortNoSwap;
		LittleShort = ShortSwap;
		BigLong = LongNoSwap;
		LittleLong = LongSwap;
		BigFloat = FloatNoSwap;
		LittleFloat = FloatSwap;
	}

	COM_InitFilesystem ();
	COM_CheckRegistered ();
}


/*
============
va

does a varargs printf into a temp buffer, so I don't need to have
varargs versions of all text functions.
FIXME: make this buffer size safe someday
============
*/
char    *va(char *format, ...)
{
	va_list         argptr;
	static char             string[1024];
	
	va_start (argptr, format);
	vsprintf (string, format,argptr);
	va_end (argptr);

	return string;  
}


/// just for debugging
int     memsearch (byte *start, int count, int search)
{
	int             i;
	
	for (i=0 ; i<count ; i++)
		if (start[i] == search)
			return i;
	return -1;
}

/*
=============================================================================

QUAKE FILESYSTEM

=============================================================================
*/

int     com_filesize;


//
// in memory
//

typedef struct
{
	char    name[MAX_QPATH];
	int             filepos, filelen;
} packfile_t;

typedef struct pack_s
{
	char    filename[MAX_OSPATH];
	int             handle;
	int             numfiles;
	packfile_t      *files;
} pack_t;

//
// on disk
//
typedef struct
{
	char    name[56];
	int             filepos, filelen;
} dpackfile_t;

typedef struct
{
	char    id[4];
	int             dirofs;
	int             dirlen;
} dpackheader_t;

#define MAX_FILES_IN_PACK       2048

char    com_gamedir[MAX_OSPATH];

// --- configuration file location -------------------------------------------------------
//
// There is exactly one config file, and this is it.  The engine reads it and writes it
// through these two paths and never through the search path, so a config.cfg that
// happens to sit somewhere else (a copy in the base directory next to id1, a mod
// directory, a pak) can no longer shadow the file the player's settings are saved to.
//
//   com_configreadpath   read at start-up  (an older copy in the base directory is
//                                           adopted once, then saved to the game dir)
//   com_configpath       written on exit / on "writeconfig"
char    com_configreadpath[MAX_OSPATH];
char    com_configpath[MAX_OSPATH];
char    com_basedir[MAX_OSPATH];        // base directory of this session (for fallbacks)
bool    com_configexisted = false;      // a config file was found at start-up
bool    com_configmigrating = false;    // using an older base-directory copy for this run

static bool COM_FileExists (const char *path)
{
	FILE *f = fopen (path, "rb");

	if (!f) return false;

	fclose (f);
	return true;
}


/*
================
COM_ConfigPath

The file settings are saved to.  Always inside the game directory (id1), which is where
savegames, screenshots and demos go as well.
================
*/
char *COM_ConfigPath (void)
{
	return com_configpath[0] ? com_configpath : (char *) "config.cfg";
}


/*
================
COM_ConfigReadPath

The file settings are read from.  Normally the same file COM_ConfigPath returns; on a
first run after an older install the copy from the base directory is used once so the
player keeps the settings he already had.
================
*/
char *COM_ConfigReadPath (void)
{
	return com_configreadpath[0] ? com_configreadpath : COM_ConfigPath ();
}


/*
================
COM_ConfigExisted

false only on a genuinely fresh install (no config.cfg anywhere): that is the one run
that gets the hardware probe and the shipped defaults.
================
*/
bool COM_ConfigExisted (void)
{
	return com_configexisted;
}


/*
================
COM_ConfigMigrating

True while an older config.cfg from the base directory is being used for this session;
settings are saved to the game directory from then on.
================
*/
bool COM_ConfigMigrating (void)
{
	return com_configmigrating;
}


/*
================
COM_SetupConfigPaths
================
*/
void COM_SetupConfigPaths (char *basedir)
{
	char gamecfg[MAX_OSPATH];
	char basecfg[MAX_OSPATH];

	gamecfg[0] = basecfg[0] = 0;

	Q_strcpy (com_basedir, basedir);

	snprintf (gamecfg, sizeof (gamecfg), "%s/config.cfg", com_gamedir);
	snprintf (basecfg, sizeof (basecfg), "%s/config.cfg", basedir);

	bool havegame = COM_FileExists (gamecfg);
	bool havebase = (Q_strcmp (gamecfg, basecfg) != 0) && COM_FileExists (basecfg);

	Q_strcpy (com_configpath, gamecfg);
	com_configexisted = havegame || havebase;

	// a config.cfg in the base directory next to id1 is the old layout; keep using it
	// for this run (so nothing the player set is lost) but save to the game directory
	// from now on, so there is one file and no question about which one is live
	if (havegame || !havebase)
		Q_strcpy (com_configreadpath, gamecfg);
	else Q_strcpy (com_configreadpath, basecfg);

	com_configmigrating = (!havegame && havebase);
}

typedef struct searchpath_s
{
	char    filename[MAX_OSPATH];
	pack_t  *pack;          // only one of filename / pack / zip will be used
	ZipLoader *zip;         // zip / pk3 archive
	struct searchpath_s *next;
} searchpath_t;

searchpath_t    *com_searchpaths = NULL;

// see common.h
bool            com_quietfile = false;

/*
============
COM_Path_f

============
*/
void COM_Path_f (void)
{
	searchpath_t    *s;

	Con_Printf ("Current search path:\n");

	for (s = com_searchpaths; s; s = s->next)
	{
		if (s->pack)
		{
			Con_Printf ("%s (%i files)\n", s->pack->filename, s->pack->numfiles);
		}
		else if (s->zip) Con_Printf ("%s (%i files)\n", s->zip->path ().c_str (), (int) s->zip->fileCount ());
		else Con_Printf ("%s\n", s->filename);
	}
}


/*
============
COM_WriteFile

The filename will be prefixed by the current game directory
============
*/
void COM_WriteFile (char *filename, void *data, int len)
{
	int             handle;
	char    name[MAX_OSPATH];
	
	sprintf (name, "%s/%s", com_gamedir, filename);

	handle = Sys_FileOpenWrite (name);

	if (handle == -1)
	{
		Sys_Printf ("COM_WriteFile: failed on %s\n", name);
		return;
	}
	
	Sys_Printf ("COM_WriteFile: %s\n", name);
	Sys_FileWrite (handle, data, len);
	Sys_FileClose (handle);
}


/*
============
COM_CreatePath

Only used for CopyFile
============
*/
void    COM_CreatePath (char *path)
{
	char    *ofs;
	
	for (ofs = path+1 ; *ofs ; ofs++)
	{
		if (*ofs == '/')
		{       // create the directory
			*ofs = 0;
			Sys_mkdir (path);
			*ofs = '/';
		}
	}
}


/*
===========
COM_FindFile

Finds the file in the search path.
Sets com_filesize and one of handle or file
===========
*/
int COM_FindFile (char *filename, int *handle, FILE **file)
{
	searchpath_t    *search;
	char            netpath[MAX_OSPATH];
	pack_t          *pak;
	int                     i;
	int                     findtime;

	// don't error out here
	if (file && handle) {Con_Printf ("COM_FindFile: both handle and file set"); goto FileNotFound;}
	if (!file && !handle) {Con_Printf ("COM_FindFile: neither handle or file set"); goto FileNotFound;}

	// search pak files second
	for (search = com_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			// look through all the pak file elements
			pak = search->pack;

			for (i = 0; i < pak->numfiles; i++)
			{
				if (!stricmp (pak->files[i].name, filename))
				{
					// found it!
					if (!com_quietfile) Sys_Printf ("PackFile: %s : %s\n", pak->filename, filename);

					if (handle)
					{
						*handle = pak->handle;
						Sys_FileSeek (pak->handle, pak->files[i].filepos);
					}
					else
					{
						// open a new file on the pakfile
						*file = fopen (pak->filename, "rb");

						// quake bug?  what if (!*file)?
						if (*file)
							fseek (*file, pak->files[i].filepos, SEEK_SET);
						else continue;
					}

					com_filesize = pak->files[i].filelen;

					return com_filesize;
				}
			}
		}
		else if (search->zip)
		{
			// the archive keeps decompressed entries alive, so the memory stays valid while the file is open
			const std::vector<uint8_t> *data = search->zip->getCached (filename);

			if (!data)
			{
				if (search->zip->exists (filename))
					Con_Printf ("COM_FindFile: can't read %s from %s\n", filename, search->zip->path ().c_str ());
				continue;
			}

			if (!com_quietfile) Sys_Printf ("ZipFile: %s : %s\n", search->zip->path ().c_str (), filename);

			com_filesize = (int) data->size ();

			if (handle)
			{
				if (Sys_FileOpenMemory (data->data (), com_filesize, handle) < 0) continue;
			}
			else
			{
				*file = Sys_MemoryFile (data->data (), com_filesize);
				if (!*file) continue;
			}

			return com_filesize;
		}
		else
		{
			// check for a file in the directory tree
			sprintf (netpath, "%s/%s", search->filename, filename);

			findtime = Sys_FileTime (netpath);

			if (findtime == -1) continue;

			if (!com_quietfile) Sys_Printf ("FindFile: %s\n", netpath);
			com_filesize = Sys_FileOpenRead (netpath, &i);

			if (handle)
				*handle = i;
			else
			{
				Sys_FileClose (i);
				*file = fopen (netpath, "rb");
			}

			return com_filesize;
		}
	}

	if (!com_quietfile) Sys_Printf ("FindFile: can't find %s\n", filename);

FileNotFound:;
	if (handle)
		*handle = -1;
	else
		*file = NULL;

	com_filesize = -1;
	return -1;
}


/*
===========
COM_OpenFile

filename never has a leading slash, but may contain directory walks
returns a handle and a length
it may actually be inside a pak file
===========
*/
int COM_OpenFile (char *filename, int *handle)
{
	return COM_FindFile (filename, handle, NULL);
}

/*
===========
COM_FOpenFile

If the requested file is inside a packfile, a new FILE * will be opened
into the file.
===========
*/
int COM_FOpenFile (char *filename, FILE **file)
{
	return COM_FindFile (filename, NULL, file);
}

/*
============
COM_SearchHasFile

true if one search path entry (pak, zip or directory) holds the file
============
*/
static bool COM_SearchHasFile (searchpath_t *search, char *filename)
{
	char netpath[MAX_OSPATH];
	int i;

	if (search->pack)
	{
		for (i = 0; i < search->pack->numfiles; i++)
			if (!stricmp (search->pack->files[i].name, filename))
				return true;

		return false;
	}

	if (search->zip) return search->zip->exists (filename);

	sprintf (netpath, "%s/%s", search->filename, filename);

	return Sys_FileTime (netpath) != -1;
}


/*
============
COM_FindFirstOf

tries stem.ext for each extension in turn. Search path priority comes first: the highest
location that holds any of them wins, and the extension order only decides inside that
location. found receives the name, e.g. "gfx/conback.png".
============
*/
bool COM_FindFirstOf (char *stem, char **exts, char *found, int foundsize)
{
	searchpath_t *search;
	int i;

	for (search = com_searchpaths; search; search = search->next)
	{
		for (i = 0; exts[i]; i++)
		{
			char name[MAX_OSPATH];

			snprintf (name, sizeof (name), "%s.%s", stem, exts[i]);

			if (COM_SearchHasFile (search, name))
			{
				snprintf (found, foundsize, "%s", name);
				return true;
			}
		}
	}

	return false;
}


/*
============
COM_CloseFile

If it is a pak file handle, don't really close it
============
*/
void COM_CloseFile (int h)
{
	searchpath_t    *s;
	
	for (s = com_searchpaths ; s ; s=s->next)
		if (s->pack && s->pack->handle == h)
			return;
			
	Sys_FileClose (h);
}


/*
============
COM_LoadFile

Filename are reletive to the quake directory.
Always appends a 0 byte.
============
*/
byte    *loadbuf;
int     loadsize;

byte *COM_LoadFile (char *path, int usehunk)
{
	int     h;
	byte    *buf;
	int     len;

	buf = NULL;     // quiet compiler warning

	// look for it in the filesystem or pack files
	len = COM_OpenFile (path, &h);

	if (h == -1)
		return NULL;

	if (usehunk == 1)
		buf = (byte *) Heap_TagAlloc (TAG_HUNKFILE, len + 1);
	else if (usehunk == 2)
		buf = (byte *) Heap_TempAlloc (len + 1);
	else if (usehunk == 0)
	{
		// this call is never used but support for it remains... sigh...
		buf = (byte *) Heap_QMalloc (len + 1);
	}
	else if (usehunk == 4)
	{
		if (len + 1 > loadsize)
			buf = (byte *) Heap_TempAlloc (len + 1);
		else
			buf = loadbuf;
	}
	else
	{
		Con_DPrintf ("COM_LoadFile: bad usehunk\n");
		return NULL;
	}

	if (!buf)
	{
		Con_DPrintf ("COM_LoadFile: not enough space for %s", path);
		return NULL;
	}

	((byte *) buf)[len] = 0;

	static bool inupdate = false;

	if (!inupdate)
	{
		// if this is called from SCR_UpdateScreen it will totally barf on the menus,
		// as menu pic caching will cause SCR_UpdateScreen to recursively call itself
		// forever.  We could implement a sexy solution with loads of global bools to
		// track where this is all coming from, but I think the easier thing to do is
		// to just preload all of the cache pics at startup.  Next release!
		inupdate = true;
		Draw_BeginDisc ();
		// SCR_UpdateScreen ();
		inupdate = false;
	}

	Sys_FileRead (h, buf, len);
	COM_CloseFile (h);

	Draw_EndDisc ();

	return buf;
}


byte *COM_LoadHunkFile (char *path)
{
	return COM_LoadFile (path, 1);
}

byte *COM_LoadTempFile (char *path)
{
	return COM_LoadFile (path, 2);
}

// uses temp hunk if larger than bufsize
byte *COM_LoadStackFile (char *path, void *buffer, int bufsize)
{
	byte    *buf;

	loadbuf = (byte *)buffer;
	loadsize = bufsize;
	buf = COM_LoadFile (path, 4);
	
	return buf;
}

/*
============================================================================

PACK DIRECTORY LAYOUTS

============================================================================
*/

#define PACKLAYOUT_NAMEFIRST	0
#define PACKLAYOUT_POSFIRST		1

#define MAX_PAKFILES 64

// natural (numeric-aware) comparison for pak names: pak2 < pak10
static int COM_PakNameCompare (const void *a, const void *b)
{
	const char *s1 = (const char *) a;
	const char *s2 = (const char *) b;

	while (*s1 && *s2)
	{
		if (isdigit ((unsigned char) *s1) && isdigit ((unsigned char) *s2))
		{
			int v1 = 0, v2 = 0;

			while (isdigit ((unsigned char) *s1)) v1 = v1 * 10 + (*s1++ - '0');
			while (isdigit ((unsigned char) *s2)) v2 = v2 * 10 + (*s2++ - '0');

			if (v1 != v2) return v1 - v2;
			continue;
		}

		int c1 = tolower ((unsigned char) *s1);
		int c2 = tolower ((unsigned char) *s2);

		if (c1 != c2) return c1 - c2;

		s1++;
		s2++;
	}

	return (int) strlen (s1) - (int) strlen (s2);
}

static int COM_PackNameLooksSane (const char *name)
{
	// a pak name is a relative path: printable, no leading slash, and it has an extension
	int len = 0;
	int dot = false;

	while (len < 56 && name[len])
	{
		unsigned char c = (unsigned char) name[len];

		if (c < 32 || c > 126 || c == '\\') return false;
		if (c == '.') dot = true;
		if (c == '/') dot = false;

		len++;
	}

	if (!len || !dot) return false;
	if (name[0] == '/') return false;

	return true;
}

static int COM_PackLayout (dpackfile_t *info, int numfiles, int size)
{
	int namefirst = 0, posfirst = 0;

	for (int i = 0; i < numfiles && i < 16; i++)
	{
		int *p = (int *) &info[i];

		if (COM_PackNameLooksSane (info[i].name))
		{
			int pos = LittleLong (info[i].filepos);
			int len = LittleLong (info[i].filelen);

			if (pos >= 12 && len > 0 && pos <= size && len <= size - pos) namefirst++;
		}

		if (COM_PackNameLooksSane ((char *) &p[2]))
		{
			int pos = LittleLong (p[0]);
			int len = LittleLong (p[1]);

			if (pos >= 12 && len > 0 && pos <= size && len <= size - pos) posfirst++;
		}
	}

	if (!namefirst && posfirst) return PACKLAYOUT_POSFIRST;
	if (namefirst && !posfirst) return PACKLAYOUT_NAMEFIRST;

	// ambiguous (or empty): fall back to the classic layout
	return posfirst > namefirst ? PACKLAYOUT_POSFIRST : PACKLAYOUT_NAMEFIRST;
}


/*
=================
COM_LoadPackFile

Takes an explicit (not game tree related) path to a pak file.

Loads the header and directory, adding the files at the beginning
of the list so they override previous pack files.
=================
*/
pack_t *COM_LoadPackFile (char *packfile)
{
	dpackheader_t header;
	int i;
	packfile_t *newfiles;
	int numpackfiles;
	pack_t *pack;
	int packhandle;
	dpackfile_t *info;
	unsigned short crc;

	int packsize = Sys_FileOpenRead (packfile, &packhandle);

	if (packsize == -1)
		return NULL;

	Sys_FileRead (packhandle, (void *) &header, sizeof (header));

	if (header.id[0] != 'P' || header.id[1] != 'A' || header.id[2] != 'C' || header.id[3] != 'K')
	{
		Con_Printf ("%s is not a packfile", packfile);
		Sys_FileClose (packhandle);
		return NULL;
	}

	header.dirofs = LittleLong (header.dirofs);
	header.dirlen = LittleLong (header.dirlen);

	numpackfiles = header.dirlen / sizeof (dpackfile_t);

	// a few pak writers store the file count in dirlen instead of the directory size
	if (!numpackfiles && header.dirlen > 0 && (header.dirlen * (int) sizeof (dpackfile_t) + header.dirofs) <= packsize)
	{
		numpackfiles = header.dirlen;
		header.dirlen = numpackfiles * sizeof (dpackfile_t);
	}

	newfiles = (packfile_t *) Heap_TagAlloc (TAG_FILESYSTEM, numpackfiles * sizeof (packfile_t));
	info = (dpackfile_t *) Heap_TempAlloc (numpackfiles * sizeof (dpackfile_t));

	Sys_FileSeek (packhandle, header.dirofs);
	Sys_FileRead (packhandle, (void *) info, header.dirlen);

	// parse the directory
	//
	// the pak directory entry on disk is normally { int filepos; int filelen; char name[56]; }
	// but this engine's own dpackfile_t (and therefore any pak written by its tools) puts the
	// name first.  Rather than reject half the paks in the world we work out which layout a
	// given file uses once, up front, and then parse accordingly.
	{
		int layout = COM_PackLayout (info, numpackfiles, packsize);

		for (i = 0; i < numpackfiles; i++)
		{
			if (layout == PACKLAYOUT_NAMEFIRST)
			{
				memcpy (newfiles[i].name, info[i].name, 56);
				newfiles[i].filepos = LittleLong (info[i].filepos);
				newfiles[i].filelen = LittleLong (info[i].filelen);
			}
			else
			{
				int *p = (int *) &info[i];

				newfiles[i].filepos = LittleLong (p[0]);
				newfiles[i].filelen = LittleLong (p[1]);
				memcpy (newfiles[i].name, &p[2], 56);
			}

			newfiles[i].name[55] = 0;
		}
	}

	pack = (pack_t *) Heap_TagAlloc (TAG_FILESYSTEM, sizeof (pack_t));
	strcpy (pack->filename, packfile);
	pack->handle = packhandle;
	pack->numfiles = numpackfiles;
	pack->files = newfiles;

	Con_Printf ("Added packfile %s (%i files)\n", packfile, numpackfiles);

	if (getenv ("PAKDEBUG"))
		for (i = 0; i < numpackfiles && i < 4; i++)
			Con_Printf ("   [%i] '%s' pos %i len %i\n", i, newfiles[i].name, newfiles[i].filepos, newfiles[i].filelen);
	return pack;
}


/*
================
COM_AddGameDirectory

Sets com_gamedir, adds the directory to the head of the path,
then loads and adds pak1.pak pak2.pak ... 
================
*/
void COM_AddGameDirectory (char *dir)
{
	int i;
	searchpath_t *search;
	pack_t *pak;
	ZipLoader *zip;
	char pakfile[MAX_OSPATH];

	strcpy (com_gamedir, dir);

	// Archives in this directory, each linked in at the head of the search path, so later ones override earlier ones:
	//   pak0.pak pak1.pak ...  in *numeric* order (pak1 overrides pak0, as in Quake)
	//   zip / pk3 files        linked after the paks, so they override the paks of this directory
	// The directory itself is linked last, so loose files override both.
	DIR *pakdir = opendir (dir);

	if (pakdir)
	{
		char paknames[MAX_PAKFILES][64];
		char zipnames[MAX_PAKFILES][64];
		int numpaks = 0;
		int numzips = 0;
		struct dirent *ent;

		while ((ent = readdir (pakdir)) != NULL)
		{
			int len = strlen (ent->d_name);

			if (len < 5) continue;

			if (strcasecmp (ent->d_name + len - 4, ".pak") == 0)
			{
				if (numpaks == MAX_PAKFILES) continue;

				strncpy (paknames[numpaks], ent->d_name, 63);
				paknames[numpaks][63] = 0;
				numpaks++;
			}
			else if (strcasecmp (ent->d_name + len - 4, ".zip") == 0 || strcasecmp (ent->d_name + len - 4, ".pk3") == 0)
			{
				if (numzips == MAX_PAKFILES) continue;

				strncpy (zipnames[numzips], ent->d_name, 63);
				zipnames[numzips][63] = 0;
				numzips++;
			}
		}

		closedir (pakdir);

		// natural sort so that pak2 comes before pak10
		qsort (paknames, numpaks, sizeof (paknames[0]), COM_PakNameCompare);
		qsort (zipnames, numzips, sizeof (zipnames[0]), COM_PakNameCompare);

		for (i = 0; i < numpaks; i++)
		{
			// load the pak file
			sprintf (pakfile, "%s/%s", dir, paknames[i]);
			pak = COM_LoadPackFile (pakfile);

			if (pak)
			{
				// link it in
				search = (searchpath_t *) Heap_TagAlloc (TAG_FILESYSTEM, sizeof (searchpath_t));
				search->pack = pak;
				search->zip = NULL;
				search->next = com_searchpaths;
				com_searchpaths = search;
			}
		}

		for (i = 0; i < numzips; i++)
		{
			sprintf (pakfile, "%s/%s", dir, zipnames[i]);
			zip = new ZipLoader;

			if (zip->open (pakfile))
			{
				Con_Printf ("Added zip %s (%i files)\n", pakfile, (int) zip->fileCount ());

				search = (searchpath_t *) Heap_TagAlloc (TAG_FILESYSTEM, sizeof (searchpath_t));
				search->pack = NULL;
				search->zip = zip;
				search->next = com_searchpaths;
				com_searchpaths = search;
			}
			else
			{
				Con_Printf ("Couldn't open zip %s\n", pakfile);
				delete zip;
			}
		}
	}

	if (getenv ("PAKDEBUG"))
	{
		for (searchpath_t *d = com_searchpaths; d; d = d->next)
			Con_Printf ("searchpath: %s\n", d->pack ? d->pack->filename : d->zip ? d->zip->path ().c_str () : d->filename);
	}

	// add the directory to the search path
	// this is done last as using a linked list will search in the reverse order to which they
	// are added, so we ensure that the filesystem overrides pak and zip files
	search = (searchpath_t *) Heap_TagAlloc (TAG_FILESYSTEM, sizeof(searchpath_t));
	strcpy (search->filename, dir);
	search->pack = NULL;
	search->zip = NULL;
	search->next = com_searchpaths;
	com_searchpaths = search;
}


/*
================
COM_AddLooseSearchPath

Adds a plain directory to the *end* of the search path, so it is searched after the game
directory and its pak files.  This is how loose trees that live next to the game directory
(textures/, music/, ...) are picked up without being able to shadow the real game data.
================
*/
static void COM_AddLooseSearchPath (char *dir)
{
	searchpath_t *search = (searchpath_t *) Heap_TagAlloc (TAG_FILESYSTEM, sizeof (searchpath_t));

	Q_strncpy (search->filename, dir, MAX_OSPATH);
	search->pack = NULL;
	search->zip = NULL;
	search->next = NULL;

	if (!com_searchpaths)
	{
		com_searchpaths = search;
		return;
	}

	searchpath_t *s = com_searchpaths;

	while (s->next) s = s->next;

	s->next = search;
}


void COM_CheckContentDirectory (cvar_t *contdir, bool createifneeded)
{
	// now that we give the user control over the names of some of these
	// we'll need to perform some validation.  note: this function happens at
	// runtime, and possibly when the UI isn't even available yet, so we
	// can't display any errors and let the user correct them.  Also, it seems
	// bad form to crash the game, so instead we silently correct.

	// create the directory if needed
	if (createifneeded) Sys_mkdir (contdir->string);
}


// stuff we need to drop and reload
void GL_ReleaseTextures (void);
void Host_WriteConfiguration (void);
void Draw_Init (void);
void HUD_Init (void);
void SCR_Init (void);
void R_InitResourceTextures (void);
void GL_InitUnderwaterTexture (void);
void Draw_InvalidateMapshot (void);
void Menu_SaveLoadInvalidate (void);
void S_StopAllSounds (bool clear);
void D_FlushCaches (void);
void Mod_ClearAll (void);
void S_ClearSounds (void);


bool COM_StringContains (char *str1, char *str2)
{
	// sanity check args
	if (!str1) return false;
	if (!str2) return false;

	// OK, perf-wise it sucks, but - hey! - it doesn't really matter for the circumstances it's used in.
	for (int i = 0; ; i++)
	{
		if (!str1[i]) break;
		if (!strnicmp (&str1[i], str2, strlen (str2))) return true;
	}

	// not found
	return false;
}


void COM_LoadGame (char *gamename)
{
	if (host_initialized)
	{
		// store out our configuration before we go to the new game
		Host_WriteConfiguration ();

		// start with a clean filesystem
		com_searchpaths = NULL;
		Heap_TagFree (TAG_FILESYSTEM);

		// drop everything we need to drop
		Heap_TagFree (TAG_HUNKFILE);
		CL_Disconnect_f ();
		GL_ReleaseTextures ();

		// prevent screen updates while changing
		scr_disabled_for_loading = true;

		// clear everything else
		S_StopAllSounds (true);
		D_FlushCaches ();
		Mod_ClearAll ();
		S_ClearSounds ();
	}

	char basedir[MAX_OSPATH];

	// -basedir <path>
	// Overrides the system supplied base directory (under GAMENAME)
	// this is always active for the entire session
	int i = COM_CheckParm ("-basedir");

	if (i && i < com_argc-1)
		strcpy (basedir, com_argv[i + 1]);
	else strcpy (basedir, host_parms.basedir);

	int j = strlen (basedir);

	if (j > 0)
	{
		// remove terminating slash
		if ((basedir[j - 1] == '\\') || (basedir[j - 1] == '/'))
			basedir[j - 1] = 0;
	}

	// allow -game rogue/hipnotic/quoth as well as -rogue/hipnotic/quoth here
	if (COM_StringContains (gamename, "rogue")) Cvar_Set (&com_rogue, 1);
	if (COM_StringContains (gamename, "hipnotic")) Cvar_Set (&com_hipnotic, 1);
	if (COM_StringContains (gamename, "quoth")) Cvar_Set (&com_quoth, 1);

	// check status of add-ons; nothing yet...
	rogue = hipnotic = quoth = false;
	standard_quake = true;

	if (com_rogue.value)
	{
		rogue = true;
		standard_quake = false;
	}

	if (com_hipnotic.value)
	{
		hipnotic = true;
		standard_quake = false;
	}

	if (com_quoth.value)
	{
		// quoth needs this for it's hud layout.
		// hipnotic = true;
		quoth = true;
		standard_quake = false;
	}

	// now add the base directory (ID1) (lowest priority)
	COM_AddGameDirectory (va ("%s/%s", basedir, GAMENAME));

	// add these in the same order as ID do (mission packs always get second-lowest priority)
	if (rogue) COM_AddGameDirectory (va ("%s/rogue", basedir));
	if (hipnotic) COM_AddGameDirectory (va ("%s/hipnotic", basedir));
	if (quoth) COM_AddGameDirectory (va ("%s/quoth", basedir));

	// add any other games in the list (everything else gets highest priority)
	char *thisgame = gamename;
	char *nextgame = gamename;

	for (;;)
	{
		// no more games
		if (!thisgame) break;
		if (!thisgame[0]) break;

		// find start pointer to next game
		for (int i = 0; ; i++)
		{
			if (thisgame[i] == 0)
			{
				// end of list
				nextgame = &thisgame[i];
				break;
			}

			if (thisgame[i] == '\n')
			{
				// character after delimiter
				nextgame = &thisgame[i + 1];
				thisgame[i] = 0;
				break;
			}
		}

		// if false the game has already been loaded and so we don't load it again
		bool loadgame = true;

		// check for games already loaded
		if (!stricmp (thisgame, "rogue")) loadgame = false;
		if (!stricmp (thisgame, "hipnotic")) loadgame = false;
		if (!stricmp (thisgame, "quoth")) loadgame = false;
		if (!stricmp (thisgame, GAMENAME)) loadgame = false;

		// only load it if it hasn't already been loaded
		if (loadgame)
		{
			// do something interesting with thisgame
			Con_Printf ("Loading Game: \"%s\"...\n", thisgame);
			COM_AddGameDirectory (va ("%s/%s", basedir, thisgame));
		}

		// go to next game
		thisgame = nextgame;
	}

	// the base directory itself gets the lowest priority of all, so a loose textures/ (or
	// music/, or quake.rc) sitting next to id1 is found without overriding the game data
	COM_AddLooseSearchPath (basedir);

	// now that com_gamedir and the base directory are both known, decide which
	// config.cfg this session reads and which one it writes
	COM_SetupConfigPaths (basedir);

	// if the host isn't already up, don't bring anything up yet
	if (!host_initialized) return;

	// reload everything that needs to be reloaded
	host_basepal = (byte *) COM_LoadHunkFile ("gfx/palette.lmp");
	host_colormap = (byte *) COM_LoadHunkFile ("gfx/colormap.lmp");
	W_LoadWadFile ("gfx.wad");
	Draw_Init ();
	HUD_Init ();
	SCR_Init ();
	R_InitResourceTextures ();
	GL_InitUnderwaterTexture ();
	Draw_InvalidateMapshot ();
	Menu_SaveLoadInvalidate ();

	// not disabled any more
	scr_disabled_for_loading = false;

	// force a vid_restart to flush anything else video-wise
	Cbuf_InsertText ("vid_restart\n");
	Cbuf_Execute ();

	Con_Printf ("\n");

	// reload the configs as they may have changed
	Cbuf_InsertText ("exec quake.rc\n");
}


void COM_Game_f (void)
{
	if (Cmd_Argc () < 2)
	{
		// this can come in from either a "game" or a "gamedir" command, so notify the user of the command they actually issued
		Con_Printf ("%s <gamename> <gamename> <gamename>...\nchanges the currently loaded game\n", Cmd_Argv (0));
		return;
	}

	// alloc space to copy out the game dirs
	// can't send cmd_args in direct as we will be modifying it...
	// matches space allocated for cmd_argv in cmd.cpp
	// can't alloc this dynamically as it takes down the engine (ouch!) - 80K ain't too bad anyway
	static char gamedirs[81920];
	gamedirs[0] = 0;

	// copy out delimiting with \n so that we can parse the string
	for (int i = 1; i < Cmd_Argc (); i++)
	{
		// we made sure that we had enough space above so we don't need to check for overflow here.
		strcat (gamedirs, Cmd_Argv (i));

		// don't forget the delimiter!
		strcat (gamedirs, "\n");
	}

	// load using the generated gamedirs string
	COM_LoadGame (gamedirs);
}

// qrack uses gamedir
cmd_t COM_Game_Cmd ("game", COM_Game_f);
cmd_t COM_GameDir_Cmd ("gamedir", COM_Game_f);

void COM_InitFilesystem (void)
{
	// check for expansion packs
	// (these are only checked at startup as the player might want to switch them off during gameplay; otherwise
	// they would be enforced on always)
	if (COM_CheckParm ("-rogue")) Cvar_Set (&com_rogue, 1);
	if (COM_CheckParm ("-hipnotic")) Cvar_Set (&com_hipnotic, 1);
	if (COM_CheckParm ("-quoth")) Cvar_Set (&com_quoth, 1);

	// -game <gamedir>
	// adds gamedir as an override game
	int i = COM_CheckParm ("-game");

	// load the specified game
	if (i && i < com_argc - 1)
		COM_LoadGame (com_argv[i + 1]);
	else COM_LoadGame (NULL);
}

