// sv_tick.h -- fixed timestep accumulator for the server
//
// The engine renders at whatever rate the video card (or vid_maxfps) allows, but the
// world has to be simulated in fixed slices: friction, acceleration, gravity and the
// per-frame think loop all integrate over host_frametime, so a server that runs once
// per rendered frame plays differently at 60 and at 300 fps.
//
// This is the timekeeping half of that, kept free of engine state so it can be tested.

#ifndef SV_TICK_H
#define SV_TICK_H

// Pulls one frame's worth of real time through the accumulator and returns how many
// fixed steps should be simulated for it.  Time that doesn't fill a whole step stays in
// *accum for the next frame, so the average simulation rate is exactly 1/steptime.
//
// If the frame was so late that it would need more than maxsteps, the backlog is
// dropped rather than run as a burst: a hitch should lose simulation time (as the old
// 0.1s host_frametime clamp did) instead of making the world fast-forward.
static inline int SV_TickSteps (float *accum, float frametime, float steptime, int maxsteps)
{
	if (!accum || steptime <= 0.0f || maxsteps <= 0)
		return 0;

	if (frametime <= 0.0f)
		return 0;

	*accum += frametime;

	int steps = 0;

	while (*accum >= steptime && steps < maxsteps)
	{
		*accum -= steptime;
		steps++;
	}

	// still behind after the maximum number of steps: give up on the backlog
	if (*accum >= steptime)
		*accum = 0.0f;

	return steps;
}

#endif // SV_TICK_H
