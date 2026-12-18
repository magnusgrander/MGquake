

#include "quakedef.h"

void Sys_PageIn (void *ptr, int size);


/*
====================================================================================================================================

		QUAKE MEMORY ALLOCATION

	Memory allocation is fully dynamic with no upper bounds (aside from the amount of physical memory in your machine).

	Each memory allocation is assigned a "tag", which must be a positive integer (for simplicity, no technical reason).
	Tags 0 to 100 are reserved for system startup allocations (filesystem, palette, colormap, etc).
	Tags 101 to 500 are reserved for server and maps/models/etc.
	Tag 666 is reserved for the sv.edicts array, as this needs special handling for expansion.

	Don't use the standard library functions, as debug versions are different to release versions.

====================================================================================================================================
*/

typedef struct heapblock_s
{
	void *data;
	int tag;
	int size;
	struct heapblock_s *next;
} heapblock_t;

heapblock_t *heapblocks = NULL;


#ifdef HEAP_GUARD
// Guarded allocator for debugging: every block ends exactly on a PROT_NONE page, so any
// write past the end of any engine allocation faults at the instruction that does it
// (instead of silently trashing the neighbouring heap block and crashing much later).
#include <sys/mman.h>

typedef struct heapguard_s
{
	void *base;			// start of the mapping
	size_t mapsize;		// total mapping length
} heapguard_t;

