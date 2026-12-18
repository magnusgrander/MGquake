// gl_sprite.cpp -- sprite model drawing

#include "quakedef.h"
#include "gl_quake.h"

/*
=============================================================

  SPRITE MODELS

=============================================================
*/

/*
================
R_GetSpriteFrame
================
*/
mspriteframe_t *R_GetSpriteFrame (entity_t *currententity)
{
	msprite_t		*psprite;
	mspritegroup_t	*pspritegroup;
	mspriteframe_t	*pspriteframe;
	int				i, numframes, frame;
	float			*pintervals, fullinterval, targettime, time;

	psprite = currententity->model->sh;
	frame = currententity->frame;

	if ((frame >= psprite->numframes) || (frame < 0))
	{
		Con_Printf ("R_DrawSprite: no such frame %d\n", frame);
		frame = 0;
	}

	if (psprite->frames[frame].type == SPR_SINGLE)
	{
		pspriteframe = psprite->frames[frame].frameptr;
	}
	else
	{
		pspritegroup = (mspritegroup_t *) psprite->frames[frame].frameptr;
		pintervals = pspritegroup->intervals;
		numframes = pspritegroup->numframes;
		fullinterval = pintervals[numframes - 1];

		time = cl.time + currententity->syncbase;

		// when loading in Mod_LoadSpriteGroup, we guaranteed all interval values
		// are positive, so we don't have to worry about division by 0
		targettime = time - ((int) (time / fullinterval)) * fullinterval;

		for (i = 0; i < (numframes - 1); i++)
		{
			if (pintervals[i] > targettime)
				break;
		}

		pspriteframe = pspritegroup->frames[i];
	}

	return pspriteframe;
}


/*
=================
R_DrawSpriteModel

=================
*/
#define VectorScalarMult(a,b,c) {(c)[0] = (a)[0] * (b); (c)[1] = (a)[1] * (b); (c)[2] = (a)[2] * (b);}

void R_DrawSpriteModel (entity_t *e)
{
	vec3_t	point;
	mspriteframe_t	*frame;
	float		*up, *right;
	vec3_t		v_forward, v_right, v_up;
	msprite_t	*psprite;
	vec3_t		fixed_origin;
	vec3_t		temp;
	float		angle, sr, cr;

	// don't even bother culling, because it's just a single polygon without a surface cache
	frame = R_GetSpriteFrame (e);
	psprite = currententity->model->sh;

	VectorCopy (e->origin, fixed_origin);

	switch (psprite->type)
	{
	case SPR_ORIENTED:
		// bullet marks on walls
		AngleVectors (currententity->angles, v_forward, v_right, v_up);

		VectorScalarMult (v_forward, -2, temp);
		VectorAdd (temp, fixed_origin, fixed_origin);

		up = v_up;
		right = v_right;
		break;

	case SPR_VP_PARALLEL_UPRIGHT:
		v_up[0] = 0;
		v_up[1] = 0;
		v_up[2] = 1;

		up = v_up;
		right = vright;
		break;

	case SPR_FACING_UPRIGHT:
		VectorSubtract (currententity->origin, r_origin, v_forward);
		v_forward[2] = 0;
		VectorNormalize (v_forward);

		v_right[0] = v_forward[1];
		v_right[1] = -v_forward[0];
		v_right[2] = 0;

		v_up[0] = 0;
		v_up[1] = 0;
		v_up[2] = 1;

		up = v_up;
		right = v_right;
		break;

	case SPR_VP_PARALLEL:
		// normal sprite
		up = vup;
		right = vright;
		break;

	case SPR_VP_PARALLEL_ORIENTED:
		angle = currententity->angles[ROLL] * (M_PI / 180.0);
		sr = sin (angle);
		cr = cos (angle);

		v_right[0] = vright[0] * cr + vup[0] * sr;
		v_right[1] = vright[1] * cr + vup[1] * sr;
		v_right[2] = vright[2] * cr + vup[2] * sr;

		v_up[0] = vright[0] * -sr + vup[0] * cr;
		v_up[1] = vright[1] * -sr + vup[1] * cr;
		v_up[2] = vright[2] * -sr + vup[2] * cr;

		up = v_up;
		right = v_right;
		break;

	default:
		// unknown type - just assume it's normal and Con_DPrintf it
		up = vup;
		right = vright;
		Con_DPrintf ("R_DrawSpriteModel - Unknown Sprite Type %i\n", psprite->type);
		break;
	}

	GL_BindTexture (frame->texture);

	posstcolvert_t sprverts[4];

	VectorMA (fixed_origin, frame->down, up, point);
	VectorMA (point, frame->left, right, point);
	sprverts[0].xyz[0] = point[0]; sprverts[0].xyz[1] = point[1]; sprverts[0].xyz[2] = point[2];
	sprverts[0].st[0] = 0; sprverts[0].st[1] = 1;

	VectorMA (fixed_origin, frame->up, up, point);
	VectorMA (point, frame->left, right, point);
	sprverts[1].xyz[0] = point[0]; sprverts[1].xyz[1] = point[1]; sprverts[1].xyz[2] = point[2];
	sprverts[1].st[0] = 0; sprverts[1].st[1] = 0;

	VectorMA (fixed_origin, frame->up, up, point);
	VectorMA (point, frame->right, right, point);
	sprverts[2].xyz[0] = point[0]; sprverts[2].xyz[1] = point[1]; sprverts[2].xyz[2] = point[2];
	sprverts[2].st[0] = 1; sprverts[2].st[1] = 0;

	VectorMA (fixed_origin, frame->down, up, point);
	VectorMA (point, frame->right, right, point);
	sprverts[3].xyz[0] = point[0]; sprverts[3].xyz[1] = point[1]; sprverts[3].xyz[2] = point[2];
	sprverts[3].st[0] = 1; sprverts[3].st[1] = 1;

	for (int i = 0; i < 4; i++)
		sprverts[i].color = 0xffffffff;

	GL_DrawDynamic (gl_VAO_PosStCol, sprverts, 4, GL_TRIANGLE_FAN);
}


void GL_DrawSpriteModels (void)
{
	if (!r_drawentities.value) return;
	if (!(r_renderflags & R_RENDERSPRITE)) return;

	Shader *sh = sh_Sprite;

	sh->Use ();
	GL_SetMVP (sh);

	GL_SetAlphaBlend (true);
	GL_SetDepthWrite (false);

	for (int i = 0; i < cl_numvisedicts; i++)
	{
		currententity = cl_visedicts[i];

		// not a sprite model
		if (currententity->model->type != mod_sprite) continue;

		// draw it
		R_DrawSpriteModel (currententity);
	}

	glUseProgram (0);

	GL_SetDepthWrite (true);
	GL_SetAlphaBlend (false);
}
