#include "g_local.h"
#include "bg_saga.h"

// toy map endings: one action figure per offense player, of the class that player was when the round ended.
// the map places them: info_notnull toywin1.. (on the truck's counter, "target" = what to turn to, "angle" = facing at
// first, "wait" = seconds before turning) and toylose1.. (on the road, "speed"; they follow the path_corners from
// truck1 at their own distance beside it). they are posed here by level time instead of by the NPC code

#define TOYEND_TURN		600		// msec turning to the treat
#define TOYEND_STAGGER	110		// msec between neighbors
#define TOYEND_PICKUP	400		// msec to reach running speed
#define TOYEND_STEPS	3		// parts of one meal

extern gentity_t *NPC_Spawn_Do(gentity_t *client_ent, gentity_t *ent);
extern qboolean gSiegeRoundBegun;
extern qboolean gSiegeRoundEnded;
extern qboolean gSiegeRoundWinningTeam;

// the types are written into the map's toyend.npc from its class files, so they follow the classes' models
static const char *toyEndTypes[SPC_MAX] = {
	"toyend_assault",	// SPC_INFANTRY
	"toyend_scout",		// SPC_VANGUARD
	"toyend_tech",		// SPC_SUPPORT
	"toyend_jedi",		// SPC_JEDI
	"toyend_demo",		// SPC_DEMOLITIONIST
	"toyend_hw",		// SPC_HEAVY_WEAPONS
};

// the round just ended: remember what everyone on offense was playing
void G_ToyEndCapture(void) {
	if (level.siegeMap != SIEGEMAP_TOY)
		return;

	level.numToyEnd = 0;
	for (int i = 0; i < level.maxclients; i++) {
		gentity_t *ent = &g_entities[i];
		if (!ent->inuse || !ent->client || ent->client->pers.connected != CON_CONNECTED ||
			ent->client->sess.sessionTeam != TEAM_RED || ent->client->siegeClass < 0)
			continue;
		level.toyEnd[level.numToyEnd++].playerClass = bgSiegeClasses[ent->client->siegeClass].playerClass;
	}
}

// endmatch in round 1: the map was held. only the ending plays; there is no round 2 to set up
qboolean G_ToyEndForced(void) {
	if (level.siegeMap != SIEGEMAP_TOY || g_gametype.integer != GT_SIEGE || level.siegeStage != SIEGESTAGE_ROUND1 ||
		level.intermissiontime || level.intermissionQueued || gSiegeRoundEnded)
		return qfalse;

	G_ToyEndCapture();
	gSiegeRoundBegun = qfalse;
	gSiegeRoundEnded = qtrue;
	gSiegeRoundWinningTeam = TEAM_BLUE;
	return qtrue;
}

// a tied match ends as if the map was held, without its target3 (the sad trombone)
qboolean G_ToyEndTied(void) {
	return level.siegeMap == SIEGEMAP_TOY && level.siegeMatchWinner == SIEGEMATCHWINNER_TIE;
}