static void *GuardAlloc (size_t size)
{
	size_t pages = ((size + sizeof (heapguard_t) + 4095) & ~(size_t) 4095);
	size_t mapsize = pages + 4096;

	byte *base = (byte *) mmap (NULL, mapsize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (base == MAP_FAILED) Sys_Error ("Heap_GlobalAlloc: out of memory (%u bytes)", (unsigned) size);

	mprotect (base + pages, 4096, PROT_NONE);

	// the payload ends exactly on the guard page
	byte *data = base + pages - size;

	heapguard_t *hdr = (heapguard_t *) data - 1;

	hdr->base = base;
	hdr->mapsize = mapsize;

	return data;
}

static void GuardFree (void *memptr)
{
	heapguard_t *hdr = (heapguard_t *) memptr - 1;

	if (munmap (hdr->base, hdr->mapsize))
		Sys_Error ("Heap_GlobalFree: bad pointer %p", memptr);
}
#endif

// the generic allocator (Heap_QMalloc) - always zeroed, always 4-byte aligned
void *Heap_GlobalAlloc (size_t size)
{
	if ((int) size < 0) Sys_Error ("Heap_GlobalAlloc: size < 0");

	// allocate on 4 byte boundaries
	size = ((size + 3) & ~(size_t) 3);

	if (!size) size = 4;

#ifdef HEAP_GUARD
	void *data = GuardAlloc (size);
#else
	void *data = calloc (1, size);
#endif

	if (!data) Sys_Error ("Heap_GlobalAlloc: out of memory (%u bytes)", (unsigned) size);

	return data;
}

void Heap_GlobalFree (void *memptr)
{
	if (!memptr) return;

#ifdef HEAP_GUARD
	GuardFree (memptr);
#else
	free (memptr);
#endif
}


void Heap_Report_f (void)
{
	heapblock_t *hb = NULL;
	int highesttag = 0;

	// get the highest tag in use
	for (hb = heapblocks; hb; hb = hb->next)
		if (hb->tag > highesttag)
			highesttag = hb->tag;

	// track total used as well
	int totalram = 0;

	// check allocations for all tags
	for (int tag = 0; tag <= highesttag; tag++)
	{
		// amount of RAM allocated
		int tagram = 0;
		int tagblocks = 0;

		// accumulate
		for (hb = heapblocks; hb; hb = hb->next)
		{
			if (hb->tag == tag && hb->data)
			{
				tagram += hb->size;
				tagblocks++;
			}
		}

		totalram += tagram;

		if (tagram)
		{
			if (tagram < 1024)
				Con_Printf ("Tag %04i uses %0.2f KB RAM ", tag, (float) tagram / 1024.0f);
			else Con_Printf ("Tag %04i uses %0.2f MB RAM ", tag, ((float) tagram / 1024.0f) / 1024.0f);

			Con_Printf ("in %i blocks ", tagblocks);

			// check against the well-known tags
			if (tag == TAG_STARTUP)
				Con_Printf ("(generic startup)");
			else if (tag == TAG_CLIENTSTARTUP)
				Con_Printf ("(client startup)");
			else if (tag == TAG_FILESYSTEM)
				Con_Printf ("(filesystem)");
			else if (tag == TAG_BRUSHMODELS)
				Con_Printf ("(brush models)");
			else if (tag == TAG_ALIASMODELS)
				Con_Printf ("(alias models)");
			else if (tag == TAG_SPRITEMODELS)
				Con_Printf ("(sprite models)");
			else if (tag == TAG_CLIENTSTRUCT)
				Con_Printf ("(client structures)");
			else if (tag == TAG_PARTICLES)
				Con_Printf ("(particles)");
			else if (tag == TAG_SV_EDICTS)
				Con_Printf ("(sv.edicts structure)");
			else if (tag == TAG_SOUND)
				Con_Printf ("(sounds in-game)");
			else if (tag == TAG_SOUNDSTARTUP)
				Con_Printf ("(sound startup)");
			else if (tag == TAG_PROGS)
				Con_Printf ("(Progs/QC)");
			else if (tag == TAG_LOADMODELS)
				Con_Printf ("(Loaded models)");
			else if (tag == TAG_HUNKFILE)
				Con_Printf ("(Hunkfile)");
			else if (tag == TAG_SIZEBUF)
				Con_Printf ("(size buffer)");
			else if (tag > 999)
				Con_Printf ("(temporary allocations)");
			else if (tag > 100)
				Con_Printf ("(per-map allocations)");
			else Con_Printf ("(permanent allocations)");

			Con_Printf ("\n");
		}
	}

	if (totalram) Con_Printf ("Total RAM used: %0.2f MB\n", ((float) totalram / 1024.0f) / 1024.0f);

	// check number of blocks unused
	int unusedblocks = 0;
	int totalblocks = 0;

	for (hb = heapblocks; hb; hb = hb->next)
	{
		if (!hb->data) unusedblocks++;
		totalblocks++;
	}

	Con_Printf ("%i unused heap blocks (%i total)\n", unusedblocks, totalblocks);
}


void *Heap_TagAlloc (int tag, int size)
{
	if (tag < 0)
	{
		Sys_Error ("Heap_TagAlloc: tag < 0");
		return NULL;
	}

	if (size < 0)
	{
		Sys_Error ("Heap_TagAlloc: size < 0");
		return NULL;
	}

	heapblock_t *hb = NULL;

	// allocate on DWORD boundaries
	size = ((size + 3) & ~3);

	// look for an available block
	for (hb = heapblocks; hb; hb = hb->next)
		if (!hb->data)
			break;

	// didn't get one
	if (!hb)
	{
		// allocate a new block
		hb = (heapblock_t *) calloc (1, sizeof (heapblock_t));

		// when the machine is out of memory this used to be the first thing to notice,
		// by faulting on the NULL it got back
		if (!hb) Sys_Error ("Heap_TagAlloc: out of memory (%i bytes, tag %i)", size, tag);

		// link it in
		hb->next = heapblocks;
		heapblocks = hb;
	}

	// fill it in
	hb->size = size;
	hb->tag = tag;

	// allocate data and clear it to 0
	// (quake expects this and assumes it in many cases)
	hb->data = Heap_GlobalAlloc (size ? size : 4);

	// return what we got
	return hb->data;
}


void *Heap_TempAlloc (int size)
{
	// so that the first call will go to 0
	static int heap_temptag = -1;

	// next tag in cycle
	heap_temptag++;

	// cycle 0 to 3
	heap_temptag &= 3;

	// free anything that might be using this tag
	// (protection against two consecutive calls inadvertently freeing anything that might be currently in use)
	Heap_TagFree (TAG_TEMPORARY1 + heap_temptag);

	// alloc from current cycle
	return Heap_TagAlloc (TAG_TEMPORARY1 + heap_temptag, size);
}


void Heap_Free101Plus (void)
{
	int freedata = 0;

	for (heapblock_t *hb = heapblocks; hb; hb = hb->next)
	{
		if (hb->tag > 100 && hb->data)
		{
			freedata += hb->size;

			Heap_GlobalFree (hb->data);
			hb->data = NULL;
			hb->size = 0;
		}
	}

	Con_DPrintf ("Released %0.3f MB Heap Memory\n", (float) freedata / 1024 / 1024);
}


void Heap_TagFree (int tag)
{
	int freedata = 0;

	for (heapblock_t *hb = heapblocks; hb; hb = hb->next)
	{
		if (hb->tag == tag && hb->data)
		{
			freedata += hb->size;

			Heap_GlobalFree (hb->data);
			hb->data = NULL;
			hb->size = 0;
		}
	}

	// because this can happen at runtime we don't compress or report
}


cmd_t Heap_Report_Cmd ("heap_report", Heap_Report_f);


void Heap_Check (void)
{
	// the CRT heap validates itself; just walk our block list to catch corruption
	for (heapblock_t *hb = heapblocks; hb; hb = hb->next)
		if (hb->data && hb->size <= 0) Sys_Error ("Heap_Check: Trashed Heap");
}


void Heap_Init (void)
{
	heapblocks = NULL;
}