// the intermission just started, with everyone already moved to it
void G_ToyEndSpawn(int winningTeam) {
	if (level.siegeMap != SIEGEMAP_TOY)
		return;
	if (G_ToyEndTied())
		winningTeam = TEAM_BLUE;

	// the treats wait inside the truck, which is about to drive off without them
	if (winningTeam != TEAM_RED) {
		gentity_t *treat = NULL;
		while ((treat = G_Find(treat, FOFS(targetname), "treatsgo")) != NULL)
			treat->r.svFlags |= SVF_NOCLIENT;
	}

	for (int i = 0; i < level.numToyEnd; i++) {
		toyEndFigure_t *fig = &level.toyEnd[i];
		fig->ent = fig->spot = NULL;

		gentity_t *spot = G_Find(NULL, FOFS(targetname), va("%s%d", winningTeam == TEAM_RED ? "toywin" : "toylose", i + 1));
		if (!spot || fig->playerClass < 0 || fig->playerClass >= SPC_MAX)
			continue;

		gentity_t *spawner = G_Spawn();
		if (!spawner)
			return;
		spawner->classname = "NPC_spawner";
		// a live map's npc file can't change: each later version ships its own types, toyend2_* on v2, toyend3_* on v3, ...
		spawner->NPC_type = level.toyVersion >= 3 ? G_NewString(va("toyend%d_%s", level.toyVersion, toyEndTypes[fig->playerClass] + 7)) :
			level.toyV2 ? G_NewString(va("toyend2_%s", toyEndTypes[fig->playerClass] + 7)) : (char *)toyEndTypes[fig->playerClass];
		spawner->count = 1;
		spawner->spawnflags = 64 | 128; // not solid, may start in solid
		G_SetOrigin(spawner, spot->s.origin);
		VectorCopy(spot->s.origin, spawner->s.origin);
		VectorCopy(spot->s.angles, spawner->s.angles);

		gentity_t *npc = NPC_Spawn_Do(NULL, spawner); // frees the spawner
		if (!npc || !npc->client || !npc->NPC)
			continue;
		npc->think(npc); // NPC_Begin now, or it would only show up a moment later
		npc->think = NULL;
		npc->nextthink = 0;
		// projectiles and splash knock them about (G_Damage), but nothing hurts them; movers ignore them (G_MoverPush)
		npc->takedamage = level.toyV3 ? qtrue : qfalse;
		npc->r.contents = level.toyV3 ? CONTENTS_BODY : 0;
		npc->clipmask = 0;
		npc->NPC->stats.nodmgfrom = -1;
		npc->r.svFlags |= SVF_BROADCAST;
		fig->ent = npc;
		fig->spot = spot;
		fig->anim = -1;
		fig->tauntNum = 0;
		VectorClear(fig->poseVel);
		VectorClear(fig->knockOfs);
		VectorClear(fig->knockVel);
		fig->knockTime = level.time;
		fig->treat = spot->target ? G_Find(NULL, FOFS(targetname), spot->target) : NULL;

		fig->from = G_Find(NULL, FOFS(targetname), "truck1");
		fig->to = fig->from && fig->from->target ? G_Find(NULL, FOFS(targetname), fig->from->target) : NULL;
		if (fig->to) {
			vec3_t dir, start;
			VectorSubtract(fig->to->s.origin, fig->from->s.origin, dir);
			dir[2] = 0;
			VectorNormalize(dir);
			VectorSubtract(spot->s.origin, fig->from->s.origin, start);
			fig->side = start[0] * -dir[1] + start[1] * dir[0];
			fig->legDist = -(start[0] * dir[0] + start[1] * dir[1]);
		}
	}
}

// a meal, over and over: reach for the treat, hand to the mouth, hold it there, hand down
static const struct {
	int anim, hold; // msec to stay on the last frame
} toyEndMeal[TOYEND_STEPS] = {
	{ BOTH_ENGAGETAUNT,		0 },
	{ BOTH_TALKCOMM1START,	700 },
	{ BOTH_TALKCOMM1STOP,	100 },
};

static void ToyEndAnim(toyEndFigure_t *fig, int anim) {
	playerState_t *ps = &fig->ent->client->ps;
	fig->anim = anim;
	ps->legsAnim = ps->torsoAnim = anim;
	ps->legsFlip = !ps->legsFlip;
	ps->torsoFlip = !ps->torsoFlip;
}

qboolean G_ToyEndFigure(gentity_t *ent) {
	if (!level.toyV3 || !level.intermissiontime)
		return qfalse;
	for (int i = 0; i < level.numToyEnd; i++) {
		if (level.toyEnd[i].ent == ent)
			return qtrue;
	}
	return qfalse;
}

#define TOYEND_KNOCK_FRICTION	0.6f	// ground speed kept per 50 ms
#define TOYEND_KNOCK_STEP		8		// how far feet may sink and still count as standing

// a knocked figure flies, falls and slides off its pose; the pose goes on from wherever it ends up
static void ToyEndKnock(toyEndFigure_t *fig, vec3_t origin) {
	gentity_t *ent = fig->ent;
	vec3_t kick, from, to;
	trace_t tr;
	int msec = Com_Clampi(0, 200, level.time - fig->knockTime);

	fig->knockTime = level.time;
	VectorSubtract(ent->client->ps.velocity, fig->poseVel, kick); // what G_Damage added since the last pose
	VectorAdd(fig->knockVel, kick, fig->knockVel);
	if (VectorCompare(fig->knockVel, vec3_origin) && VectorCompare(fig->knockOfs, vec3_origin))
		return;

	float dt = msec / 1000.0f;
	vec3_t mins;
	VectorCopy(ent->r.mins, mins);
	mins[2] += TOYEND_KNOCK_STEP; // a spot may sink its feet a little into the counter
	VectorAdd(origin, fig->knockOfs, from);
	fig->knockVel[2] -= g_gravity.value * dt;
	VectorMA(from, dt, fig->knockVel, to);
	trap_Trace(&tr, from, mins, ent->r.maxs, to, ent->s.number, MASK_PLAYERSOLID & ~CONTENTS_BODY);
	if (!tr.startsolid && !tr.allsolid) {
		VectorSubtract(tr.endpos, origin, fig->knockOfs);
		if (tr.fraction < 1) { // slide along what it hit
			float d = DotProduct(fig->knockVel, tr.plane.normal);
			if (d < 0)
				VectorMA(fig->knockVel, -d, tr.plane.normal, fig->knockVel);
		}
		// standing on something: no fall, and the ground slows it down
		VectorCopy(tr.endpos, from);
		VectorCopy(tr.endpos, to);
		to[2] -= TOYEND_KNOCK_STEP + 2;
		trap_Trace(&tr, from, mins, ent->r.maxs, to, ent->s.number, MASK_PLAYERSOLID & ~CONTENTS_BODY);
		if (tr.fraction < 1 && tr.plane.normal[2] > 0.7f && fig->knockVel[2] <= 0) {
			float keep = Tick_Decay(TOYEND_KNOCK_FRICTION, msec);
			if (fig->knockOfs[2] < 0) // feet back on what it fell onto
				fig->knockOfs[2] = tr.endpos[2] + TOYEND_KNOCK_STEP - origin[2];
			fig->knockVel[2] = 0;
			fig->knockVel[0] *= keep;
			fig->knockVel[1] *= keep;
			if (VectorLength(fig->knockVel) < 5)
				VectorClear(fig->knockVel);
		}
	}
	VectorAdd(origin, fig->knockOfs, origin);
}

static void ToyEndPose(toyEndFigure_t *fig, const vec3_t pose, float yaw, const vec3_t velocity) {
	gentity_t *ent = fig->ent;
	playerState_t *ps = &ent->client->ps;
	vec3_t angles = { 0, yaw, 0 }, origin;

	VectorCopy(pose, origin);
	if (level.toyV3)
		ToyEndKnock(fig, origin);
	VectorCopy(velocity, fig->poseVel);
	VectorCopy(origin, ps->origin);
	VectorCopy(velocity, ps->velocity);
	VectorCopy(angles, ps->viewangles);
	ps->groundEntityNum = ENTITYNUM_WORLD;

	G_SetOrigin(ent, (float *)origin);
	G_SetAngles(ent, angles);
	ent->s.pos.trType = ent->s.apos.trType = TR_INTERPOLATE;
	VectorAdd(velocity, fig->knockVel, ent->s.pos.trDelta);
	ent->s.angles2[YAW] = 0; // legs straight ahead
	ent->s.groundEntityNum = ENTITYNUM_WORLD;
	ent->s.legsAnim = ps->legsAnim;
	ent->s.torsoAnim = ps->torsoAnim;
	ent->s.legsFlip = ps->legsFlip;
	ent->s.torsoFlip = ps->torsoFlip;
	trap_LinkEntity(ent);
}

// on the counter: wait for the treats, turn to the nearest one, then reach for it and eat, again and again
static void ToyEndEat(toyEndFigure_t *fig, int msec) {
	gentity_t *treat = fig->treat;
	float yaw = fig->spot->s.angles[YAW];

	msec -= (int)(fig->spot->wait * 1000);
	if (treat && msec > 0) {
		vec3_t dir;
		VectorSubtract(treat->s.origin, fig->spot->s.origin, dir);
		float f = Com_Clamp(0, 1, (float)msec / TOYEND_TURN);
		f = f * f * (3 - 2 * f);
		yaw = AngleNormalize360(yaw + f * AngleSubtract(vectoyaw(dir), yaw));
	}

	msec -= TOYEND_TURN;
	if (treat && msec >= 0) {
		int length[TOYEND_STEPS], cycle = 0, step = 0;
		for (int i = 0; i < TOYEND_STEPS; i++)
			cycle += length[i] = BG_AnimLength(fig->ent->localAnimIndex, toyEndMeal[i].anim) + toyEndMeal[i].hold;
		fig->tauntNum = msec / cycle + 1;
		for (msec %= cycle; msec >= length[step]; step++)
			msec -= length[step];
		if (fig->anim != toyEndMeal[step].anim)
			ToyEndAnim(fig, toyEndMeal[step].anim);
	}
	else if (fig->anim != BOTH_STAND1)
		ToyEndAnim(fig, BOTH_STAND1);

	ToyEndPose(fig, fig->spot->s.origin, yaw, vec3_origin);
}

// on the road: run after the truck along its path, keeping the starting distance beside it
static void ToyEndRun(toyEndFigure_t *fig, int msec) {
	if (!fig->to)
		return;

	if (fig->anim != BOTH_RUN1)
		ToyEndAnim(fig, BOTH_RUN1);

	float speed = fig->spot->speed ? fig->spot->speed : 250;
	float dist = msec < TOYEND_PICKUP ? speed * msec * msec / (2.0f * TOYEND_PICKUP) / 1000 : speed * (msec - TOYEND_PICKUP / 2) / 1000;

	// legs of the path; the last one goes on forever
	vec3_t dir;
	float length;
	while (1) {
		VectorSubtract(fig->to->s.origin, fig->from->s.origin, dir);
		dir[2] = 0;
		length = VectorNormalize(dir);
		gentity_t *next = dist - fig->legDist > length && fig->to->target ? G_Find(NULL, FOFS(targetname), fig->to->target) : NULL;
		if (!next)
			break;
		fig->legDist += length;
		fig->from = fig->to;
		fig->to = next;
	}

	vec3_t origin, velocity;
	VectorMA(fig->from->s.origin, dist - fig->legDist, dir, origin);
	origin[0] += fig->side * -dir[1];
	origin[1] += fig->side * dir[0];
	origin[2] = fig->spot->s.origin[2];
	VectorScale(dir, speed * Com_Clamp(0, 1, (float)msec / TOYEND_PICKUP), velocity);
	ToyEndPose(fig, origin, vectoyaw(dir), velocity);
}

void G_ToyEndFrame(void) {
	if (level.siegeMap != SIEGEMAP_TOY || !level.intermissiontime)
		return;

	for (int i = 0; i < level.numToyEnd; i++) {
		toyEndFigure_t *fig = &level.toyEnd[i];
		if (!fig->ent || !fig->ent->inuse || !fig->ent->client)
			continue;
		int msec = level.time - level.intermissiontime - i % 4 * TOYEND_STAGGER;
		if (msec < 0)
			msec = 0;
		if (!Q_stricmpn(fig->spot->targetname, "toywin", 6))
			ToyEndEat(fig, msec);
		else
			ToyEndRun(fig, msec);
	}
}
