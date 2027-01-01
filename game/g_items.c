// Copyright (C) 1999-2000 Id Software, Inc.
//
#include "g_local.h"
#include "G2.h"
#include "q_shared.h"
#include "bg_saga.h"

/*

  Items are any object that a player can touch to gain some effect.

  Pickup will return the number of seconds until they should respawn.

  all items should pop when dropped in lava or slime

  Respawnable items don't actually go away when picked up, they are
  just made invisible and untouchable.  This allows them to ride
  movers and respawn apropriately.
*/


#define	RESPAWN_ARMOR		20
#define	RESPAWN_TEAM_WEAPON	30
#define	RESPAWN_HEALTH		30
#define	RESPAWN_AMMO		40
#define	RESPAWN_HOLDABLE	60
#define	RESPAWN_MEGAHEALTH	120
#define	RESPAWN_POWERUP		120

// Item Spawn flags
#define ITMSF_SUSPEND		1
#define ITMSF_NOPLAYER		2
#define ITMSF_ALLOWNPC		4
#define ITMSF_NOTSOLID		8
#define ITMSF_VERTICAL		16
#define ITMSF_INVISIBLE		32

extern gentity_t *droppedRedFlag;
extern gentity_t *droppedBlueFlag;


//======================================================================
#define MAX_MEDPACK_HEAL_AMOUNT		25
#define MAX_MEDPACK_BIG_HEAL_AMOUNT	50
#define MAX_SENTRY_DISTANCE			256

// For more than four players, adjust the respawn times, up to 1/4.
int adjustRespawnTime(float preRespawnTime, int itemType, int itemTag)
{
	float respawnTime = preRespawnTime;

	if (itemType == IT_WEAPON)
	{
		if (itemTag == WP_THERMAL ||
			itemTag == WP_TRIP_MINE ||
			itemTag == WP_DET_PACK)
		{ //special case for these, use ammo respawn rate
			respawnTime = RESPAWN_AMMO;
		}
	}

	if (!g_adaptRespawn.integer)
	{
		return((int)respawnTime);
	}

	if (level.numPlayingClients > 4)
	{	// Start scaling the respawn times.
		if (level.numPlayingClients > 32)
		{	// 1/4 time minimum.
			respawnTime *= 0.25;
		}
		else if (level.numPlayingClients > 12)
		{	// From 12-32, scale from 0.5 to 0.25;
			respawnTime *= 20.0 / (float)(level.numPlayingClients + 8);
		}
		else 
		{	// From 4-12, scale from 1.0 to 0.5;
			respawnTime *= 8.0 / (float)(level.numPlayingClients + 4);
		}
	}

	if (respawnTime < 1.0)
	{	// No matter what, don't go lower than 1 second, or the pickups become very noisy!
		respawnTime = 1.0;
	}

	return ((int)respawnTime);
}


#define SHIELD_HEALTH				250
#define SHIELD_HEALTH_DEC			10		// 25 seconds	
#define MAX_SHIELD_HEIGHT			254
#define MAX_SHIELD_HALFWIDTH		255
#define SHIELD_HALFTHICKNESS		4
#define SHIELD_PLACEDIST			64

#define SHIELD_SIEGE_HEALTH			2000
#define SHIELD_SIEGE_HEALTH_DEC		(SHIELD_SIEGE_HEALTH/25)	// still 25 seconds.
#define SHIELD_TOY_HEALTH			500		// siege_toy's offense tech; it doesn't decay

static qhandle_t	shieldLoopSound=0;
static qhandle_t	shieldAttachSound=0;
static qhandle_t	shieldActivateSound=0;
static qhandle_t	shieldDeactivateSound=0;
static qhandle_t	shieldDamageSound=0;

// turrets and urban lando npc do not block shield
qboolean EntityBlocksShields(int entNum) {
	gentity_t *ent = &g_entities[entNum];

	if ((
			(ent->s.weapon && (ent->s.weapon == WP_EMPLACED_GUN || ent->s.weapon == WP_TURRET)) ||
			(ent->s.modelindex2 && (ent->s.modelindex2 == G_ModelIndex("models/map_objects/hoth/turret_bottom.md3") || ent->s.modelindex2 == G_ModelIndex("models/map_objects/hoth/turret_top.md3")))
		)
		&& ent->s.eType != ET_NPC && ent->s.eType != ET_PLAYER
		)
	{
		return qfalse;
	}

	if (level.siegeMap == SIEGEMAP_URBAN && ent->s.eType == ET_NPC && VALIDSTRING(ent->NPC_type) && (tolower(*ent->NPC_type) == 'w' || tolower(*ent->NPC_type) == 'p'))
		return qfalse;

	return qtrue;
}

void ShieldRemove(gentity_t *self)
{
	self->think = G_FreeEntity;
	self->nextthink = level.time + 100;
	if (!self->genericValue1) { // if this is the first time ShieldRemove is called, play the deactivate sound and set the forced removal time
		self->genericValue1 = level.time + 100;

		// Play kill sound...
		G_AddEvent(self, EV_GENERAL_SOUND, shieldDeactivateSound);
		self->s.loopSound = 0;
		self->s.loopIsSoundset = qfalse;
	}
}


// whether the shield loses health by itself; one that doesn't lasts until it is destroyed or its owner places another
static qboolean ShieldDecays(const gentity_t *self) {
	return !self->shieldType && !(g_gametype.integer == GT_SIEGE && level.siegeMap == SIEGEMAP_TOY) ? qtrue : qfalse;
}

// Count down the health of the shield.
void ShieldThink(gentity_t *self)
{
	// update shield uptime stat
	if (!level.intermissiontime && g_gametype.integer == GT_SIEGE && self->siegeItemSpawnTime && self->parent && self->parent->client && self->parent - g_entities >= 0 && self->parent - g_entities < MAX_CLIENTS) {
		if (level.siegeMap == SIEGEMAP_HOTH)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_HOTH_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		else if (level.siegeMap == SIEGEMAP_NAR)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_NAR_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		self->siegeItemSpawnTime = level.time;
	}
	self->s.trickedentindex = 0;

	if (ShieldDecays(self)) {
		if (g_gametype.integer == GT_SIEGE)
		{
			self->health -= SHIELD_SIEGE_HEALTH_DEC;
		}
		else
		{
			self->health -= SHIELD_HEALTH_DEC;
		}
		TICKPROBE("shield_decay", self->s.number, g_gametype.integer == GT_SIEGE ? SHIELD_SIEGE_HEALTH_DEC : SHIELD_HEALTH_DEC);
	}
	self->nextthink = TICKFIX(Items) ? G_TickRearmThink(self, 1000) : level.time + 1000;
	if (self->health <= 0)
	{
		if (debug_shieldLog.integer)
		{
			G_LogPrintf("ShieldThink() Removing shield %i by decay\n",
				self - g_entities);
		}
		ShieldRemove(self);
	}
	return;
}


// The shield was damaged to below zero health.
void ShieldDie(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod)
{
	if (self->genericValue1) { // this shield needs to be forcibly removed now or soon
		if (level.time >= self->genericValue1) { // time to be forcibly removed now
			if (debug_shieldLog.integer) {
				G_LogPrintf("ShieldDie() Freeing shield %i by inflictor %i (%s), attacker %i (%s), dmg %i, mod %i\n",
					self - g_entities, inflictor - g_entities, inflictor->classname,
					attacker - g_entities, attacker->classname, damage, mod);
			}
			G_FreeEntity(self);
		}
		return;
	}
	// update shield uptime stat
	if (g_gametype.integer == GT_SIEGE && !level.intermissiontime && self->siegeItemSpawnTime && self->parent && self->parent->client && self->parent - g_entities >= 0 && self->parent - g_entities < MAX_CLIENTS) {
		if (level.siegeMap == SIEGEMAP_HOTH)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_HOTH_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		else if (level.siegeMap == SIEGEMAP_NAR)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_NAR_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		self->siegeItemSpawnTime = 0;
	}

	// Play damaging sound...
	G_AddEvent(self, EV_GENERAL_SOUND, shieldDamageSound);

	if (!inflictor) inflictor = self;
	if (!attacker) attacker = self;
	if (debug_shieldLog.integer)
	{
		G_LogPrintf("ShieldDie() Killing shield %i by inflictor %i (%s), attacker %i (%s), dmg %i, mod %i\n",
			self - g_entities, inflictor - g_entities, inflictor->classname,
			attacker - g_entities, attacker->classname, damage, mod);
	}

	ShieldRemove(self);
}


// The shield had damage done to it.  Make it flicker.
void ShieldPain(gentity_t *self, gentity_t *attacker, int damage)
{
	// Set the itemplaceholder flag to indicate the the shield drawing that the shield pain should be drawn.
	self->think = ShieldThink;
	self->nextthink = level.time + 400;

	// Play damaging sound...
	G_AddEvent(self, EV_GENERAL_SOUND, shieldDamageSound);

	self->s.trickedentindex = 1;

	if (!attacker) attacker = self;
	if (debug_shieldLog.integer)
	{
		G_LogPrintf("ShieldPain() Damaging (dmg %i) shield %i by entity %i (%s)\n",
			damage, self - g_entities, attacker - g_entities, attacker->classname);
	}

	return;
}


// Try to turn the shield back on after a delay.
void ShieldGoSolid(gentity_t *self)
{
	// update shield uptime stat
	if (g_gametype.integer == GT_SIEGE && !level.intermissiontime && self->siegeItemSpawnTime && self->parent && self->parent->client && self->parent - g_entities >= 0 && self->parent - g_entities < MAX_CLIENTS) {
		if (level.siegeMap == SIEGEMAP_HOTH)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_HOTH_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		else if (level.siegeMap == SIEGEMAP_NAR)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_NAR_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		self->siegeItemSpawnTime = level.time;
	}

	trace_t		tr;

	// see if we're valid
	if (ShieldDecays(self))
		self->health--;
	if (self->health <= 0)
	{
		if (debug_shieldLog.integer)
		{
			G_LogPrintf("ShieldGoSolid() Removing shield %i\n",
				self - g_entities);
		}
		ShieldRemove(self);
		return;
	}

	trap_Trace(&tr, self->r.currentOrigin, self->r.mins, self->r.maxs, self->r.currentOrigin, self->s.number, CONTENTS_BODY);
	if (tr.startsolid && EntityBlocksShields(tr.entityNum))
	{	// gah, we can't activate yet
		self->nextthink = TICKFIX(Items) ? G_TickRearmThink(self, 200) : level.time + 200;
		self->think = ShieldGoSolid;
		trap_LinkEntity(self);
	}
	else
	{ // get hard... huh-huh...
		if ((self->s.eFlags & EF_NODRAW))
		{
			if (debug_shieldLog.integer)
			{
				G_LogPrintf("ShieldGoSolid() Enabling shield %i\n",
					self - g_entities);
			}
		}

		self->s.eFlags &= ~EF_NODRAW;

		self->r.contents = CONTENTS_SOLID;
		self->nextthink = TICKFIX(Items) ? G_TickRearmThink(self, 1000) : level.time + 1000;
		self->think = ShieldThink;
		self->takedamage = qtrue;
		trap_LinkEntity(self);

		// Play raising sound...
		G_AddEvent(self, EV_GENERAL_SOUND, shieldActivateSound);
		self->s.loopSound = shieldLoopSound;
		self->s.loopIsSoundset = qfalse;
	}

	return;
}


// Turn the shield off to allow a friend to pass through.
void ShieldGoNotSolid(gentity_t *self)
{
	// update shield uptime stat
	if (g_gametype.integer == GT_SIEGE && !level.intermissiontime && self->siegeItemSpawnTime && self->parent && self->parent->client && self->parent - g_entities >= 0 && self->parent - g_entities < MAX_CLIENTS) {
		if (level.siegeMap == SIEGEMAP_HOTH)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_HOTH_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		else if (level.siegeMap == SIEGEMAP_NAR)
			self->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_NAR_SHIELDUPTIME] += (level.time - self->siegeItemSpawnTime);
		self->siegeItemSpawnTime = level.time;
	}

	qboolean wasSolid = (self->r.contents & CONTENTS_SOLID);

	// make the shield non-solid very briefly
	self->r.contents = 0;
	self->s.eFlags |= EF_NODRAW;
	// nextthink needs to have a large enough interval to avoid excess accumulation of Activate messages
	self->nextthink = level.time + 200;
	self->think = ShieldGoSolid;
	self->takedamage = qfalse;
	trap_LinkEntity(self);

	if (wasSolid)
	{
		// Play kill sound...
		G_AddEvent(self, EV_GENERAL_SOUND, shieldDeactivateSound);
		self->s.loopSound = 0;
		self->s.loopIsSoundset = qfalse;
	}
}


// Somebody (a player) has touched the shield.  See if it is a "friend".
void ShieldTouch(gentity_t *self, gentity_t *other, trace_t *trace)
{
	if (g_gametype.integer >= GT_TEAM)
	{ // let teammates through
	  // compare the parent's team to the "other's" team
		if (self->parent && (self->parent->client) && (other->client))
		{
			if (OnSameTeam(self->parent, other))
			{
				if (!(self->s.eFlags & EF_NODRAW))
				{
					if (debug_shieldLog.integer)
					{
						G_LogPrintf("ShieldTouch() Disabling shield %i for ally entity %i\n", self - g_entities, other - g_entities);
					}
				}
				ShieldGoNotSolid(self);
			}
		}
	}
	else
	{//let the person who dropped the shield through
		if (self->parent && self->parent->s.number == other->s.number)
		{
			if (debug_shieldLog.integer)
			{
				G_LogPrintf("ShieldTouch() Disabling shield %i for owner (non-team gametypes)\n",
					self - g_entities);
			}
			ShieldGoNotSolid(self);
		}
	}
}


// a player who spawns inside a standing shield turns it off, as a teammate of its owner does; ShieldGoSolid
// keeps it off until nobody is in it
void G_SpawnInShield(gentity_t *ent) {
	int list[MAX_GENTITIES];

	if (!ent->client)
		return;
	int n = trap_EntitiesInBox(ent->r.absmin, ent->r.absmax, list, MAX_GENTITIES);
	for (int i = 0; i < n; i++) {
		gentity_t *shield = &g_entities[list[i]];
		if (!shield->inuse || shield->touch != ShieldTouch || !(shield->r.contents & CONTENTS_SOLID))
			continue;
		int k;
		for (k = 0; k < 3; k++) { // overlapping, not just touching
			if (ent->r.absmin[k] >= shield->r.absmax[k] || ent->r.absmax[k] <= shield->r.absmin[k])
				break;
		}
		if (k < 3)
			continue;
		if (debug_shieldLog.integer)
			G_LogPrintf("G_SpawnInShield() Disabling shield %i for client %i spawning in it\n", shield - g_entities, ent - g_entities);
		ShieldGoNotSolid(shield);
	}
}

// siege_toy: how many shields this player's class can have out at once ("maxshields"), 0 = no limit and one per life.
// other maps' released class files have the key too, and there it must do nothing
static int MaxShields(gentity_t *ent) {
	if (level.siegeMap != SIEGEMAP_TOY || g_gametype.integer != GT_SIEGE || !ent || !ent->client || ent - g_entities >= MAX_CLIENTS || ent->client->siegeClass == -1)
		return 0;
	return bgSiegeClasses[ent->client->siegeClass].maxShields;
}

// After a short delay (g_shieldPlaceDelay), create the shield by expanding in all directions.
void CreateShield(gentity_t *ent)
{
	// siege stats: shields placed
	if (ent && ent->parent && ent->parent - g_entities >= 0 && ent->parent - g_entities < MAX_CLIENTS && ent->parent->client) {
		if (level.siegeMap == SIEGEMAP_HOTH) {
			ent->siegeItemSpawnTime = level.time;
			ent->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_HOTH_SHIELDS]++;
		}
		else if (level.siegeMap == SIEGEMAP_NAR) {
			ent->siegeItemSpawnTime = level.time;
			ent->parent->client->sess.siegeStats.mapSpecific[GetSiegeStatRound()][SIEGEMAPSTAT_NAR_SHIELDS]++;
		}
	}

	trace_t		tr;
	vec3_t		end, posTraceEnd, negTraceEnd, start;
	int			height, posWidth, negWidth, halfWidth = 0;
	qboolean	xaxis;
	int			paramData = 0;

	if (!ShieldDecays(ent) && !MaxShields(ent->parent)) {
		// remove old shields
		for (int i = level.maxclients; i < MAX_GENTITIES; i++) {
			gentity_t *oldShield = &g_entities[i];
			if (oldShield == ent)
				continue;
			if (oldShield->die == ShieldDie && oldShield->parent && oldShield->parent->client == ent->parent->client)
				ShieldDie(oldShield, NULL, NULL, 999999, MOD_UNKNOWN);
		}
	}

	float maxHeight = ent->shieldType == CFL_SMALLSHIELD ? 80 : MAX_SHIELD_HEIGHT;
	float maxHalfWidth = ent->shieldType == CFL_SMALLSHIELD ? 60 : MAX_SHIELD_HALFWIDTH;

	// trace upward to find height of shield
	VectorCopy(ent->r.currentOrigin, end);
	end[2] += maxHeight;
	trap_Trace(&tr, ent->r.currentOrigin, NULL, NULL, end, ent->s.number, MASK_SHOT & ~CONTENTS_BODY);
	height = (int)(maxHeight * tr.fraction);

	// use angles to find the proper axis along which to align the shield
	VectorCopy(ent->r.currentOrigin, posTraceEnd);
	VectorCopy(ent->r.currentOrigin, negTraceEnd);

	if ((int)(ent->s.angles[YAW]) == 0) // shield runs along y-axis
	{
		posTraceEnd[1] += maxHalfWidth;
		negTraceEnd[1] -= maxHalfWidth;
		xaxis = qfalse;
	}
	else  // shield runs along x-axis
	{
		posTraceEnd[0] += maxHalfWidth;
		negTraceEnd[0] -= maxHalfWidth;
		xaxis = qtrue;
	}

	// trace horizontally to find extend of shield
	// positive trace
	VectorCopy(ent->r.currentOrigin, start);
	start[2] += (height >> 1);
	trap_Trace(&tr, start, 0, 0, posTraceEnd, ent->s.number, MASK_SHOT & ~CONTENTS_BODY);
	posWidth = maxHalfWidth * tr.fraction;
	// negative trace
	trap_Trace(&tr, start, 0, 0, negTraceEnd, ent->s.number, MASK_SHOT & ~CONTENTS_BODY);
	negWidth = maxHalfWidth * tr.fraction;

	// kef -- monkey with dimensions and place origin in center
	halfWidth = (posWidth + negWidth) >> 1;
	if (xaxis)
	{
		ent->r.currentOrigin[0] = ent->r.currentOrigin[0] - negWidth + halfWidth;
	}
	else
	{
		ent->r.currentOrigin[1] = ent->r.currentOrigin[1] - negWidth + halfWidth;
	}
	ent->r.currentOrigin[2] += (height >> 1);

	int xHalfHeightUp, yHalfHeightUp;
	switch (g_fixShield.integer) {
	case 0: // g_fixShield 0 ==> basejka behavior (y-axis shields are taller, although clients do not draw/predict it properly)
		xHalfHeightUp = (height >> 1);
		yHalfHeightUp = height;
		break;
	case 1: // g_fixShield 1 ==> all shields are fixed (basejka x-axis shield behavior is applied to all shields)
		xHalfHeightUp = yHalfHeightUp = (height >> 1);
		break;
	default: // g_fixShield 2 ==> all shields are broken (basejka y-axis shield behavior is applied to all shields)
		xHalfHeightUp = yHalfHeightUp = height;
		break;
	}

#ifdef NEWMOD_SUPPORT
	if ((xaxis && xHalfHeightUp == height) || (!xaxis && yHalfHeightUp == height))
		ent->s.trickedentindex2 = 1;
	else
		ent->s.trickedentindex2 = 0;
#endif

	// set entity's mins and maxs to new values, make it solid, and link it
	if (xaxis)
	{
		VectorSet(ent->r.mins, -halfWidth, -SHIELD_HALFTHICKNESS, -(height >> 1));
		VectorSet(ent->r.maxs, halfWidth, SHIELD_HALFTHICKNESS, xHalfHeightUp);
	}
	else
	{
		VectorSet(ent->r.mins, -SHIELD_HALFTHICKNESS, -halfWidth, -(height >> 1));
		VectorSet(ent->r.maxs, SHIELD_HALFTHICKNESS, halfWidth, yHalfHeightUp);
	}
	ent->clipmask = MASK_SHOT;
	if (debug_shieldLog.integer)
	{
		G_LogPrintf("CreateShield() Creating shield %i for owner %i, origin (%.3f, %.3f, %.3f), min corner (%.3f, %.3f, %.3f), max corner (%.3f, %.3f, %.3f)\n",
			ent - g_entities,
			ent->s.owner,
			ent->r.currentOrigin[0], ent->r.currentOrigin[1], ent->r.currentOrigin[2],
			ent->r.mins[0], ent->r.mins[1], ent->r.mins[2],
			ent->r.maxs[0], ent->r.maxs[1], ent->r.maxs[2]);
	}

	// Information for shield rendering.

	//	xaxis - 1 bit
	//	height - 0-254 8 bits
	//	posWidth - 0-255 8 bits
	//  negWidth - 0 - 255 8 bits

	paramData = (xaxis << 24) | (height << 16) | (posWidth << 8) | (negWidth);
	ent->s.time2 = paramData;

	if (g_gametype.integer == GT_SIEGE)
	{
		if (ent->shieldType)
			ent->health = ceil((float)(300 * 1));
		else if (level.siegeMap == SIEGEMAP_TOY)
			ent->health = SHIELD_TOY_HEALTH;
		else
			ent->health = ceil((float)(SHIELD_SIEGE_HEALTH * 1));
	}
	else
	{
		ent->health = ceil((float)(SHIELD_HEALTH * 1));
	}

	ent->s.time = ent->health;//???
	ent->pain = ShieldPain;
	ent->die = ShieldDie;
	ent->touch = ShieldTouch;
	ent->genericValue1 = 0; // zero the forced removal time

	// see if we're valid
	trap_Trace(&tr, ent->r.currentOrigin, ent->r.mins, ent->r.maxs, ent->r.currentOrigin, ent->s.number, CONTENTS_BODY);
	if (tr.startsolid && EntityBlocksShields(tr.entityNum))
	{	// Something in the way!
		// make the shield non-solid very briefly
		ent->r.contents = 0;
		ent->s.eFlags |= EF_NODRAW;
		// nextthink needs to have a large enough interval to avoid excess accumulation of Activate messages
		ent->nextthink = level.time + 200;
		ent->think = ShieldGoSolid;
		ent->takedamage = qfalse;
		trap_LinkEntity(ent);

		if (tr.entityNum < 0 || tr.entityNum >= MAX_GENTITIES) tr.entityNum = ent - g_entities;
		if (debug_shieldLog.integer)
		{
			G_LogPrintf("CreateShield() Creating shield %i, entity %i in way (%s)\n",
				ent - g_entities, tr.entityNum, g_entities[tr.entityNum].classname);
		}
	}
	else
	{	// Get solid.
		ent->r.contents = CONTENTS_PLAYERCLIP | CONTENTS_SHOTCLIP;//CONTENTS_SOLID;

		ent->nextthink = level.time;
		ent->think = ShieldThink;

		ent->takedamage = qtrue;
		trap_LinkEntity(ent);

		// Play raising sound...
		G_AddEvent(ent, EV_GENERAL_SOUND, shieldActivateSound);
		ent->s.loopSound = shieldLoopSound;
		ent->s.loopIsSoundset = qfalse;
		if (debug_shieldLog.integer)
		{
			G_LogPrintf("CreateShield() Creating shield %i, free space\n",
				ent - g_entities);
		}
	}

	ShieldGoSolid(ent);

	return;
}

qboolean PlaceShield(gentity_t *playerent) {
	static const gitem_t *shieldItem = NULL;
	gentity_t	*shield = NULL;
	trace_t		tr;
	vec3_t		fwd, pos, dest, mins = {-4,-4, 0}, maxs = {4,4,4};

	if (shieldAttachSound==0)
	{
		shieldLoopSound = G_SoundIndex("sound/movers/doors/forcefield_lp.wav");
		shieldAttachSound = G_SoundIndex("sound/weapons/detpack/stick.wav");
		shieldActivateSound = G_SoundIndex("sound/movers/doors/forcefield_on.wav");
		shieldDeactivateSound = G_SoundIndex("sound/movers/doors/forcefield_off.wav");
		shieldDamageSound = G_SoundIndex("sound/effects/bumpfield.wav");
		shieldItem = BG_FindItemForHoldable(HI_SHIELD);
	}

	// can we place this in front of us?
	AngleVectors (playerent->client->ps.viewangles, fwd, NULL, NULL);
	fwd[2] = 0;
	VectorMA(playerent->client->ps.origin, SHIELD_PLACEDIST, fwd, dest);
	trap_Trace (&tr, playerent->client->ps.origin, mins, maxs, dest, playerent->s.number, MASK_SHOT );
	if (tr.fraction > 0.9)
	{//room in front
		VectorCopy(tr.endpos, pos);
		// drop to floor
		VectorSet( dest, pos[0], pos[1], pos[2] - 4096 );
		trap_Trace( &tr, pos, mins, maxs, dest, playerent->s.number, MASK_SOLID );
		if ( !tr.startsolid && !tr.allsolid )
		{
			// got enough room so place the portable shield
			shield = G_Spawn();

			// Figure out what direction the shield is facing.
			if (fabs(fwd[0]) > fabs(fwd[1]))
			{	// shield is north/south, facing east.
				shield->s.angles[YAW] = 0;
			}
			else
			{	// shield is along the east/west axis, facing north
				shield->s.angles[YAW] = 90;
			}
			shield->think = CreateShield;
			shield->nextthink = level.time + (g_shieldPlaceDelay.integer ? 500 : 0); // 0: powers up on the next frame
			shield->parent = playerent;
			shield->genericValue8 = level.time; // when it was placed
			if (shield->parent && shield->parent->client && shield->parent->client->siegeClass != -1 && bgSiegeClasses[shield->parent->client->siegeClass].classflags & (1 << CFL_SMALLSHIELD))
				shield->shieldType = CFL_SMALLSHIELD;
			else if (shield->parent && shield->parent->client && shield->parent->client->siegeClass != -1 && bgSiegeClasses[shield->parent->client->siegeClass].classflags & (1 << CFL_BIGSMALLSHIELD))
				shield->shieldType = CFL_BIGSMALLSHIELD;
			else
				shield->shieldType = 0;

			// Set team number.
			shield->s.otherEntityNum2 = playerent->client->sess.sessionTeam;

			shield->s.eType = ET_SPECIAL;
			shield->s.modelindex =  HI_SHIELD;	// this'll be used in CG_Useable() for rendering.
			shield->classname = shieldItem->classname;

			shield->r.contents = CONTENTS_TRIGGER;

			shield->touch = 0;
			// using an item causes it to respawn
			shield->use = 0; 

			// allow to ride movers
			shield->s.groundEntityNum = tr.entityNum;

			G_SetOrigin( shield, tr.endpos );

			shield->s.eFlags &= ~EF_NODRAW;
			shield->r.svFlags &= ~SVF_NOCLIENT;

			trap_LinkEntity (shield);

			shield->s.owner = playerent->s.number;
			shield->s.shouldtarget = qtrue;
			if (g_gametype.integer >= GT_TEAM)
			{
				shield->s.teamowner = playerent->client->sess.sessionTeam;
			}
			else
			{
				shield->s.teamowner = 16;
			}

			// Play placing sound...
			if (g_shieldPlaceDelay.integer)
				G_AddEvent(shield, EV_GENERAL_SOUND, shieldAttachSound);
			else // on its own entity: the activate sound is the shield's event this frame
				G_SoundAtLoc(shield->r.currentOrigin, CHAN_AUTO, shieldAttachSound);

			return qtrue;
		}
	}
	// no room
	return qfalse;
}

// whether the player keeps the shield item after placing one
qboolean G_HasMoreShields(gentity_t *ent) {
	return level.shieldsUsedThisLife[ent - g_entities] < MaxShields(ent) ? qtrue : qfalse;
}

// the oldest shields go when a new one is over the limit
static void RemoveOldShields(gentity_t *ent, int max) {
	while (1) {
		gentity_t *oldest = NULL;
		int n = 0;
		for (int i = MAX_CLIENTS; i < level.num_entities; i++) {
			gentity_t *shield = &g_entities[i];
			if (!shield->inuse || shield->parent != ent || shield->s.eType != ET_SPECIAL || shield->s.modelindex != HI_SHIELD ||
				shield->think == G_FreeEntity)
				continue;
			n++;
			if (!oldest || shield->genericValue8 < oldest->genericValue8)
				oldest = shield;
		}
		if (n <= max)
			return;
		ShieldRemove(oldest);
	}
}

void ItemUse_Binoculars(gentity_t *ent)
{
	if (!ent || !ent->client)
	{
		return;
	}

	if (ent->client->emoted)
		return;

	if (ent->client->ps.weaponstate != WEAPON_READY)
	{ //So we can't fool it and reactivate while switching to the saber or something.
		return;
	}

	if (ent->client->ps.zoomMode == 0) // not zoomed or currently zoomed with the disruptor
	{
		ent->client->ps.zoomMode = 2;
		ent->client->ps.zoomLocked = qfalse;
		ent->client->ps.zoomFov = 40.0f;
	}
	else if (ent->client->ps.zoomMode == 2)
	{
		ent->client->ps.zoomMode = 0;
		ent->client->ps.zoomTime = level.time;
	}
}

void ItemUse_Shield(gentity_t *ent)
{
	if (ent && ent->client && ent->client->emoted)
		return;
	int max = MaxShields(ent);
	qboolean placed = PlaceShield(ent);
	if (!max)
		return;
	if (placed) {
		RemoveOldShields(ent, max);
		level.shieldsUsedThisLife[ent - g_entities]++;
	}
	if (G_HasMoreShields(ent))
		G_KeepItem(ent, HI_SHIELD);
}

/*
the use button took the item and selected the next one; with more of it left it stays selected. the client
also cycles its own selection on when it sees the use, and if its item bar was up it sends that item in every usercmd
(invensel) from then on, which would select it again here. so if the client's selection was this item, the one it
would cycle to is remembered and G_FilterInvensel ignores it until the client picks anything else
*/
extern void BG_CycleInven(playerState_t *ps, int direction);
void G_KeepItem(gentity_t *ent, int tag) {
	playerState_t *ps = &ent->client->ps;
	int c = ent - g_entities;

	ps->stats[STAT_HOLDABLE_ITEMS] |= (1 << tag);
	ps->stats[STAT_HOLDABLE_ITEM] = BG_GetItemIndexByTag(tag, IT_HOLDABLE);
	if ((level.siegeMap == SIEGEMAP_TOY && !level.toyV3) || c < 0 || c >= MAX_CLIENTS || (ent->r.svFlags & SVF_BOT) || ent->client->pers.cmd.invensel != tag)
		return;

	playerState_t next = *ps;
	BG_CycleInven(&next, 1);
	int stale = bg_itemlist[next.stats[STAT_HOLDABLE_ITEM]].giTag;
	level.toyStaleSel[c] = stale != tag ? stale : 0;
	level.toyStaleSelTime[c] = level.time;
	level.toyStaleSelArmed[c] = qfalse;
}

#define TOY_STALE_SEL_WAIT	1500	// ms for the client to see the use and latch its next item
void G_FilterInvensel(gentity_t *ent) {
	int c = ent - g_entities;
	usercmd_t *cmd = &ent->client->pers.cmd;

	if (!level.toyStaleSel[c])
		return;
	if (!ent->client->ps.stats[STAT_HOLDABLE_ITEM]) {
		level.toyStaleSel[c] = 0;
		return;
	}
	if (cmd->invensel == level.toyStaleSel[c]) {
		level.toyStaleSelArmed[c] = qtrue;
		cmd->invensel = bg_itemlist[ent->client->ps.stats[STAT_HOLDABLE_ITEM]].giTag;
	}
	else if (level.toyStaleSelArmed[c] || cmd->invensel != bg_itemlist[ent->client->ps.stats[STAT_HOLDABLE_ITEM]].giTag ||
		level.time - level.toyStaleSelTime[c] > TOY_STALE_SEL_WAIT) {
		level.toyStaleSel[c] = 0; // the client picked something itself, or never latched
	}
}

//--------------------------
// PERSONAL ASSAULT SENTRY
//--------------------------

#define PAS_DAMAGE	2

void SentryTouch(gentity_t *ent, gentity_t *other, trace_t *trace)
{
	return;
}

void pas_think( gentity_t *ent );

//----------------------------------------------------------------
void pas_fire( gentity_t *ent )
//----------------------------------------------------------------
{
	vec3_t fwd, myOrg, enOrg;

	VectorCopy(ent->r.currentOrigin, myOrg);
	myOrg[2] += 24;

	VectorCopy(ent->enemy->client->ps.origin, enOrg);
	enOrg[2] += 24;

	VectorSubtract(enOrg, myOrg, fwd);
	VectorNormalize(fwd);
	
	myOrg[0] += fwd[0]*16;
	myOrg[1] += fwd[1]*16;
	myOrg[2] += fwd[2]*16;

	WP_FireTurretMissile(&g_entities[ent->genericValue3], myOrg, fwd, qfalse, 10, 2300, MOD_SENTRY, ent );

	if (TICKFIX(Items))
	{ // G_RunObject re-arms the think from level.time; keep pas_think's carried schedule
		int nextthink = ent->nextthink;
		G_RunObject(ent);
		if (ent->inuse && ent->think == pas_think) // the impact can kill and free it
			ent->nextthink = nextthink;
	}
	else
	{
		G_RunObject(ent);
	}
}

/*
flamethrower sentries, placed by a class with "flamesentry 1" (siege_toy v3's d tech). while aimed at an enemy in reach
they burn him at TOY_FLAME_DPS (armor soaks it first, a saber can't block it) and, once he is out of the flame, for TOY_BURN_MS more
at TOY_BURN_DPS. a burning player sets an unlit teammate within TOY_FIRE_SPREAD on fire (a fresh after-burn), but never
anyone his fire already passed through; a direct hit starts a new fire. any healing puts it out. a player who dies burning leaves a
corpse that burns TOY_BURN_MS and spreads fire the same way, on the body left at respawn too. the map ships the effects and the sound
*/
#define TOY_FLAME_REACH		288
#define TOY_FLAME_CONE		0.94f	// cos of how far off the barrel's aim the flame still reaches someone
#define TOY_FLAME_DPS		25.0f
#define TOY_BURN_DPS		3.0f
#define TOY_BURN_MS			5000
#define TOY_FIRE_SPREAD		48		// a burning player sets teammates this close (center to center) on fire
#define TOY_FLAME_GAP		150		// ms after the last hit when a player counts as out of the flame
#define TOY_FLAME_FX_MS		100		// a held stream: each lasts a little longer, so they join up
#define TOY_FLAME_SWEEP_MS	32		// a turning one: each lasts 50 ms, so it follows the barrel without leaving a fan behind
#define TOY_FLAME_SWEEP_DEG	0.5f	// turned at least this far since the last stream: the turning one
#define TOY_FLAME_FX_DEG	3.0f	// a held stream starts turning at once past this
#define TOY_BURN_FX_MS		300
// the map ships the stream in a few lengths, so it never shows past a wall in front of the barrel
static const struct { int len; const char *fx, *sweep; } toyFlameFx[] = {
	{ 270, "siege_toy/sentryspray_270", "siege_toy/sentrysweep_270" }, { 230, "siege_toy/sentryspray_230", "siege_toy/sentrysweep_230" },
	{ 180, "siege_toy/sentryspray_180", "siege_toy/sentrysweep_180" }, { 140, "siege_toy/sentryspray_140", "siege_toy/sentrysweep_140" },
	{ 100, "siege_toy/sentryspray_100", "siege_toy/sentrysweep_100" }, { 60, "siege_toy/sentryspray_60", "siege_toy/sentrysweep_60" }
};
#define TOY_FLAME_FX_COUNT	((int)(sizeof(toyFlameFx) / sizeof(toyFlameFx[0])))
#define TOY_FLAME_FX_FIRST	(level.toyVersion >= 4 ? 0 : 2)	// v3 ships only the streams up to 180
#define TOY_BURN_FX			"env/fire"
#define TOY_CORPSE_FX_Z		(-16)	// a burning corpse's flames, from its origin
#define TOY_FLAME_LOOP		"sound/siege_toy/sentry_spray.wav"	// a loop cut from boba's flamethrower; no word Newmod's cg_ambientSounds 0 mutes
#define TOY_AIM_SAMPLES		128		// the aim looks 600 ms back: enough up to sv_fps 200

// how far along the line the first shield that is up is, 1 if none. the flame's traces leave out CONTENTS_BODY to go through
// players, and the engine traces every box entity as that, shields too
static float ToyFlameShieldFrac(const vec3_t start, const vec3_t end) {
	int list[MAX_GENTITIES];
	vec3_t mins, maxs;
	float best = 1.0f;
	for (int k = 0; k < 3; k++) {
		mins[k] = start[k] < end[k] ? start[k] : end[k];
		maxs[k] = start[k] < end[k] ? end[k] : start[k];
	}
	int n = trap_EntitiesInBox(mins, maxs, list, MAX_GENTITIES);
	for (int i = 0; i < n; i++) {
		gentity_t *shield = &g_entities[list[i]];
		if (!shield->inuse || shield->touch != ShieldTouch || !(shield->r.contents & CONTENTS_SOLID))
			continue;
		float enter = 0, leave = 1;
		for (int k = 0; k < 3 && enter <= leave; k++) {
			float lo = shield->r.currentOrigin[k] + shield->r.mins[k] - start[k], hi = shield->r.currentOrigin[k] + shield->r.maxs[k] - start[k];
			float d = end[k] - start[k];
			if (fabs(d) < 0.001f) {
				if (lo > 0 || hi < 0)
					leave = -1;
				continue;
			}
			float t1 = d > 0 ? lo / d : hi / d, t2 = d > 0 ? hi / d : lo / d;
			if (t1 > enter)
				enter = t1;
			if (t2 < leave)
				leave = t2;
		}
		if (enter <= leave && enter < best)
			best = enter;
	}
	return best;
}

// the longest stream that stops at the first wall or shield in front of the barrel
static int ToyFlamePick(const vec3_t muzzle, const vec3_t dir, int ignore, float *clear) {
	vec3_t end;
	trace_t tr;
	int i;
	int first = TOY_FLAME_FX_FIRST;
	VectorMA(muzzle, toyFlameFx[first].len, dir, end);
	trap_Trace(&tr, muzzle, NULL, NULL, end, ignore, MASK_SOLID);
	float shield = ToyFlameShieldFrac(muzzle, end);
	*clear = (shield < tr.fraction ? shield : tr.fraction) * toyFlameFx[first].len;
	for (i = first; i < TOY_FLAME_FX_COUNT - 1 && toyFlameFx[i].len > *clear + 24; i++)
		;
	return i;
}

static qboolean ToyFlameSentry(gentity_t *ent) {
	return ent->toyFlame;
}

static qboolean ToyFlameTarget(gentity_t *sentry, gentity_t *t) {
	return t && t->inuse && t->client && t->s.number < MAX_CLIENTS && t->health > 0 && t->client->sess.sessionTeam != TEAM_SPECTATOR &&
		t->client->sess.sessionTeam != sentry->alliedTeam && t->client->ps.pm_type == PM_NORMAL && t->takedamage && !(t->flags & FL_NOTARGET) ? qtrue : qfalse;
}

// could the flame reach t if the barrel pointed at him: what it picks and keeps as its target
static qboolean ToyFlameInReach(gentity_t *sentry, gentity_t *t) {
	vec3_t pivot, org;
	VectorCopy(sentry->r.currentOrigin, pivot);
	pivot[2] += 24;
	VectorCopy(t->client->ps.origin, org);
	org[2] += 8;
	return Distance(pivot, org) <= TOY_FLAME_REACH + 16 ? qtrue : qfalse; // the muzzle is 16 out from the pivot
}

// is a shield between the barrel's pivot and t
static qboolean ToyFlameShielded(gentity_t *sentry, gentity_t *t) {
	vec3_t pivot, org;
	VectorCopy(sentry->r.currentOrigin, pivot);
	pivot[2] += 24;
	VectorCopy(t->client->ps.origin, org);
	org[2] += 8;
	return ToyFlameShieldFrac(pivot, org) < 1.0f ? qtrue : qfalse;
}

// each client's recent positions, for the flame sentry's late aim
static struct {
	int time[TOY_AIM_SAMPLES];
	vec3_t pos[TOY_AIM_SAMPLES];
	int head, count;
	int tele; // EF_TELEPORT_BIT at the last sample
} toyAimHist[MAX_CLIENTS];

void G_ToyAimClear(int clientNum) {
	if (clientNum >= 0 && clientNum < MAX_CLIENTS)
		toyAimHist[clientNum].count = 0;
}

static void ToyAimRecord(void) {
	if (!level.flameSentryClasses)
		return;
	for (int i = 0; i < MAX_CLIENTS; i++) {
		gentity_t *t = &g_entities[i];
		if (!t->inuse || !t->client || t->client->pers.connected != CON_CONNECTED) {
			toyAimHist[i].count = 0;
			continue;
		}
		if ((t->client->ps.eFlags & EF_TELEPORT_BIT) != toyAimHist[i].tele) { // teleported: no motion across the jump
			toyAimHist[i].tele = t->client->ps.eFlags & EF_TELEPORT_BIT;
			toyAimHist[i].count = 0;
		}
		if (toyAimHist[i].count && toyAimHist[i].time[toyAimHist[i].head] >= level.time)
			continue;
		toyAimHist[i].head = (toyAimHist[i].head + 1) % TOY_AIM_SAMPLES;
		toyAimHist[i].time[toyAimHist[i].head] = level.time;
		VectorCopy(t->client->ps.origin, toyAimHist[i].pos[toyAimHist[i].head]);
		if (toyAimHist[i].count < TOY_AIM_SAMPLES)
			toyAimHist[i].count++;
	}
}

// where the sentry aims: its enemy, exactly
static void ToyAimPoint(gentity_t *enemy, vec3_t out) {
	int c = enemy->s.number;
	if (c >= MAX_CLIENTS) {
		VectorCopy(enemy->r.currentOrigin, out);
		return;
	}
	VectorCopy(enemy->client->ps.origin, out); // it tracks him exactly
	out[2] += 8;
}

#define TURRET_RADIUS 800

// the sentry's gates run on its 100 ms think grid, at the think's scheduled time: a deadline that falls between
// two thinks fires on the next one, as at 20 Hz
static int PAS_ThinkTime(gentity_t *ent) {
	return ent->tickDeadline >= level.time - G_FrameMsec() ? ent->tickDeadline : level.time;
}

static int PAS_NextThink(gentity_t *ent) {
	return TICKFIX(Items) ? G_TickRearmThink(ent, FRAMETIME) : level.time + FRAMETIME;
}

//-----------------------------------------------------
static qboolean pas_find_enemies( gentity_t *self )
//-----------------------------------------------------
{
	qboolean	found = qfalse;
	int			count, i;
	float		bestDist = TURRET_RADIUS*TURRET_RADIUS;
	float		enemyDist;
	vec3_t		enemyDir, org, org2, turretShootOrigin;
	gentity_t	*entity_list[MAX_GENTITIES], *target;
	trace_t		tr;

	if ( self->aimDebounceTime > level.time ) // time since we've been shut off
	{
		// We were active and alert, i.e. had an enemy in the last 3 secs
		if ( self->painDebounceTime < level.time )
		{
			G_Sound(self, CHAN_BODY, G_SoundIndex( "sound/chars/turret/ping.wav" ));
			self->painDebounceTime = level.time + 1000;
		}
	}

	VectorCopy(self->s.pos.trBase, org2);
	VectorCopy(org2, turretShootOrigin);
	turretShootOrigin[2] += 24; // duo: try to actually trace from the shooty part instead of the base to see if we have sight of the target

	count = G_RadiusList( org2, TURRET_RADIUS, self, qtrue, entity_list );

	for ( i = 0; i < count; i++ )
	{
		target = entity_list[i];

		if ( !target->client || target->client->ps.pm_type == PM_SPECTATOR || target->client->ps.pm_type == PM_INTERMISSION )
		{
			continue;
		}
		if ( target == self || !target->takedamage || target->health <= 0 || ( target->flags & FL_NOTARGET ))
		{
			continue;
		}
		if ( self->alliedTeam && target->client->sess.sessionTeam == self->alliedTeam )
		{ 
			continue;
		}
		if ( ToyFlameSentry( self ) && ( !ToyFlameTarget( self, target ) || !ToyFlameInReach( self, target ) || ToyFlameShielded( self, target ) ) )
		{
			continue;
		}
		if (self->genericValue3 == target->s.number)
		{
			continue;
		}
		if ( !trap_InPVS( org2, target->r.currentOrigin ))
		{
			continue;
		}

		if (target->client->sess.siegeDuelInProgress || target->client->ps.duelInProgress)
		{
			continue;
		}

		if (target->s.eType == ET_NPC &&
			(target->s.NPC_class == CLASS_VEHICLE || target->s.NPC_class == CLASS_RANCOR || target->s.NPC_class == CLASS_WAMPA))
		{ //don't get mad at vehicles, rancors, or wampas, silly.
			continue;
		}

		if (target->client && target->client->ps.m_iVehicleNum && ((&g_entities[target->client->ps.m_iVehicleNum])->m_pVehicle->m_pVehicleInfo->type == VH_WALKER || (&g_entities[target->client->ps.m_iVehicleNum])->m_pVehicle->m_pVehicleInfo->type == VH_FIGHTER))
		{
			continue; //don't target people who are piloting walkers or fighters
		}

#if 0
		// this might break stuff, just use the hack for now
		if (self->alliedTeam && self->alliedTeam == target->alliedTeam)
			continue;
#else
		if (level.siegeMap == SIEGEMAP_ANSION && g_gametype.integer == GT_SIEGE && target->s.eType == ET_NPC &&
			VALIDSTRING(target->NPC_type) && (!Q_stricmp(target->NPC_type, "Alpha") || !Q_stricmp(target->NPC_type, "Onasi"))) {
			continue;
		}
#endif

		if ( target->client )
		{
			VectorCopy( target->client->ps.origin, org );
			org[2] += target->client->ps.viewheight;
		}
		else
		{
			VectorCopy( target->r.currentOrigin, org );
		}

		trap_Trace( &tr, turretShootOrigin, NULL, NULL, org, self->s.number, ToyFlameSentry( self ) ? CONTENTS_SOLID | CONTENTS_TERRAIN : CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_TERRAIN);

		if ( !tr.allsolid && !tr.startsolid && ( tr.fraction == 1.0 || tr.entityNum == target->s.number ))
		{
			// Only acquire if have a clear shot, Is it in range and closer than our best?
			VectorSubtract( target->r.currentOrigin, self->r.currentOrigin, enemyDir );
			enemyDist = VectorLengthSquared( enemyDir );

			if ( enemyDist < bestDist )// all things equal, keep current
			{
				// under the fix the field holds the quantized due time (the stock arm + 100), so this is the stock test
				if ( TICKFIX(Items) ? self->attackDebounceTime < PAS_ThinkTime(self) : self->attackDebounceTime + 100 < level.time )
				{
					// We haven't fired or acquired an enemy in the last 2 seconds-start-up sound
					G_Sound( self, CHAN_BODY, G_SoundIndex( "sound/chars/turret/startup.wav" ));

					// Wind up turrets for a bit
					if (TICKFIX(Items))
						self->attackDebounceTime = PAS_ThinkTime(self) + Tick_QuantizeTo(900 + random() * 200, FRAMETIME, qtrue);
					else
						self->attackDebounceTime = level.time + 900 + random() * 200;
				}

				G_SetEnemy( self, target );
				bestDist = enemyDist;
				found = qtrue;
			}
		}
	}

	return found;
}

//---------------------------------
void pas_adjust_enemy( gentity_t *ent )
//---------------------------------
{
	trace_t	tr;
	qboolean keep = qtrue;

	if ( ent->enemy->health <= 0 )
	{
		keep = qfalse;
	}
	else
	{
		vec3_t		org, org2;

		VectorCopy(ent->s.pos.trBase, org2);

		if ( ent->enemy->client )
		{
			VectorCopy( ent->enemy->client->ps.origin, org );
			org[2] -= 15;
		}
		else
		{
			VectorCopy( ent->enemy->r.currentOrigin, org );
		}

		if ( ToyFlameSentry( ent ) )
		{ // from the barrel's pivot, through bodies
			org2[2] += 24;
			VectorCopy( ent->enemy->r.currentOrigin, org );
			org[2] += 8;
			trap_Trace( &tr, org2, NULL, NULL, org, ent->s.number, CONTENTS_SOLID | CONTENTS_TERRAIN );
		}
		else
		trap_Trace( &tr, org2, NULL, NULL, org, ent->s.number, CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_TERRAIN);

		if ( tr.allsolid || tr.startsolid || tr.fraction < 0.9f || tr.entityNum == ent->s.number )
		{
			if (tr.entityNum != ent->enemy->s.number)
			{
				// trace failed
				keep = qfalse;
			}
		}
	}

	if ( keep && ToyFlameSentry( ent ) && ( !ToyFlameTarget( ent, ent->enemy ) || !ToyFlameInReach( ent, ent->enemy ) || ToyFlameShielded( ent, ent->enemy ) ) )
	{ // a flame sentry forgets anyone its flame can't reach
		keep = qfalse;
	}

	if ( keep )
	{
	}
	else if ( ent->bounceCount < (TICKFIX(Items) ? PAS_ThinkTime(ent) : level.time) && ent->enemy ) // don't ping pong on and off
	{
		ent->enemy = NULL;
		// shut-down sound
		G_Sound( ent, CHAN_BODY, G_SoundIndex( "sound/chars/turret/shutdown.wav" ));
	
		ent->bounceCount = (TICKFIX(Items) ? PAS_ThinkTime(ent) : level.time) + 500 + random() * 150;

		// make turret play ping sound for 5 seconds
		ent->aimDebounceTime = level.time + 5000;
	}
}

#define TURRET_DEATH_DELAY 2000

void turret_die(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod);

void sentryExpire(gentity_t *self)
{
	turret_die(self, self, self, 1000, MOD_UNKNOWN);	
}

/*
the client turns the sentry's head toward the entity in s.bolt2's position. a flame sentry points it at a helper
kept on the server's own aim, so the head and the stream agree
*/
static void ToyFlameAimHelper(gentity_t *ent) {
	gentity_t *aim = ent->toyFlameAim > 0 ? &g_entities[ent->toyFlameAim] : NULL;
	if (!aim || !aim->inuse || aim->r.ownerNum != ent->s.number) {
		aim = G_Spawn();
		if (!aim) {
			ent->toyFlameAim = 0;
			return;
		}
		aim->classname = "flameSentryAim";
		aim->s.eType = ET_INVISIBLE;
		aim->r.svFlags = SVF_BROADCAST; // the client needs it wherever it sees the sentry from
		aim->r.contents = 0;
		aim->r.ownerNum = ent->s.number;
		ent->toyFlameAim = aim->s.number;
	}
	if (!ent->enemy) {
		ent->s.bolt2 = ENTITYNUM_NONE; // the client's idle sweep
		return;
	}
	vec3_t ang = { ent->random, ent->speed, 0 }, dir, p;
	AngleVectors(ang, dir, NULL, NULL);
	VectorMA(ent->r.currentOrigin, TOY_FLAME_REACH, dir, p); // from the base, where the client measures from
	G_SetOrigin(aim, p);
	trap_LinkEntity(aim);
	ent->s.bolt2 = aim->s.number;
}

static void ToyFlameMuzzle(gentity_t *ent, vec3_t muzzle, vec3_t dir) {
	vec3_t ang = { ent->random, ent->speed, 0 };
	AngleVectors(ang, dir, NULL, NULL);
	VectorCopy(ent->r.currentOrigin, muzzle);
	muzzle[2] += 24;
	VectorMA(muzzle, 16, dir, muzzle);
}

// is t in the flame: in reach, near the barrel's aim, nothing solid and no shield between
static qboolean ToyFlameReaches(gentity_t *ent, gentity_t *t, const vec3_t muzzle, const vec3_t dir, vec3_t hitDir) {
	vec3_t org;
	trace_t tr;
	vec3_t pivot;
	VectorCopy(ent->r.currentOrigin, pivot); // from the pivot the barrel aims from: at point blank the muzzle is beside or past him
	pivot[2] += 24;
	VectorCopy(t->client->ps.origin, org);
	org[2] += 8;
	VectorSubtract(org, pivot, hitDir);
	float dist = VectorNormalize(hitDir);
	if (dist > TOY_FLAME_REACH + 16 || (dist > 32 && DotProduct(hitDir, dir) < TOY_FLAME_CONE)) // right against it, the flame gets him anyway
		return qfalse;
	trap_Trace(&tr, pivot, NULL, NULL, org, ent->s.number, CONTENTS_SOLID | CONTENTS_TERRAIN);
	return tr.fraction == 1.0f && !tr.startsolid && !ToyFlameShielded(ent, t) ? qtrue : qfalse;
}

// damage owed by time, paid in whole points
static void ToyFlameDamage(gentity_t *t, float *owed, float dps, int msec, gentity_t *inflictor, gentity_t *attacker, const vec3_t dir) {
	*owed += dps * msec / 1000.0f;
	int n = (int)*owed;
	if (n < 1)
		return;
	*owed -= n;
	level.toyFlameKill = qtrue; // player_die: the "burned to a crisp" obituary
	G_Damage(t, inflictor, attacker, (float *)dir, t->client->ps.origin, n, DAMAGE_NO_KNOCKBACK | DAMAGE_NO_HIT_LOC, MOD_SENTRY);
	level.toyFlameKill = qfalse;
}

// the flame's hits, on the sentry's 100 ms think in place of its blaster; it turns every frame (G_ToyFlameFrame)
static void ToyFlameThink(gentity_t *ent, int dt) {
	gentity_t *owner = &g_entities[ent->genericValue3];
	vec3_t muzzle, dir, hitDir;
	qboolean firing = qfalse;

	if (ent->enemy && !ToyFlameTarget(ent, ent->enemy)) {
		ent->enemy = NULL;
		ent->s.bolt2 = ENTITYNUM_NONE;
	}
	ToyFlameMuzzle(ent, muzzle, dir);
	// its first enemy ever: the stock sentry's wind-up, set along with the startup sound
	if (ent->enemy && !ent->toyFlameReady)
		ent->toyFlameReady = ent->attackDebounceTime;
	// after that, flame as soon as it believes its enemy is near the aim
	if (ent->enemy && level.time >= ent->toyFlameReady && ToyFlameInReach(ent, ent->enemy) && !ToyFlameShielded(ent, ent->enemy)) {
		vec3_t toEnemy, pivot;
		ToyAimPoint(ent->enemy, toEnemy);
		VectorCopy(ent->r.currentOrigin, pivot);
		pivot[2] += 24;
		VectorSubtract(toEnemy, pivot, toEnemy);
		firing = VectorNormalize(toEnemy) <= 32 || DotProduct(toEnemy, dir) >= TOY_FLAME_CONE ? qtrue : qfalse;
	}
	ent->s.fireflag = 0;
	ent->toyFlameFiring = firing;
	if (!firing) {
		ent->s.loopSound = 0;
		ent->s.loopIsSoundset = qfalse;
		return;
	}
	ent->s.loopSound = G_SoundIndex(TOY_FLAME_LOOP);
	ent->s.loopIsSoundset = qfalse;

	// anyone of offense in the stream burns, not only the one it aims at
	qboolean ownerOk = owner->inuse && owner->client ? qtrue : qfalse;
	for (int i = 0; i < MAX_CLIENTS; i++) {
		gentity_t *t = &g_entities[i];
		if (!ToyFlameTarget(ent, t) || !ToyFlameReaches(ent, t, muzzle, dir, hitDir))
			continue;
		if (!level.toyFlameHitTime[i] || level.time - level.toyFlameHitTime[i] > TOY_FLAME_GAP)
			level.toyBurnFxTime[i] = 0; // a fresh hit shows at once
		level.toyFlameHitTime[i] = level.time;
		level.toyFireChain[i] = 1u << i; // a fire of his own: he may pass it to anyone
		level.toyFlameTeam[i] = t->client->sess.sessionTeam;
		level.toyFlameAttacker[i] = ownerOk ? owner->s.number : ENTITYNUM_WORLD;
		level.toyFlameAttackerEnter[i] = ownerOk ? owner->client->pers.enterTime : 0;
		ToyFlameDamage(t, &level.toyFlameDmg[i], TOY_FLAME_DPS, dt, ent, ownerOk ? owner : ent, hitDir);
	}

	// the stock ammo lasts 40 shots of 300 ms: the flame lasts as long
	ent->genericValue12 += dt;
	while (ent->genericValue12 >= 300 && ent->count > 0) {
		ent->genericValue12 -= 300;
		ent->count--;
	}
	if (ent->count <= 0) {
		G_Sound(ent, CHAN_BODY, G_SoundIndex("sound/chars/turret/shutdown.wav"));
		ent->s.loopSound = 0;
		ent->s.bolt2 = ENTITYNUM_NONE;
		ent->s.fireflag = 2;
		ent->toyFlameFiring = qfalse;
		ent->think = sentryExpire;
		ent->nextthink = level.time + TURRET_DEATH_DELAY;
	}
}

// every frame the barrel points straight at its enemy, or idly sweeps
static void ToyFlameTurn(gentity_t *ent, int dt) {
	float diffYaw, diffPitch = 0;

	ent->speed = AngleNormalize360(ent->speed);
	ent->random = AngleNormalize360(ent->random);
	if (ent->enemy && ent->enemy->inuse && ent->enemy->client) {
		vec3_t org, pivot, desired;
		ToyAimPoint(ent->enemy, org);
		VectorCopy(ent->r.currentOrigin, pivot);
		pivot[2] += 24;
		VectorSubtract(org, pivot, org);
		vectoangles(org, desired);
		diffYaw = AngleSubtract(ent->speed, desired[YAW]);
		diffPitch = AngleSubtract(ent->random, desired[PITCH]);
	} else {
		// the stock idle sweep: this much per 100 ms think, so at the same rate per frame
		diffYaw = sin(level.time * 0.0001f + ent->count) * 2.0f;
		if (fabs(diffYaw) > 0.25f)
			ent->speed -= diffYaw * dt / FRAMETIME;
		return;
	}
	ent->speed -= diffYaw; // straight onto him, no turn rate
	ent->random -= diffPitch;
}

// the stream effect while firing: a held barrel plays the full stream every TOY_FLAME_FX_MS, a turning one a short-lived
// stream every TOY_FLAME_SWEEP_MS, so the flame turns with the head
static void ToyFlameStream(gentity_t *ent) {
	if (!ent->toyFlameFiring)
		return;
	float moved = fabs(AngleSubtract(ent->speed, ent->toyFlameFxAng[YAW]));
	float movedPitch = fabs(AngleSubtract(ent->random, ent->toyFlameFxAng[PITCH]));
	if (movedPitch > moved)
		moved = movedPitch;
	if (level.time < ent->genericValue11 && (moved < TOY_FLAME_FX_DEG || level.time - ent->toyFlameFxTime < TOY_FLAME_SWEEP_MS))
		return;
	qboolean sweep = moved >= TOY_FLAME_SWEEP_DEG ? qtrue : qfalse;
	vec3_t muzzle, dir, ang = { ent->random, ent->speed, 0 };
	float clear;
	ToyFlameMuzzle(ent, muzzle, dir);
	int i = ToyFlamePick(muzzle, dir, ent->s.number, &clear);
	const char *fx = sweep ? toyFlameFx[i].sweep : toyFlameFx[i].fx;
	ent->toyFlameFxTime = level.time;
	ent->genericValue11 = level.time + (sweep ? TOY_FLAME_SWEEP_MS : TOY_FLAME_FX_MS); // after a short one, the next comes as soon
	ent->toyFlameFxAng[YAW] = ent->speed;
	ent->toyFlameFxAng[PITCH] = ent->random;
	G_PlayEffectID(G_EffectIndex(fx), muzzle, ang);
	if (TOY_FLAME_FX_FIRST && i == TOY_FLAME_FX_FIRST && clear >= toyFlameFx[i].len - 1) {
		// v3 ships streams up to 180 only: past an unblocked one, a second carries on from near its end out to the reach
		vec3_t mid;
		float clear2;
		VectorMA(muzzle, toyFlameFx[i].len - 10, dir, mid);
		int j = ToyFlamePick(mid, dir, ent->s.number, &clear2);
		while (j < TOY_FLAME_FX_COUNT - 1 && toyFlameFx[j].len > TOY_FLAME_REACH - toyFlameFx[i].len)
			j++;
		if (clear2 > 36)
			G_PlayEffectID(G_EffectIndex(sweep ? toyFlameFx[j].sweep : toyFlameFx[j].fx), mid, ang);
	}
}

void pas_think( gentity_t *ent );

// every server frame but in a pause: each flame sentry's barrel turns, the helper the client's turret head follows goes with it,
// and the stream shows where the barrel points; its target and hits stay on its 100 ms think
void G_ToyFlameFrame(void) {
	if (!level.flameSentryClasses)
		return;
	int dt = G_FrameMsec();
	for (int i = MAX_CLIENTS; i < level.num_entities; i++) {
		gentity_t *ent = &g_entities[i];
		if (!ent->inuse || !ent->toyFlame || ent->think != pas_think || !ent->damage || !ent->r.contents)
			continue; // freed, expiring, not yet set up or a player stuck in it: as its think
		ToyFlameTurn(ent, dt);
		ToyFlameAimHelper(ent);
		ToyFlameStream(ent);
	}
}

void G_ToyFlamePrecache(void) {
	memset(toyAimHist, 0, sizeof(toyAimHist));
	for (int i = TOY_FLAME_FX_FIRST; i < TOY_FLAME_FX_COUNT; i++) {
		G_EffectIndex(toyFlameFx[i].fx);
		G_EffectIndex(toyFlameFx[i].sweep);
	}
	G_EffectIndex(TOY_BURN_FX);
	G_SoundIndex(TOY_FLAME_LOOP);
}

void G_ToyBurnClear(int clientNum) {
	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
		return;
	level.toyFlameHitTime[clientNum] = level.toyBurnTime[clientNum] = level.toyBurnFxTime[clientNum] = 0;
	level.toyFlameDmg[clientNum] = level.toyBurnDmg[clientNum] = 0;
	level.toyFireChain[clientNum] = 0;
	level.toyBurnHealth[clientNum] = 0;
}

// a fire at org sets unlit players of team touching it on fire, except those it came through (chain)
static void ToyFireSpreadFrom(const vec3_t org, int team, int attacker, int attackerEnter, unsigned int chain) {
	for (int j = 0; j < MAX_CLIENTS; j++) {
		gentity_t *t = &g_entities[j];
		if (level.toyFlameHitTime[j] || (chain & (1u << j)) || !t->inuse || !t->client || t->health <= 0 ||
			t->client->sess.sessionTeam != team || t->client->tempSpectate >= level.time || Distance(t->client->ps.origin, org) > TOY_FIRE_SPREAD)
			continue;
		level.toyFlameHitTime[j] = level.time - TOY_FLAME_GAP; // out of the flame already: the after-burn starts now
		level.toyBurnTime[j] = level.toyBurnFxTime[j] = 0;
		level.toyBurnDmg[j] = level.toyFlameDmg[j] = 0;
		level.toyFlameTeam[j] = team;
		level.toyFlameAttacker[j] = attacker; // the sentry's owner gets the kill
		level.toyFlameAttackerEnter[j] = attackerEnter;
		level.toyFireChain[j] = chain | (1u << j);
	}
}

// a burning player sets unlit teammates touching him on fire, except those his fire came through
static void ToyFireSpread(int i) {
	ToyFireSpreadFrom(g_entities[i].client->ps.origin, level.toyFlameTeam[i], level.toyFlameAttacker[i], level.toyFlameAttackerEnter[i],
		level.toyFireChain[i] | (1u << i));
}

// he died burning: his corpse burns a fresh TOY_BURN_MS
static void ToyCorpseIgnite(int i) {
	level.toyCorpseUntil[i] = level.time + TOY_BURN_MS;
	level.toyCorpseEnt[i] = i;
	level.toyCorpseFxTime[i] = 0;
	level.toyCorpseTeam[i] = level.toyFlameTeam[i];
	level.toyCorpseAttacker[i] = level.toyFlameAttacker[i];
	level.toyCorpseAttackerEnter[i] = level.toyFlameAttackerEnter[i];
	level.toyCorpseChain[i] = level.toyFireChain[i] | (1u << i);
}

// at respawn the fire moves to the body left behind (body NULL: none, so it goes out)
void G_ToyCorpseBody(gentity_t *ent, gentity_t *body) {
	int i = ent - g_entities;
	if (i < 0 || i >= MAX_CLIENTS || !level.toyCorpseUntil[i] || level.toyCorpseEnt[i] != i)
		return;
	if (body)
		level.toyCorpseEnt[i] = body - g_entities;
	else
		level.toyCorpseUntil[i] = 0;
}

// every burning corpse: its flames, and fire for teammates who come close
static void ToyCorpseFrame(void) {
	for (int i = 0; i < MAX_CLIENTS; i++) {
		if (!level.toyCorpseUntil[i])
			continue;
		gentity_t *c = &g_entities[level.toyCorpseEnt[i]];
		vec3_t org;
		if (level.time >= level.toyCorpseUntil[i] || level.intermissiontime || !c->inuse ||
			(level.toyCorpseEnt[i] < MAX_CLIENTS ? !c->client || c->health > 0 || c->client->sess.sessionTeam != level.toyCorpseTeam[i] :
				c->r.contents != CONTENTS_CORPSE || c->r.ownerNum != i)) {
			level.toyCorpseUntil[i] = 0;
			continue;
		}
		VectorCopy(level.toyCorpseEnt[i] < MAX_CLIENTS ? c->client->ps.origin : c->r.currentOrigin, org);
		ToyFireSpreadFrom(org, level.toyCorpseTeam[i], level.toyCorpseAttacker[i], level.toyCorpseAttackerEnter[i], level.toyCorpseChain[i]);
		if (level.time >= level.toyCorpseFxTime[i]) {
			vec3_t ang = { -90, 0, 0 }, p;
			VectorCopy(org, p);
			p[2] += TOY_CORPSE_FX_Z;
			G_PlayEffectID(G_EffectIndex(TOY_BURN_FX), p, ang);
			level.toyCorpseFxTime[i] = level.time + TOY_BURN_FX_MS;
		}
	}
}

// every server frame: the aim's position history, the after-burn once out of the flame, and fire on whoever is burning
void G_ToyBurnFrame(void) {
	if (level.pause.state != PAUSE_NONE) { // nothing burns in a pause: every clock here waits it out
		int d = level.time - level.previousTime;
		for (int i = 0; i < MAX_CLIENTS; i++) {
			if (level.toyFlameHitTime[i]) {
				level.toyFlameHitTime[i] += d;
				if (level.toyBurnTime[i])
					level.toyBurnTime[i] += d;
				if (level.toyBurnFxTime[i])
					level.toyBurnFxTime[i] += d;
			}
			if (level.toyCorpseUntil[i]) {
				level.toyCorpseUntil[i] += d;
				if (level.toyCorpseFxTime[i])
					level.toyCorpseFxTime[i] += d;
			}
			for (int k = 0; k < toyAimHist[i].count; k++)
				toyAimHist[i].time[(toyAimHist[i].head + TOY_AIM_SAMPLES - k) % TOY_AIM_SAMPLES] += d;
		}
		for (int i = MAX_CLIENTS; i < level.num_entities; i++) { // its think's dt (damage, ammo) leaves the pause out
			gentity_t *ent = &g_entities[i];
			if (!ent->inuse || !ent->toyFlame)
				continue;
			if (ent->tickLastThink > 0)
				ent->tickLastThink += d;
			if (ent->toyFlameReady)
				ent->toyFlameReady += d;
		}
		return;
	}
	ToyAimRecord();
	ToyCorpseFrame();
	for (int i = 0; i < MAX_CLIENTS; i++) {
		gentity_t *t = &g_entities[i];
		int hit = level.toyFlameHitTime[i];
		if (!hit)
			continue;
		if (!t->inuse || !t->client || t->health <= 0 || t->client->sess.sessionTeam != level.toyFlameTeam[i] || level.time - hit > TOY_BURN_MS + TOY_FLAME_GAP ||
			level.intermissiontime || (level.toyBurnHealth[i] && t->health > level.toyBurnHealth[i])) { // healed: the fire is out
			if (t->inuse && t->client && t->health <= 0 && !level.intermissiontime && t->client->sess.sessionTeam == level.toyFlameTeam[i] &&
				level.time - hit <= TOY_BURN_MS + TOY_FLAME_GAP)
				ToyCorpseIgnite(i); // died burning
			G_ToyBurnClear(i);
			continue;
		}
		int last = level.toyBurnTime[i] > hit ? level.toyBurnTime[i] : hit + TOY_FLAME_GAP;
		if (level.time > hit + TOY_FLAME_GAP && level.time > last) { // out of the flame: burning
			gentity_t *att = &g_entities[level.toyFlameAttacker[i]];
			if (level.toyFlameAttacker[i] < MAX_CLIENTS && (!att->inuse || !att->client || att->client->pers.enterTime != level.toyFlameAttackerEnter[i]))
				att = &g_entities[ENTITYNUM_WORLD]; // he left or changed teams: nobody's kill
			vec3_t up = { 0, 0, 1 };
			int end = hit + TOY_FLAME_GAP + TOY_BURN_MS;
			int now = level.time < end ? level.time : end;
			ToyFlameDamage(t, &level.toyBurnDmg[i], TOY_BURN_DPS, now - last, att, att, up);
			level.toyBurnTime[i] = now;
			if (!t->inuse || t->health <= 0)
				continue;
		}
		level.toyBurnHealth[i] = t->health;
		ToyFireSpread(i);
		if (level.time >= level.toyBurnFxTime[i]) {
			vec3_t ang = { -90, 0, 0 }, p;
			VectorCopy(t->client->ps.origin, p);
			p[2] += t->client->ps.viewheight - 24;
			G_PlayEffectID(G_EffectIndex(TOY_BURN_FX), p, ang);
			level.toyBurnFxTime[i] = level.time + TOY_BURN_FX_MS;
		}
	}
}

//---------------------------------
void pas_think( gentity_t *ent )
//---------------------------------
{
	qboolean	moved;
	float		diffYaw, diffPitch;
	vec3_t		enemyDir, org;
	vec3_t		desiredAngles;
	int			iEntityList[MAX_GENTITIES];
	int			numListedEntities;
	int			i = 0;
	qboolean	clTrapped = qfalse;
	vec3_t		testMins, testMaxs;
	int			dt = G_TickDt(ent);
	float		yawCap = 10.0f, pitchCap = 4.0f;

	if (TICKFIX(Items) && dt > 0)
	{ // the caps are per 100 ms think
		yawCap *= Tick_Frac(dt) / Tick_Frac(FRAMETIME);
		pitchCap *= Tick_Frac(dt) / Tick_Frac(FRAMETIME);
	}

	testMins[0] = ent->r.currentOrigin[0] + ent->r.mins[0]+4;
	testMins[1] = ent->r.currentOrigin[1] + ent->r.mins[1]+4;
	testMins[2] = ent->r.currentOrigin[2] + ent->r.mins[2]+4;

	testMaxs[0] = ent->r.currentOrigin[0] + ent->r.maxs[0]-4;
	testMaxs[1] = ent->r.currentOrigin[1] + ent->r.maxs[1]-4;
	testMaxs[2] = ent->r.currentOrigin[2] + ent->r.maxs[2]-4;

	numListedEntities = trap_EntitiesInBox( testMins, testMaxs, iEntityList, MAX_GENTITIES );

	while (i < numListedEntities)
	{
		if (iEntityList[i] < MAX_CLIENTS)
		{ //client stuck inside me. go nonsolid.
			int clNum = iEntityList[i];

			numListedEntities = trap_EntitiesInBox( g_entities[clNum].r.absmin, g_entities[clNum].r.absmax, iEntityList, MAX_GENTITIES );

			i = 0;
			while (i < numListedEntities)
			{
				if (iEntityList[i] == ent->s.number)
				{
					clTrapped = qtrue;
					break;
				}
				i++;
			}
			break;
		}

		i++;
	}

	if (clTrapped)
	{
		ent->r.contents = 0;
		ent->s.fireflag = 0;
		ent->nextthink = PAS_NextThink(ent);
		return;
	}
	else
	{
		ent->r.contents = CONTENTS_SOLID;
	}

	if (!g_entities[ent->genericValue3].inuse || !g_entities[ent->genericValue3].client ||
		g_entities[ent->genericValue3].client->sess.sessionTeam != ent->genericValue2)
	{
		ent->think = G_FreeEntity;
		ent->nextthink = level.time;
		return;
	}

	if ( !ent->damage )
	{
		ent->damage = 1;
		ent->nextthink = PAS_NextThink(ent);
		return;
	}

	if (level.siegeMap != SIEGEMAP_NAR && level.siegeMap != SIEGEMAP_TOY && (ent->genericValue8+TURRET_LIFETIME) < (TICKFIX(Items) ? PAS_ThinkTime(ent) : level.time))
	{
		G_Sound( ent, CHAN_BODY, G_SoundIndex( "sound/chars/turret/shutdown.wav" ));
		ent->s.bolt2 = ENTITYNUM_NONE;
		ent->s.fireflag = 2;

		ent->think = sentryExpire;
		ent->nextthink = level.time + TURRET_DEATH_DELAY;
		return;
	}

	ent->nextthink = PAS_NextThink(ent);

	if ( ent->enemy )
	{
		// make sure that the enemy is still valid
		pas_adjust_enemy( ent );
	}

	if (ent->enemy)
	{
		if (!ent->enemy->client || !ent->enemy->inuse)
		{
			ent->enemy = NULL;
		}
		else if (ent->enemy->s.number == ent->s.number)
		{
			ent->enemy = NULL;
		}
		else if (ent->enemy->health < 1 || ent->enemy->client->ps.pm_type == PM_SPECTATOR || ent->enemy->client->ps.pm_type == PM_INTERMISSION)
		{
			ent->enemy = NULL;
		}
	}

	if ( !ent->enemy )
	{
		pas_find_enemies( ent );
	}

	if ( ToyFlameSentry( ent ) )
	{ // it turns every frame (G_ToyFlameFrame); a falling one thinks in a pause, and doesn't burn anyone then
		if ( level.pause.state == PAUSE_NONE )
			ToyFlameThink( ent, dt );
		return;
	}

	if (ent->enemy)
	{
		ent->s.bolt2 = ent->enemy->s.number;
	}
	else
	{
		ent->s.bolt2 = ENTITYNUM_NONE;
	}

	moved = qfalse;
	diffYaw = 0.0f; diffPitch = 0.0f;

	ent->speed = AngleNormalize360( ent->speed );
	ent->random = AngleNormalize360( ent->random );

	if ( ent->enemy )
	{
		// ...then we'll calculate what new aim adjustments we should attempt to make this frame
		// Aim at enemy
		if ( ent->enemy->client )
		{
			VectorCopy( ent->enemy->client->ps.origin, org );
		}
		else
		{
			VectorCopy( ent->enemy->r.currentOrigin, org );
		}

		VectorSubtract( org, ent->r.currentOrigin, enemyDir );
		vectoangles( enemyDir, desiredAngles );

		diffYaw = AngleSubtract( ent->speed, desiredAngles[YAW] );
		diffPitch = AngleSubtract( ent->random, desiredAngles[PITCH] );
	}
	else
	{
		// no enemy, so make us slowly sweep back and forth as if searching for a new one
		diffYaw = sin( level.time * 0.0001f + ent->count ) * 2.0f;
	}

	if ( fabs(diffYaw) > 0.25f )
	{
		moved = qtrue;
		TICKPROBE("sentry_yaw", ent->s.number, fabs(diffYaw) > yawCap ? yawCap : fabs(diffYaw));

		if ( fabs(diffYaw) > yawCap )
		{
			// cap max speed
			ent->speed += (diffYaw > 0.0f) ? -yawCap : yawCap;
		}
		else
		{
			// small enough
			ent->speed -= diffYaw;
		}
	}


	if ( fabs(diffPitch) > 0.25f )
	{
		moved = qtrue;

		if ( fabs(diffPitch) > pitchCap )
		{
			// cap max speed
			ent->random += (diffPitch > 0.0f) ? -pitchCap : pitchCap;
		}
		else
		{
			// small enough
			ent->random -= diffPitch;
		}
	}

	// the bone axes are messed up, so hence some dumbness here

	if ( moved )
	{
	}
	else
	{
		ent->s.loopSound = 0;
		ent->s.loopIsSoundset = qfalse;
	}

	// +200 strict on the 100 ms think grid is a shot every 300 ms
	if ( ent->enemy && (TICKFIX(Items) ? Tick_Due(&ent->attackDebounceTime, PAS_ThinkTime(ent), FRAMETIME, Tick_QuantizeTo(200, FRAMETIME, qtrue)) > 0 : ent->attackDebounceTime < level.time) )
	{
		ent->count--;

		if ( ent->count )
		{
			TICKPROBE("sentry_fire", ent->s.number, 1);
			pas_fire( ent );
			ent->s.fireflag = 1;
			if (!TICKFIX(Items))
				ent->attackDebounceTime = level.time + 200;
		}
		else
		{
			G_Sound( ent, CHAN_BODY, G_SoundIndex( "sound/chars/turret/shutdown.wav" ));
			ent->s.bolt2 = ENTITYNUM_NONE;
			ent->s.fireflag = 2;

			ent->think = sentryExpire;
			ent->nextthink = level.time + TURRET_DEATH_DELAY;
		}
	}
	else
	{
		ent->s.fireflag = 0;
	}
}

//------------------------------------------------------------------------------------------------------------
void turret_die(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod)
//------------------------------------------------------------------------------------------------------------
{
	// Turn off the thinking of the base & use it's targets
	self->think = 0;
	self->use = 0;

	if ( self->target )
	{
		G_UseTargets( self, attacker );
	}

	if (!g_entities[self->genericValue3].inuse || !g_entities[self->genericValue3].client)
	{
		G_FreeEntity(self);
		return;
	}

	// clear my data
	self->die  = 0;
	self->takedamage = qfalse;
	self->health = 0;

	// hack the effect angle so that explode death can orient the effect properly
	VectorSet( self->s.angles, 0, 0, 1 );

	if (self->isExplosiveSentry) {
		G_PlayEffect(EFFECT_EXPLOSION_DETPACK, self->r.currentOrigin, self->s.angles);
		G_RadiusDamage(self->r.currentOrigin, &g_entities[self->genericValue3], 200, 200, self, self, MOD_SPECIAL_SENTRYBOMB);
	}
	else {
		G_PlayEffect(EFFECT_EXPLOSION_PAS, self->r.currentOrigin, self->s.angles);
		G_RadiusDamage(self->r.currentOrigin, &g_entities[self->genericValue3], 30, 256, self, self, MOD_SPECIAL_SENTRYBOMB);
	}

	if (self->genericValue3 >= 0 && self->genericValue3 < MAX_CLIENTS) {
		level.sentriesDeployed[self->genericValue3]--;
		if (level.sentriesDeployed[self->genericValue3] < 0)
			level.sentriesDeployed[self->genericValue3] = 0;
	}

	g_entities[self->genericValue3].client->ps.fd.sentryDeployed = qfalse;

	G_FreeEntity( self );
}

#define TURRET_AMMO_COUNT 40

//---------------------------------
void SP_PAS( gentity_t *base )
//---------------------------------
{
	if ( base->count == 0 )
	{
		// give ammo
		base->count = TURRET_AMMO_COUNT;
	}

	if (level.siegeMap == SIEGEMAP_NAR || level.siegeMap == SIEGEMAP_TOY)
		base->count = 9999999;

	base->s.bolt1 = 1; //This is a sort of hack to indicate that this model needs special turret things done to it
	base->s.bolt2 = ENTITYNUM_NONE; //store our current enemy index

	base->damage = 0; // start animation flag

	VectorSet( base->r.mins, -8, -8, 0 );
	VectorSet( base->r.maxs, 8, 8, 24 );

	G_RunObject(base);

	base->think = pas_think;
	base->nextthink = level.time + FRAMETIME;

	if ( !base->health )
	{
		base->health = SENTRY_HP;
	}

	base->takedamage = qtrue;
	base->die  = turret_die;

	base->physicsObject = qtrue;

	G_Sound( base, CHAN_BODY, G_SoundIndex( "sound/chars/turret/startup.wav" ));
}

//------------------------------------------------------------------------
void ItemUse_Sentry( gentity_t *ent )
//------------------------------------------------------------------------
{
	vec3_t fwd, fwdorg;
	vec3_t yawonly;
	vec3_t mins, maxs;
	gentity_t *sentry;

	if (!ent || !ent->client)
	{
		return;
	}

	if (ent->client->emoted)
		return;

	VectorSet( mins, -8, -8, 0 );
	VectorSet( maxs, 8, 8, 24 );


	yawonly[ROLL] = 0;
	yawonly[PITCH] = 0;
	yawonly[YAW] = ent->client->ps.viewangles[YAW];

	AngleVectors(yawonly, fwd, NULL, NULL);

	fwdorg[0] = ent->client->ps.origin[0] + fwd[0]*64;
	fwdorg[1] = ent->client->ps.origin[1] + fwd[1]*64;
	fwdorg[2] = ent->client->ps.origin[2] + fwd[2]*64;

	sentry = G_Spawn();

	sentry->classname = "sentryGun";
	sentry->s.modelindex = G_ModelIndex("models/items/psgun.glm"); //replace ASAP

	sentry->s.g2radius = 30.0f;
	sentry->s.modelGhoul2 = 1;

	G_SetOrigin(sentry, fwdorg);
	sentry->parent = ent;
	sentry->r.contents = CONTENTS_SOLID;
	sentry->s.solid = 2;
	sentry->clipmask = MASK_SOLID;
	VectorCopy(mins, sentry->r.mins);
	VectorCopy(maxs, sentry->r.maxs);
	sentry->genericValue3 = ent->s.number;
	if (sentry->genericValue3 >= 0 && sentry->genericValue3 < MAX_CLIENTS && g_gametype.integer == GT_SIEGE && g_entities[sentry->genericValue3].client->siegeClass != -1 && (bgSiegeClasses[g_entities[sentry->genericValue3].client->siegeClass].classflags & (1 << CFL_EXPLOSIVESENTRY)))
		sentry->isExplosiveSentry = qtrue;
	else
		sentry->isExplosiveSentry = qfalse;
	sentry->genericValue2 = ent->client->sess.sessionTeam; //so we can remove ourself if our owner changes teams
	sentry->r.absmin[0] = sentry->s.pos.trBase[0] + sentry->r.mins[0];
	sentry->r.absmin[1] = sentry->s.pos.trBase[1] + sentry->r.mins[1];
	sentry->r.absmin[2] = sentry->s.pos.trBase[2] + sentry->r.mins[2];
	sentry->r.absmax[0] = sentry->s.pos.trBase[0] + sentry->r.maxs[0];
	sentry->r.absmax[1] = sentry->s.pos.trBase[1] + sentry->r.maxs[1];
	sentry->r.absmax[2] = sentry->s.pos.trBase[2] + sentry->r.maxs[2];
	sentry->s.eType = ET_GENERAL;
	sentry->s.pos.trType = TR_GRAVITY;
	sentry->s.pos.trTime = level.time;
	sentry->touch = SentryTouch;
	sentry->nextthink = level.time;
	sentry->genericValue4 = ENTITYNUM_NONE; //genericValue4 used as enemy index

	sentry->genericValue5 = 1000;

	sentry->genericValue8 = level.time;

	sentry->alliedTeam = ent->client->sess.sessionTeam;
	sentry->toyFlame = g_gametype.integer == GT_SIEGE && ent - g_entities < MAX_CLIENTS && ent->client->siegeClass != -1 &&
		bgSiegeClasses[ent->client->siegeClass].flameSentry ? qtrue : qfalse;
	if (sentry->toyFlame)
		sentry->health = TOY_FLAME_SENTRY_HP;

	if (ent - g_entities >= 0 && ent - g_entities < MAX_CLIENTS) {
		level.sentriesUsedThisLife[ent - g_entities]++;
		level.sentriesDeployed[ent - g_entities]++;
	}
	ent->client->ps.fd.sentryDeployed = qfalse;

	if (ent - g_entities >= 0 && ent - g_entities < MAX_CLIENTS && g_gametype.integer == GT_SIEGE && ent->client->siegeClass != -1 && bgSiegeClasses[ent->client->siegeClass].maxSentries > 0 && level.sentriesUsedThisLife[ent - g_entities] < bgSiegeClasses[ent->client->siegeClass].maxSentries) {
		ent->client->ps.stats[STAT_HOLDABLE_ITEMS] |= (1 << HI_SENTRY_GUN);
		if (level.siegeMap == SIEGEMAP_TOY)
			G_KeepItem(ent, HI_SENTRY_GUN);
	}

	trap_LinkEntity(sentry);

	sentry->s.owner = ent->s.number;
	sentry->s.shouldtarget = qtrue;
	if (g_gametype.integer >= GT_TEAM)
	{
		sentry->s.teamowner = ent->client->sess.sessionTeam;
	}
	else
	{
		sentry->s.teamowner = 16;
	}

	SP_PAS( sentry );
}

extern gentity_t *NPC_SpawnType( gentity_t *ent, char *npc_type, char *targetname, qboolean isVehicle );
void ItemUse_Seeker(gentity_t *ent)
{
	if (ent && ent->client && ent->client->emoted)
		return;
	if ( g_gametype.integer == GT_SIEGE && d_siegeSeekerNPC.integer )
	{//actualy spawn a remote NPC
		gentity_t *remote = NPC_SpawnType( ent, "remote", NULL, qfalse );
		if ( remote && remote->client )
		{//set it to my team
			remote->s.owner = remote->r.ownerNum = ent->s.number;
			remote->activator = ent;
			if ( ent->client->sess.sessionTeam == TEAM_BLUE )
			{
				remote->client->playerTeam = NPCTEAM_PLAYER;
			}
			else if ( ent->client->sess.sessionTeam == TEAM_RED )
			{
				remote->client->playerTeam = NPCTEAM_ENEMY;
			}
			else
			{
				remote->client->playerTeam = NPCTEAM_NEUTRAL;
			}
		}	
	}
	else
	{
		ent->client->ps.eFlags |= EF_SEEKERDRONE;
		ent->client->ps.droneExistTime = level.time + 30000;
		ent->client->ps.droneFireTime = level.time + (TICKFIX(Items) ? G_TickStrict(1500) : 1500);
	}
}

static void MedPackGive(gentity_t *ent, int amount)
{
	if (!ent || !ent->client)
	{
		return;
	}

	if (ent->health <= 0 ||
		ent->client->ps.stats[STAT_HEALTH] <= 0 ||
		(ent->client->ps.eFlags & EF_DEAD))
	{
		return;
	}

	if (ent->health >= ent->client->ps.stats[STAT_MAX_HEALTH])
	{
		return;
	}

	ent->health += amount;

	if (ent->health > ent->client->ps.stats[STAT_MAX_HEALTH])
	{
		ent->health = ent->client->ps.stats[STAT_MAX_HEALTH];
	}
}

void ItemUse_MedPack_Big(gentity_t *ent)
{
	if (ent && ent->client && ent->client->emoted)
		return;
	MedPackGive(ent, MAX_MEDPACK_BIG_HEAL_AMOUNT);
}

void ItemUse_MedPack(gentity_t *ent)
{
	if (ent && ent->client && ent->client->emoted)
		return;
	MedPackGive(ent, MAX_MEDPACK_HEAL_AMOUNT);
}

#define JETPACK_TOGGLE_TIME			(g_reduceJetpackToggleTime.integer ? 300 : 1000)
void Jetpack_Off(gentity_t *ent)
{ //create effects?
	assert(ent && ent->client);

	if (!ent->client->jetPackOn)
	{ //aready off
		return;
	}

	ent->client->jetPackOn = qfalse;
}

void Jetpack_On(gentity_t *ent)
{ //create effects?
	assert(ent && ent->client);

	if (ent->client->jetPackOn)
	{ //aready on
		return;
	}

	if (ent->client->ps.fd.forceGripBeingGripped >= level.time)
	{ //can't turn on during grip interval
		return;
	}

	if (ent->client->ps.fallingToDeath)
	{ //too late!
		return;
	}

	if (level.zombies && level.siegeMap == SIEGEMAP_CARGO) {
		if (ent->client->ps.origin[0] >= 1846 && ent->client->ps.origin[0] <= 3269 && ent->client->ps.origin[1] >= 1719 && ent->client->ps.origin[1] <= 3422)
			return;
	}

	if (g_gametype.integer == GT_SIEGE && ent->client->siegeClass != -1 &&
		bgSiegeClasses[ent->client->siegeClass].shortBurstJetpack && ent->client->ps.jetpackFuel < 100) {
		return;
	}

	G_Sound(ent, CHAN_AUTO, G_SoundIndex("sound/boba/JETON"));

	ent->client->jetPackOn = qtrue;
}

void ItemUse_Jetpack( gentity_t *ent )
{
	assert(ent && ent->client);

	if (ent->client->jetPackToggleTime >= level.time)
	{
		return;
	}

	if (ent->health <= 0 ||
		ent->client->ps.stats[STAT_HEALTH] <= 0 ||
		(ent->client->ps.eFlags & EF_DEAD) ||
		ent->client->ps.pm_type == PM_DEAD)
	{ //can't use it when dead under any circumstances.
		return;
	}

	if (!ent->client->jetPackOn &&
		ent->client->ps.jetpackFuel < 5)
	{ //too low on fuel to start it up
		return;
	}

	if (ent->client->jetPackOn)
	{
		Jetpack_Off(ent);
	}
	else if (!ent->client->sess.siegeDuelInProgress)
	{
		Jetpack_On(ent);
	}

	ent->client->jetPackToggleTime = level.time + JETPACK_TOGGLE_TIME;
}

#define CLOAK_TOGGLE_TIME			1000
extern void Jedi_Cloak( gentity_t *self );
extern void Jedi_Decloak( gentity_t *self );
void ItemUse_UseCloak( gentity_t *ent )
{
	assert(ent && ent->client);

	if (ent && ent->client && ent->client->emoted)
		return;

	if (ent->client->cloakToggleTime >= level.time)
	{
		return;
	}

	if (ent->health <= 0 ||
		ent->client->ps.stats[STAT_HEALTH] <= 0 ||
		(ent->client->ps.eFlags & EF_DEAD) ||
		ent->client->ps.pm_type == PM_DEAD)
	{ //can't use it when dead under any circumstances.
		return;
	}

	if (!ent->client->ps.powerups[PW_CLOAKED] &&
		ent->client->ps.cloakFuel < 5)
	{ //too low on fuel to start it up
		return;
	}

	if ( ent->client->ps.powerups[PW_CLOAKED] )
	{//decloak
		Jedi_Decloak( ent );
	}
	else
	{//cloak
		Jedi_Cloak( ent );
	}

	ent->client->cloakToggleTime = level.time + CLOAK_TOGGLE_TIME;
}

#define TOSSED_ITEM_STAY_PERIOD			20000
#define TOSSED_ITEM_OWNER_NOTOUCH_DUR	1000

void SpecialItemThink(gentity_t *ent)
{
	float gravity = 3.0f;
	float mass = 0.09f;
	float bounce = 1.1f;

	if (ent->genericValue5 < (TICKFIX(Items) ? ent->tickDeadline : level.time)) // the think's scheduled time, as at 20 Hz
	{
		ent->think = G_FreeEntity;
		ent->nextthink = level.time;
		return;
	}

	G_RunExPhys(ent, gravity, mass, bounce, qfalse, NULL, 0);
	VectorCopy(ent->r.currentOrigin, ent->s.origin);
	ent->nextthink = TICKFIX(Items) ? G_TickRearmThink(ent, TICK_BASE_MSEC) : level.time + 50;
}

void G_SpecialSpawnItem(gentity_t *ent, gitem_t *item)
{
	RegisterItem( item );
	ent->item = item;

	//go away if no one wants me
	ent->genericValue5 = level.time + g_dispenserLifetime.integer * 1000;
	ent->think = SpecialItemThink;
	ent->nextthink = level.time + 50;
	ent->clipmask = MASK_SOLID;

	ent->physicsBounce = 0.50;		// items are bouncy
	VectorSet (ent->r.mins, -8, -8, -0);
	VectorSet (ent->r.maxs, 8, 8, 16);

	ent->s.eType = ET_ITEM;
	ent->s.modelindex = ent->item - bg_itemlist;		// store item number in modelindex

	ent->r.contents = CONTENTS_TRIGGER;
	ent->touch = Touch_Item;

	//can't touch owner for x seconds
	ent->genericValue11 = ent->r.ownerNum;
	ent->genericValue10 = level.time + TOSSED_ITEM_OWNER_NOTOUCH_DUR;

	//so we know to remove when picked up, not respawn
	ent->genericValue9 = 1;

	//kind of a lame value to use, but oh well. This means don't
	//pick up this item clientside with prediction, because we
	//aren't sending over all the data necessary for the player
	//to know if he can.
	ent->s.brokenLimbs = 1;

	//since it uses my server-only physics
	ent->s.eFlags |= EF_CLIENTSMOOTH;
}

#define DISP_HEALTH_ITEM		"item_medpak_instant"
#define DISP_AMMO_ITEM			"ammo_all"

void G_PrecacheDispensers(void)
{
	gitem_t *item;
		
	item = BG_FindItem(DISP_HEALTH_ITEM);
	if (item)
	{
		RegisterItem(item);
	}

	item = BG_FindItem(DISP_AMMO_ITEM);
	if (item)
	{
		RegisterItem(item);
	}
}

void ItemUse_UseDisp(gentity_t *ent, int type)
{
	gitem_t *item = NULL;
	gentity_t *eItem;

	if (!ent->client ||
		ent->client->tossableItemDebounce > level.time)
	{ //can't use it again yet
		return;
	}

	if (ent->client->ps.weaponTime > 0 ||
		ent->client->ps.forceHandExtend != HANDEXTEND_NONE)
	{ //busy doing something else
		return;
	}
	
	ent->client->tossableItemDebounce = level.time + TOSS_DEBOUNCE_TIME;
	
	if (type == HI_HEALTHDISP)
	{
		item = BG_FindItem(DISP_HEALTH_ITEM);
	}
	else
	{
		item = BG_FindItem(DISP_AMMO_ITEM);
	}

	if (item)
	{
		vec3_t fwd, pos;
		gentity_t	*te;

		// duo: added a small sound for dispensing healthpaks/ammo
		G_Sound(ent, CHAN_AUTO, G_SoundIndex("sound/interface/choose_torso.wav"));

		eItem = G_Spawn();
		eItem->r.ownerNum = ent->s.number;
		eItem->classname = item->classname;

		VectorCopy(ent->client->ps.origin, pos);
		pos[2] += ent->client->ps.viewheight;

		G_SetOrigin(eItem, pos);
		VectorCopy(eItem->r.currentOrigin, eItem->s.origin);
		trap_LinkEntity(eItem);

		G_SpecialSpawnItem(eItem, item);

		AngleVectors(ent->client->ps.viewangles, fwd, NULL, NULL);
		VectorScale(fwd, 128.0f, eItem->epVelocity);
		eItem->epVelocity[2] = 16.0f;

		te = G_TempEntity( ent->client->ps.origin, EV_LOCALTIMER );
		te->s.time = level.time;
		te->s.time2 = TOSS_DEBOUNCE_TIME;
		te->s.owner = ent->client->ps.clientNum;
		te->s.saberInFlight = qtrue;
	}
}


//===============================================
//Portable E-Web -rww
//===============================================
//put the e-web away/remove it from the owner
void EWebDisattach(gentity_t *owner, gentity_t *eweb)
{
    owner->client->ewebIndex = 0;
	owner->client->ps.emplacedIndex = 0;
	if (owner->health > 0)
	{
		owner->client->ps.stats[STAT_WEAPONS] = eweb->genericValue11;
	}
	else
	{
		owner->client->ps.stats[STAT_WEAPONS] = 0;
	}
	eweb->think = G_FreeEntity;
	eweb->nextthink = level.time;
}

//precache misc e-web assets
void EWebPrecache(void)
{
	RegisterItem( BG_FindItemForWeapon(WP_TURRET) );
	G_EffectIndex("detpack/explosion.efx");
	G_EffectIndex("turret/muzzle_flash.efx");
}

//e-web death
#define EWEB_DEATH_RADIUS		128
#define EWEB_DEATH_DMG			90

#include "namespace_begin.h"
extern void BG_CycleInven(playerState_t *ps, int direction); //bg_misc.c
#include "namespace_end.h"

void EWebDie(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod)
{
	vec3_t fxDir;

	G_RadiusDamage(self->r.currentOrigin, self, EWEB_DEATH_DMG, EWEB_DEATH_RADIUS, self, self, MOD_SUICIDE);

	VectorSet(fxDir, 1.0f, 0.0f, 0.0f);
	G_PlayEffect(EFFECT_EXPLOSION_DETPACK, self->r.currentOrigin, fxDir);

	if (self->r.ownerNum != ENTITYNUM_NONE)
	{
		gentity_t *owner = &g_entities[self->r.ownerNum];

		if (owner->inuse && owner->client)
		{
			EWebDisattach(owner, self);

			//make sure it resets next time we spawn one in case we someone obtain one before death
			owner->client->ewebHealth = -1;

			//take it away from him, it is gone forever.
			owner->client->ps.stats[STAT_HOLDABLE_ITEMS] &= ~(1<<HI_EWEB);

			if (owner->client->ps.stats[STAT_HOLDABLE_ITEM] > 0 &&
				bg_itemlist[owner->client->ps.stats[STAT_HOLDABLE_ITEM]].giType == IT_HOLDABLE &&
				bg_itemlist[owner->client->ps.stats[STAT_HOLDABLE_ITEM]].giTag == HI_EWEB)
			{ //he has it selected so deselect it and select the first thing available
				owner->client->ps.stats[STAT_HOLDABLE_ITEM] = 0;
				BG_CycleInven(&owner->client->ps, 1);
			}
		} else { //no owner, just free entity
			self->think = G_FreeEntity;
			self->nextthink = level.time;

		}
	}
}

//e-web pain
void EWebPain(gentity_t *self, gentity_t *attacker, int damage)
{
	//update the owner's health status of me
	if (self->r.ownerNum != ENTITYNUM_NONE)
	{
		gentity_t *owner = &g_entities[self->r.ownerNum];

		if (owner->inuse && owner->client)
		{
			owner->client->ewebHealth = self->health;
		}
	}
}

//special routine for tracking angles between client and server
void EWeb_SetBoneAngles(gentity_t *ent, char *bone, vec3_t angles)
{
#ifdef _XBOX
	byte *thebone = &ent->s.boneIndex1;
	byte *firstFree = NULL;
#else
	int *thebone = &ent->s.boneIndex1;
	int *firstFree = NULL;
#endif
	int i = 0;
	int boneIndex = G_BoneIndex(bone);
	int flags, up, right, forward;
	vec3_t *boneVector = &ent->s.boneAngles1;
	vec3_t *freeBoneVec = NULL;

	while (thebone)
	{
		if (!*thebone && !firstFree)
		{ //if the value is 0 then this index is clear, we can use it if we don't find the bone we want already existing.
			firstFree = thebone;
			freeBoneVec = boneVector;
		}
		else if (*thebone)
		{
			if (*thebone == boneIndex)
			{ //this is it
				break;
			}
		}

		switch (i)
		{
		case 0:
			thebone = &ent->s.boneIndex2;
			boneVector = &ent->s.boneAngles2;
			break;
		case 1:
			thebone = &ent->s.boneIndex3;
			boneVector = &ent->s.boneAngles3;
			break;
		case 2:
			thebone = &ent->s.boneIndex4;
			boneVector = &ent->s.boneAngles4;
			break;
		default:
			thebone = NULL;
			boneVector = NULL;
			break;
		}

		i++;
	}

	if (!thebone)
	{ //didn't find it, create it
		if (!firstFree)
		{ //no free bones.. can't do a thing then.
			Com_Printf("WARNING: E-Web has no free bone indexes\n");
			return;
		}

		thebone = firstFree;

		*thebone = boneIndex;
		boneVector = freeBoneVec;
	}

	//If we got here then we have a vector and an index.

	//Copy the angles over the vector in the entitystate, so we can use the corresponding index
	//to set the bone angles on the client.
	VectorCopy(angles, *boneVector);

	//Now set the angles on our server instance if we have one.

	if (!ent->ghoul2)
	{
		return;
	}

	flags = BONE_ANGLES_POSTMULT;
	up = POSITIVE_Y;
	right = NEGATIVE_Z;
	forward = NEGATIVE_X;

	//first 3 bits is forward, second 3 bits is right, third 3 bits is up
	ent->s.boneOrient = ((forward)|(right<<3)|(up<<6));

	trap_G2API_SetBoneAngles( ent->ghoul2,
					0,
					bone,
					angles, 
					flags,
					up,
					right,
					forward,
					NULL,
					100,
					level.time ); 
}

//start an animation on model_root both server side and client side
void EWeb_SetBoneAnim(gentity_t *eweb, int startFrame, int endFrame)
{
	//set info on the entity so it knows to start the anim on the client next snapshot.
	eweb->s.eFlags |= EF_G2ANIMATING;

	if (eweb->s.torsoAnim == startFrame && eweb->s.legsAnim == endFrame)
	{ //already playing this anim, let's flag it to restart
		eweb->s.torsoFlip = !eweb->s.torsoFlip;
	}
	else
	{
		eweb->s.torsoAnim = startFrame;
		eweb->s.legsAnim = endFrame;
	}

	//now set the animation on the server ghoul2 instance.
	assert(eweb->ghoul2);
	trap_G2API_SetBoneAnim(eweb->ghoul2, 0, "model_root", startFrame, endFrame,
		(BONE_ANIM_OVERRIDE_FREEZE|BONE_ANIM_BLEND), 1.0f, level.time, -1, 100);
}

//fire a shot off
#define EWEB_MISSILE_DAMAGE			20
void EWebFire(gentity_t *owner, gentity_t *eweb)
{
	if (owner && owner->client && owner->client->emoted)
		return;
	mdxaBone_t boltMatrix;
	gentity_t *missile;
	vec3_t p, d, bPoint;

	if (eweb->genericValue10 == -1)
	{ //oh no
		assert(!"Bad e-web bolt");
		return;
	}

	//get the muzzle point
	trap_G2API_GetBoltMatrix(eweb->ghoul2, 0, eweb->genericValue10, &boltMatrix, eweb->s.apos.trBase, eweb->r.currentOrigin, level.time, NULL, eweb->modelScale);
	BG_GiveMeVectorFromMatrix(&boltMatrix, ORIGIN, p);
	BG_GiveMeVectorFromMatrix(&boltMatrix, NEGATIVE_Y, d);

	//Start the thing backwards into the bounding box so it can't start inside other solid things
	VectorMA(p, -16.0f, d, bPoint);

	//create the missile
	missile = CreateMissile( bPoint, d, 1200.0f, 10000, owner, qfalse );

	missile->classname = "generic_proj";
	missile->s.weapon = WP_TURRET;

	missile->damage = EWEB_MISSILE_DAMAGE;
	missile->dflags = DAMAGE_DEATH_KNOCKBACK;
	missile->methodOfDeath = MOD_TURBLAST;
	missile->clipmask = (MASK_SHOT|CONTENTS_LIGHTSABER);

	//ignore the e-web entity
	missile->passThroughNum = eweb->s.number+1;

	//times it can bounce before it dies
	missile->bounceCount = 8;

	//play the muzzle flash
	vectoangles(d, d);
	G_PlayEffectID(G_EffectIndex("turret/muzzle_flash.efx"), p, d);
}

//lock the owner into place relative to the cannon pos
void EWebPositionUser(gentity_t *owner, gentity_t *eweb)
{
	mdxaBone_t boltMatrix;
	vec3_t p, d;
	trace_t tr;

	trap_G2API_GetBoltMatrix(eweb->ghoul2, 0, eweb->genericValue9, &boltMatrix, eweb->s.apos.trBase, eweb->r.currentOrigin, level.time, NULL, eweb->modelScale);
	BG_GiveMeVectorFromMatrix(&boltMatrix, ORIGIN, p);
	BG_GiveMeVectorFromMatrix(&boltMatrix, NEGATIVE_X, d);

	VectorMA(p, 32.0f, d, p);
	p[2] = eweb->r.currentOrigin[2];

	p[2] += 4.0f;

	trap_Trace(&tr, owner->client->ps.origin, owner->r.mins, owner->r.maxs, p, owner->s.number, MASK_PLAYERSOLID);

	if (!tr.startsolid && !tr.allsolid && tr.fraction == 1.0f)
	{ //all clear, we can move there
		vec3_t pDown;

		VectorCopy(p, pDown);
		pDown[2] -= 7.0f;
		trap_Trace(&tr, p, owner->r.mins, owner->r.maxs, pDown, owner->s.number, MASK_PLAYERSOLID);

		if (!tr.startsolid && !tr.allsolid)
		{
			VectorSubtract(owner->client->ps.origin, tr.endpos, d);
			if (VectorLength(d) > 1.0f)
			{ //we moved, do some animating
				vec3_t dAng;
				int aFlags = SETANIM_FLAG_HOLD;

				vectoangles(d, dAng);
				dAng[YAW] = AngleSubtract(owner->client->ps.viewangles[YAW], dAng[YAW]);
				if (dAng[YAW] > 0.0f)
				{
					if (owner->client->ps.legsAnim == BOTH_STRAFE_RIGHT1)
					{ //reset to change direction
						aFlags |= SETANIM_FLAG_OVERRIDE;
					}
					G_SetAnim(owner, &owner->client->pers.cmd, SETANIM_LEGS, BOTH_STRAFE_LEFT1, aFlags, 0);
				}
				else
				{
					if (owner->client->ps.legsAnim == BOTH_STRAFE_LEFT1)
					{ //reset to change direction
						aFlags |= SETANIM_FLAG_OVERRIDE;
					}
					G_SetAnim(owner, &owner->client->pers.cmd, SETANIM_LEGS, BOTH_STRAFE_RIGHT1, aFlags, 0);
				}
			}
			else if (owner->client->ps.legsAnim == BOTH_STRAFE_RIGHT1 || owner->client->ps.legsAnim == BOTH_STRAFE_LEFT1)
			{ //don't keep animating in place
				owner->client->ps.legsTimer = 0;
			}

			G_SetOrigin(owner, tr.endpos);
			VectorCopy(tr.endpos, owner->client->ps.origin);
		}
	}
	else
	{ //can't move here.. stop using the thing I guess
		EWebDisattach(owner, eweb);
	}
}

//keep the bone angles updated based on the owner's look dir
void EWebUpdateBoneAngles(gentity_t *owner, gentity_t *eweb)
{
	vec3_t yAng;
	float ideal;
	float incr;
	const float turnCap = 4.0f; //max degrees we can turn per update
	
	VectorClear(yAng);
	ideal = AngleSubtract(owner->client->ps.viewangles[YAW], eweb->s.angles[YAW]);
	incr = AngleSubtract(ideal, eweb->angle);

	if (incr > turnCap)
	{
		incr = turnCap;
	}
	else if (incr < -turnCap)
	{
		incr = -turnCap;
	}

	eweb->angle += incr;

	yAng[0] = eweb->angle;
	EWeb_SetBoneAngles(eweb, "cannon_Yrot", yAng);

	EWebPositionUser(owner, eweb);
	if (!owner->client->ewebIndex)
	{ //was removed during position function
		return;
	}

	VectorClear(yAng);
	if (g_fixEweb.integer)
	{
		yAng[2] = owner->client->ps.viewangles[PITCH];
	}
	else
	{
		yAng[2] = AngleSubtract(owner->client->ps.viewangles[PITCH], eweb->s.angles[PITCH])*0.8f;
	}
	EWeb_SetBoneAngles(eweb, "cannon_Xrot", yAng);
}

//keep it updated
#include "namespace_begin.h"
extern int BG_EmplacedView(vec3_t baseAngles, vec3_t angles, float *newYaw, float constraint); //bg_misc.c
#include "namespace_end.h"

void EWebThink(gentity_t *self)
{
	qboolean killMe = qfalse;
	const float gravity = 3.0f;
	const float mass = 0.09f;
	const float bounce = 1.1f;

	if (self->r.ownerNum == ENTITYNUM_NONE)
	{
		killMe = qtrue;
	}
	else
	{
		gentity_t *owner = &g_entities[self->r.ownerNum];

		if (!owner->inuse || !owner->client || owner->client->pers.connected != CON_CONNECTED ||
			owner->client->ewebIndex != self->s.number || owner->health < 1)
		{
			killMe = qtrue;
		}
		else if (owner->client->ps.emplacedIndex != self->s.number)
		{ //just go back to the inventory then
			EWebDisattach(owner, self);
			return;
		}

		if (!killMe)
		{
			float yaw;

			if (BG_EmplacedView(owner->client->ps.viewangles, self->s.angles, &yaw, self->s.origin2[0]))
			{
				owner->client->ps.viewangles[YAW] = yaw;
			}
			owner->client->ps.weapon = WP_EMPLACED_GUN;
			owner->client->ps.stats[STAT_WEAPONS] = WP_EMPLACED_GUN;
			if (g_fixEweb.integer)
			{
				EWebUpdateBoneAngles(owner, self);
			}
			if (self->genericValue8 < level.time)
			{ //make sure the anim timer is done
				if (!g_fixEweb.integer) //don't double up on updates with above fix
				{
					EWebUpdateBoneAngles(owner, self);
				}
				if (!owner->client->ewebIndex)
				{ //was removed during position function
					return;
				}

				if (owner->client->pers.cmd.buttons & BUTTON_ATTACK)
				{
					if (TICKFIX(Items) ? G_TickDue(&self->genericValue5, G_TickStrict(100)) > 0 : self->genericValue5 < level.time)
					{ //we can fire another shot off
						EWebFire(owner, self);

						//cheap firing anim
						if (!g_fixEweb.integer)
						{
							EWeb_SetBoneAnim(self, 2, 4);
						}
						self->genericValue3 = 1;

						//set fire debounce time
						if (!TICKFIX(Items))
							self->genericValue5 = level.time + 100;
					}
				}
				else if ((TICKFIX(Items) ? self->genericValue5 <= level.time : self->genericValue5 < level.time) && self->genericValue3)
				{ //reset the anim back to non-firing
					if (!g_fixEweb.integer)
					{
						EWeb_SetBoneAnim(self, 0, 1);
					}
					self->genericValue3 = 0;
				}
			}
		}
	}

	if (killMe)
	{ //something happened to the owner, let's explode
		EWebDie(self, self, self, 999, MOD_SUICIDE);
		return;
	}

	//run some physics on it real quick so it falls and stuff properly
	if (TICKFIX(Items))
	{ // one step per 50 ms; the think runs every frame, so genericValue4 (unused by the e-web) carries the step deadline
		int n;
		for (n = G_TickDue(&self->genericValue4, TICK_BASE_MSEC); n > 0; n--)
			G_RunExPhys(self, gravity, mass, bounce, qfalse, NULL, 0);
	}
	else
	{
		G_RunExPhys(self, gravity, mass, bounce, qfalse, NULL, 0);
	}

	self->nextthink = level.time;
}

#define EWEB_HEALTH			200

//spawn and set up an e-web ent
gentity_t *EWeb_Create(gentity_t *spawner)
{
	const char *modelName = "models/map_objects/hoth/eweb_model.glm";
	int failSound = G_SoundIndex("sound/interface/shieldcon_empty");
	gentity_t *ent;
	trace_t tr;
	vec3_t fAng, fwd, pos, downPos, s;
	vec3_t mins, maxs;

	VectorSet(mins, -32, -32, -24);
	VectorSet(maxs, 32, 32, 24);

	VectorSet(fAng, 0, spawner->client->ps.viewangles[1], 0);
	AngleVectors(fAng, fwd, 0, 0);

	VectorCopy(spawner->client->ps.origin, s);
	//allow some fudge
	s[2] += 12.0f;

	VectorMA(s, 48.0f, fwd, pos);

	trap_Trace(&tr, s, mins, maxs, pos, spawner->s.number, MASK_PLAYERSOLID);

	if (tr.allsolid || tr.startsolid || tr.fraction != 1.0f)
	{ //can't spawn here, we are in solid
		G_Sound(spawner, CHAN_AUTO, failSound);
		return NULL;
	}

	ent = G_Spawn();

	ent->clipmask = MASK_PLAYERSOLID;
	ent->r.contents = MASK_PLAYERSOLID;

	ent->classname = "eweb"; //so we can do stuff with it

	ent->physicsObject = qtrue;

	//for the sake of being able to differentiate client-side between this and an emplaced gun
	ent->s.weapon = WP_NONE;

	VectorCopy(pos, downPos);
	downPos[2] -= 18.0f;
	trap_Trace(&tr, pos, mins, maxs, downPos, spawner->s.number, MASK_PLAYERSOLID);

	if (tr.startsolid || tr.allsolid || tr.fraction == 1.0f || tr.entityNum < ENTITYNUM_WORLD)
	{ //didn't hit ground.
		G_FreeEntity(ent);
		G_Sound(spawner, CHAN_AUTO, failSound);
		return NULL;
	}

	VectorCopy(tr.endpos, pos);

	G_SetOrigin(ent, pos);

	VectorCopy(fAng, ent->s.apos.trBase);
	VectorCopy(fAng, ent->r.currentAngles);

	ent->s.owner = spawner->s.number;
	ent->s.teamowner = spawner->client->sess.sessionTeam;

	ent->takedamage = qtrue;

	if (spawner->client->ewebHealth <= 0)
	{ //refresh the owner's e-web health if its last e-web did not exist or was killed
		spawner->client->ewebHealth = EWEB_HEALTH;
	}

	//resume health of last deployment
	ent->maxHealth = EWEB_HEALTH;
	ent->health = spawner->client->ewebHealth;
	G_ScaleNetHealth(ent);

	ent->die = EWebDie;
	ent->pain = EWebPain;

	ent->think = EWebThink;
	ent->nextthink = level.time;

	//set up the g2 model info
	ent->s.modelGhoul2 = 1;
	ent->s.g2radius = 128;
	ent->s.modelindex = G_ModelIndex((char *)modelName);

	trap_G2API_InitGhoul2Model(&ent->ghoul2, modelName, 0, 0, 0, 0, 0);

	if (!ent->ghoul2)
	{ //should not happen, but just to be safe.
		G_FreeEntity(ent);
		return NULL;
	}

	//initialize bone angles
	EWeb_SetBoneAngles(ent, "cannon_Yrot", vec3_origin);
	EWeb_SetBoneAngles(ent, "cannon_Xrot", vec3_origin);

	ent->genericValue10 = trap_G2API_AddBolt(ent->ghoul2, 0, "*cannonflash"); //muzzle bolt
	ent->genericValue9 = trap_G2API_AddBolt(ent->ghoul2, 0, "cannon_Yrot"); //for placing the owner relative to rotation

	//set the constraints for this guy as an emplaced weapon, and his constraint angles
	ent->s.origin2[0] = 360.0f; //360 degrees in either direction

	VectorCopy(fAng, ent->s.angles); //consider "angle 0" for constraint

	//angle of y rot bone
	ent->angle = 0.0f;

	ent->r.ownerNum = spawner->s.number;
	trap_LinkEntity(ent);

	//store off the owner's current weapons, we will be forcing him to use the "emplaced" weapon
	ent->genericValue11 = spawner->client->ps.stats[STAT_WEAPONS];

	//start the "unfolding" anim
	if (!g_fixEweb.integer)
	{
		EWeb_SetBoneAnim(ent, 4, 20);
	}
	//don't allow use until the anim is done playing (rough time estimate)
	ent->genericValue8 = level.time + 500;

	VectorCopy(mins, ent->r.mins);
	VectorCopy(maxs, ent->r.maxs);

	return ent;
}

#define EWEB_USE_DEBOUNCE		1000
//use the e-web
void ItemUse_UseEWeb(gentity_t *ent)
{
	if (ent && ent->client && ent->client->emoted)
		return;
	if (ent->client->ewebTime > level.time)
	{ //can't use again yet
		return;
	}

	if (ent->client->ps.weaponTime > 0 ||
		ent->client->ps.forceHandExtend != HANDEXTEND_NONE)
	{ //busy doing something else
		return;
	}

	if (ent->client->ps.emplacedIndex && !ent->client->ewebIndex)
	{ //using an emplaced gun already that isn't our own e-web
		return;
	}

	if (ent->client->ewebIndex)
	{ //put it away
		EWebDisattach(ent, &g_entities[ent->client->ewebIndex]);
	}
	else
	{ //create it
		gentity_t *eweb = EWeb_Create(ent);

		if (eweb)
		{ //if it's null the thing couldn't spawn (probably no room)
			ent->client->ewebIndex = eweb->s.number;
			ent->client->ps.emplacedIndex = eweb->s.number;
		}
	}

	ent->client->ewebTime = level.time + EWEB_USE_DEBOUNCE;
}
//===============================================
//End E-Web
//===============================================


int Pickup_Powerup( gentity_t *ent, gentity_t *other ) {
	int			quantity;
	int			i;
	gclient_t	*client;

	if ( !other->client->ps.powerups[ent->item->giTag] ) {
		// round timing to seconds to make multiple powerup timers
		// count in sync
		other->client->ps.powerups[ent->item->giTag] = 
			level.time - ( level.time % 1000 );

		// Only add non dropped boons
		if ( ent->item->giTag == PW_FORCE_BOON && !ent->s.modelindex2 ) {
			++other->client->pers.teamState.boonPickups;
		}

		G_LogWeaponPowerup(other->s.number, ent->item->giTag);
	}

	if ( ent->count ) {
		quantity = ent->count;
	} else {
		quantity = ent->item->quantity;
	}

	other->client->ps.powerups[ent->item->giTag] += quantity * 1000;

	if (ent->item->giTag == PW_YSALAMIRI)
	{
		other->client->ps.powerups[PW_FORCE_ENLIGHTENED_LIGHT] = 0;
		other->client->ps.powerups[PW_FORCE_ENLIGHTENED_DARK] = 0;
		other->client->ps.powerups[PW_FORCE_BOON] = 0;
	}

	// give any nearby players a "denied" anti-reward
	for ( i = 0 ; i < level.maxclients ; i++ ) {
		vec3_t		delta;
		float		len;
		vec3_t		forward;
		trace_t		tr;

		client = &level.clients[i];
		if ( client == other->client ) {
			continue;
		}
		if ( client->pers.connected == CON_DISCONNECTED ) {
			continue;
		}
		if ( client->ps.stats[STAT_HEALTH] <= 0 ) {
			continue;
		}

		// if same team in team game, no sound
		// cannot use OnSameTeam as it expects to g_entities, not clients
  		if ( g_gametype.integer >= GT_TEAM && other->client->sess.sessionTeam == client->sess.sessionTeam  ) {
		  continue;
		}

		// if too far away, no sound
		VectorSubtract( ent->s.pos.trBase, client->ps.origin, delta );
		len = VectorNormalize( delta );
		if ( len > 192 ) {
			continue;
		}

		// if not facing, no sound
		AngleVectors( client->ps.viewangles, forward, NULL, NULL );
		if ( DotProduct( delta, forward ) < 0.4 ) {
			continue;
		}

		// if not line of sight, no sound
		trap_Trace( &tr, client->ps.origin, NULL, NULL, ent->s.pos.trBase, ENTITYNUM_NONE, CONTENTS_SOLID );
		if ( tr.fraction != 1.0 ) {
			continue;
		}

		// anti-reward
		client->ps.persistant[PERS_PLAYEREVENTS] ^= PLAYEREVENT_DENIEDREWARD;
	}

	// picking up any of those invalidates the run
	if ( ent->item->giTag >= PW_FORCE_ENLIGHTENED_LIGHT && ent->item->giTag <= PW_YSALAMIRI ) {
		//other->client->runInvalid = qtrue;
	}

	return RESPAWN_POWERUP;
}

//======================================================================

int Pickup_Holdable( gentity_t *ent, gentity_t *other ) {

	other->client->ps.stats[STAT_HOLDABLE_ITEM] = ent->item - bg_itemlist;

	other->client->ps.stats[STAT_HOLDABLE_ITEMS] |= (1 << ent->item->giTag);

	G_LogWeaponItem(other->s.number, ent->item->giTag);

	return adjustRespawnTime(RESPAWN_HOLDABLE, ent->item->giType, ent->item->giTag);
}


//======================================================================

int Get_Max_Ammo( gentity_t* ent, ammo_t ammoIndex )
{
	if ( !ent || !ent->client )
	{
		return 0;
	}

	int max = ammoData[ammoIndex].max;


	if (g_gametype.integer == GT_SIEGE && ent->client->siegeClass != -1)
	{
		if (ammoIndex == AMMO_BLASTER && bgSiegeClasses[ent->client->siegeClass].ammoblaster)
			max = bgSiegeClasses[ent->client->siegeClass].ammoblaster;
		else if (ammoIndex == AMMO_POWERCELL && bgSiegeClasses[ent->client->siegeClass].ammopowercell)
			max = bgSiegeClasses[ent->client->siegeClass].ammopowercell;
		else if (ammoIndex == AMMO_METAL_BOLTS && bgSiegeClasses[ent->client->siegeClass].ammometallicbolts)
			max = bgSiegeClasses[ent->client->siegeClass].ammometallicbolts;
		else if (ammoIndex == AMMO_ROCKETS && bgSiegeClasses[ent->client->siegeClass].ammorockets)
			max = bgSiegeClasses[ent->client->siegeClass].ammorockets;
		else if (ammoIndex == AMMO_THERMAL && bgSiegeClasses[ent->client->siegeClass].ammothermals)
			max = bgSiegeClasses[ent->client->siegeClass].ammothermals;
		else if (ammoIndex == AMMO_TRIPMINE && bgSiegeClasses[ent->client->siegeClass].ammotripmines)
			max = bgSiegeClasses[ent->client->siegeClass].ammotripmines;
		else if (ammoIndex == AMMO_DETPACK && bgSiegeClasses[ent->client->siegeClass].ammodetpacks)
			max = bgSiegeClasses[ent->client->siegeClass].ammodetpacks;
		else if (ammoIndex == AMMO_ROCKETS && (bgSiegeClasses[ent->client->siegeClass].classflags & (1 << CFL_SINGLE_ROCKET)))
			max = 1;
		else if (ammoIndex == AMMO_ROCKETS)
			max = 25;

		vmCvar_t	mapname;
		trap_Cvar_Register(&mapname, "mapname", "", CVAR_SERVERINFO | CVAR_ROM);

		if (bgSiegeClasses[ent->client->siegeClass].classflags & (1 << CFL_EXTRA_AMMO))
		{
			max *= 2; //double ammo
		}
		else if (!Q_stricmp(mapname.string, "siege_cargobarge2") && (ammoIndex == AMMO_DETPACK || ammoIndex == AMMO_THERMAL)) {
			if (ent->client->sess.sessionTeam == TEAM_RED && (!g_redTeam.string || !g_redTeam.string[0] || g_redTeam.string[0] == '0' || !Q_stricmpn(g_redTeam.string, "none", 4)) ||
				ent->client->sess.sessionTeam == TEAM_BLUE && (!g_blueTeam.string || !g_blueTeam.string[0] || g_blueTeam.string[0] == '0' || !Q_stricmpn(g_blueTeam.string, "none", 4)))
				max *= 2;
			//hacky fix to give double ammo for demos on cargo2 without me having to release an update...
		}

	}

	return max;
}


int Add_Ammo( gentity_t *ent, ammo_t ammoIndex, int count )
{
	int max = Get_Max_Ammo( ent, ammoIndex );
	int original = ent->client->ps.ammo[ammoIndex];

	if (count < 0) {
		ent->client->ps.ammo[ammoIndex] += count;
		if (ent->client->ps.ammo[ammoIndex] < 0)
			ent->client->ps.ammo[ammoIndex] = 0;
	}
	else if ( ent->client->ps.ammo[ammoIndex] < max )
	{
		ent->client->ps.ammo[ammoIndex] += count;
		if ( ent->client->ps.ammo[ammoIndex] > max )
		{
			ent->client->ps.ammo[ammoIndex] = max;
		}
	}

	return (ent->client->ps.ammo[ammoIndex] - original);
}

int Add_Max_Ammo( gentity_t *ent, ammo_t ammoIndex )
{
	int amount = Get_Max_Ammo( ent, ammoIndex );
	return Add_Ammo( ent, ammoIndex , amount);
}

int Pickup_Ammo (gentity_t *ent, gentity_t *other)
{
	int		quantity;

	if ( ent->count ) {
		quantity = ent->count;
	} else {
		quantity = ent->item->quantity;
	}

	if (ent->item->giTag == -1)
	{ //an ammo_all, give them a bit of everything
		if (g_gametype.integer == GT_SIEGE)	// complaints that siege tech's not giving enough ammo.  Does anything else use ammo all?
		{
			if (g_healWalkerWithAmmoCans.integer) { // silly base behavior
				if (other && (PlayerIsHiddenPilot(other) ||
					(other->s.eType == ET_NPC && !(other->s.NPC_class == CLASS_VEHICLE && other->m_pVehicle && other->m_pVehicle->m_pVehicleInfo && other->m_pVehicle->m_pVehicleInfo->type == VH_WALKER)))) {
					return 0; // don't allow non-walker NPCs or hidden pilots to pick up ammo canisters
				}
			}
			else { // new behavior
				if (other && (other->s.eType == ET_NPC || other->m_pVehicle || PlayerIsHiddenPilot(other)))
					return 0; // don't allow NPCs/vehicles/hidden pilots to pick up ammo canisters
		}
			int ammoTypesICanHave = other && other->client ? TypesOfAmmoPlayerHasGunsFor(other) : -1;
#if 0
			if (!ammoTypesICanHave)
				return 0; // prevent people without guns from picking up ammo canisters
#endif
			int amountAdded = 0;
			if (ammoTypesICanHave & (1 << AMMO_BLASTER))
				amountAdded += Add_Ammo(other, AMMO_BLASTER, 100);
			if (ammoTypesICanHave & (1 << AMMO_POWERCELL))
				amountAdded += Add_Ammo(other, AMMO_POWERCELL, 100);
			if (ammoTypesICanHave & (1 << AMMO_METAL_BOLTS))
				amountAdded += Add_Ammo(other, AMMO_METAL_BOLTS, 100);
			if (ammoTypesICanHave & (1 << AMMO_ROCKETS))
				amountAdded += Add_Ammo(other, AMMO_ROCKETS, 5);
			if (other && other->client && other->client->ps.stats[STAT_WEAPONS] & (1<<WP_DET_PACK))
				amountAdded += Add_Ammo(other, AMMO_DETPACK, 2);
			if (other && other->client && other->client->ps.stats[STAT_WEAPONS] & (1<<WP_THERMAL))
				amountAdded += Add_Ammo(other, AMMO_THERMAL, 2);
			if (other && other->client && other->client->ps.stats[STAT_WEAPONS] & (1<<WP_TRIP_MINE))
				amountAdded += Add_Ammo(other, AMMO_TRIPMINE, 2);

			if (!amountAdded && other && other->client && Q_stristrclean(other->client->pers.netname, "grab"))
				return 0; // they were already maxed out; don't take the canister
		}
		else
		{
			Add_Ammo(other, AMMO_BLASTER, 50);
			Add_Ammo(other, AMMO_POWERCELL, 50);
			Add_Ammo(other, AMMO_METAL_BOLTS, 50);
			Add_Ammo(other, AMMO_ROCKETS, 2);
		}
	}
	else
	{
		Add_Ammo (other, ent->item->giTag, quantity);
	}

	return adjustRespawnTime(RESPAWN_AMMO, ent->item->giType, ent->item->giTag);
}

//======================================================================


int Pickup_Weapon (gentity_t *ent, gentity_t *other) {
	int		quantity;

	if ( ent->count < 0 ) {
		quantity = 0; // None for you, sir!
	} else {
		if ( ent->count ) {
			quantity = ent->count;
		} else {
			quantity = ent->item->quantity;
		}

		// dropped items and teamplay weapons always have full ammo
		if ( ! (ent->flags & FL_DROPPED_ITEM) && g_gametype.integer != GT_TEAM ) {
			// respawning rules

			// New method:  If the player has less than half the minimum, give them the minimum, else add 1/2 the min.

			// drop the quantity if the already have over the minimum
			if ( other->client->ps.ammo[ ent->item->giTag ] < quantity*0.5 ) {
				quantity = quantity - other->client->ps.ammo[ ent->item->giTag ];
			} else {
				quantity = quantity*0.5;		// only add half the value.
			}

			}
		}

	// add the weapon
	other->client->ps.stats[STAT_WEAPONS] |= ( 1 << ent->item->giTag );

	Add_Ammo( other, weaponData[ent->item->giTag].ammoIndex, quantity );

	G_LogWeaponPickup(other->s.number, ent->item->giTag);
	
	// team deathmatch has slow weapon respawns
	if ( g_gametype.integer == GT_TEAM ) 
	{
		return adjustRespawnTime(RESPAWN_TEAM_WEAPON, ent->item->giType, ent->item->giTag);
	}

	return adjustRespawnTime(g_weaponRespawn.integer, ent->item->giType, ent->item->giTag);
}


//======================================================================

int Pickup_Health (gentity_t *ent, gentity_t *other) {
	int			max;
	int			quantity;

	// small and mega healths will go over the max
	if ( ent->item->quantity != 5 && ent->item->quantity != 100 ) {
		max = other->client->ps.stats[STAT_MAX_HEALTH];
	} else {
		max = other->client->ps.stats[STAT_MAX_HEALTH] * 2;
	}

	if ( ent->count ) {
		quantity = ent->count;
	} else {
		quantity = ent->item->quantity;
	}

	other->health += quantity;

	if (other->health > max ) {
		other->health = max;
	}
	other->client->ps.stats[STAT_HEALTH] = other->health;

	if ( ent->item->quantity == 100 ) {		// mega health respawns slow
		return RESPAWN_MEGAHEALTH;
	}

	return adjustRespawnTime(RESPAWN_HEALTH, ent->item->giType, ent->item->giTag);
}

//======================================================================

int Pickup_Armor( gentity_t *ent, gentity_t *other ) 
{
	int maxArmor;
	if (g_gametype.integer == GT_SIEGE && other->client->siegeClass != -1)
		maxArmor = bgSiegeClasses[other->client->siegeClass].maxarmor;
	else
		maxArmor = other->client->ps.stats[STAT_MAX_HEALTH];

	other->client->ps.stats[STAT_ARMOR] += ent->item->quantity;
	if ( other->client->ps.stats[STAT_ARMOR] > maxArmor * ent->item->giTag ) 
	{
		other->client->ps.stats[STAT_ARMOR] = maxArmor * ent->item->giTag;
	}

	return adjustRespawnTime(RESPAWN_ARMOR, ent->item->giType, ent->item->giTag);
}

//======================================================================

/*
	an item taken before any snapshot had it (a drop landing on somebody, a respawn being camped) was
	never known to the clients, so they could not tell what its pickup event was about. keep sending
	it a little longer than the event lasts; ET_INVISIBLE because some clients draw EF_NODRAW weapons.
*/
static void HoldTakenItem( gentity_t *ent ) {
	ent->s.eType = ET_INVISIBLE;
	ent->s.eFlags |= EF_NODRAW;
	ent->s.event = 0;	// a respawn event nobody has heard yet stays unheard
	ent->r.contents = 0;
	ent->takenHoldTime = level.time + EVENT_VALID_MSEC + 100;
	trap_LinkEntity( ent );
}

// returns qfalse if the entity is gone
qboolean G_EndTakenItemHold( gentity_t *ent ) {
	ent->takenHoldTime = 0;

	if ( ( ent->flags & FL_DROPPED_ITEM ) || ent->genericValue9 ) {
		G_FreeEntity( ent );
		return qfalse;
	}

	ent->s.eType = ET_ITEM;
	ent->r.svFlags |= SVF_NOCLIENT;
	if ( ent->wait == -1 ) {
		trap_UnlinkEntity( ent );
	}
	return qtrue;
}

/*
===============
RespawnItem
===============
*/
void RespawnItem( gentity_t *ent ) {
	// randomly select from teamed entities
	if (ent->team) {
		gentity_t	*master;
		int	count;
		int choice;

		if ( !ent->teammaster ) {
			G_Error( "RespawnItem: bad teammaster");
		}
		master = ent->teammaster;

		for (count = 0, ent = master; ent; ent = ent->teamchain, count++)
			;

		choice = rand() % count;

		for (count = 0, ent = master; count < choice; ent = ent->teamchain, count++)
			;
	}

	ent->r.contents = CONTENTS_TRIGGER;
	if ( ent->takenHoldTime ) {
		ent->takenHoldTime = 0;
		ent->s.eType = ET_ITEM;
	}
	ent->s.eFlags &= ~(EF_NODRAW | EF_ITEMPLACEHOLDER);
	ent->r.svFlags &= ~SVF_NOCLIENT;
	trap_LinkEntity (ent);

	if ( ent->item->giType == IT_POWERUP ) {
		// play powerup spawn sound to all clients
		gentity_t	*te;

		// if the powerup respawn sound should Not be global
		if (ent->speed) {
			te = G_TempEntity( ent->s.pos.trBase, EV_GENERAL_SOUND );
		}
		else {
			te = G_TempEntity( ent->s.pos.trBase, EV_GLOBAL_SOUND );
		}
		te->s.eventParm = G_SoundIndex( "sound/items/respawn1" );
		te->r.svFlags |= SVF_BROADCAST;
	}

	// play the normal respawn sound only to nearby clients
	G_AddEvent( ent, EV_ITEM_RESPAWN, 0 );

	ent->nextthink = 0;
}

qboolean CheckItemCanBePickedUpByNPC( gentity_t *item, gentity_t *pickerupper )
{
	if ( (item->flags&FL_DROPPED_ITEM) 
		&& item->activator != &g_entities[0] 
		&& pickerupper->s.number 
		&& pickerupper->s.weapon == WP_NONE 
		&& pickerupper->enemy 
		&& pickerupper->painDebounceTime < level.time
		&& pickerupper->NPC && pickerupper->NPC->surrenderTime < level.time //not surrendering
		&& !(pickerupper->NPC->scriptFlags&SCF_FORCED_MARCH) //not being forced to march
		/*&& item->item->giTag != INV_SECURITY_KEY*/ )
	{//non-player, in combat, picking up a dropped item that does NOT belong to the player and it *not* a security key
		if ( level.time - item->s.time < 3000 )//was 5000
		{
			return qfalse;
		}
		return qtrue;
	}
	return qfalse;
}

/*
===============
Touch_Item
===============
*/
void Touch_Item (gentity_t *ent, gentity_t *other, trace_t *trace) {
	int			respawn;
	qboolean	predict;

	if (ent->genericValue10 > level.time &&
		other &&
		other->s.number == ent->genericValue11)
	{ //this is the ent that we don't want to be able to touch us for x seconds
		return;
	}

	if (ent->s.eFlags & EF_ITEMPLACEHOLDER)
	{
		return;
	}

	if (ent->s.eFlags & EF_NODRAW)
	{
		return;
	}

	if (ent->item->giType == IT_WEAPON &&
		ent->s.powerups &&
		ent->s.powerups < level.time)
	{
		ent->s.generic1 = 0;
		ent->s.powerups = 0;
	}

	if (!other->client)
		return;
	if (other->health < 1)
		return;		// dead people can't pickup

	if (ent->item->giType == IT_POWERUP &&
		(ent->item->giTag == PW_FORCE_ENLIGHTENED_LIGHT || ent->item->giTag == PW_FORCE_ENLIGHTENED_DARK))
	{
		if (ent->item->giTag == PW_FORCE_ENLIGHTENED_LIGHT)
		{
			if (other->client->ps.fd.forceSide != FORCE_LIGHTSIDE)
			{
				return;
			}
		}
		else
		{
			if (other->client->ps.fd.forceSide != FORCE_DARKSIDE)
			{
				return;
			}
		}
	}

	// the same pickup rules are used for client side and server side
	if ( !BG_CanItemBeGrabbed( g_gametype.integer, &ent->s, &other->client->ps ) ) {
		return;
	}

	
	if ( other->client->NPC_class == CLASS_ATST || 
		other->client->NPC_class == CLASS_GONK || 
		other->client->NPC_class == CLASS_MARK1 || 
		other->client->NPC_class == CLASS_MARK2 || 
		other->client->NPC_class == CLASS_MOUSE || 
		other->client->NPC_class == CLASS_PROBE || 
		other->client->NPC_class == CLASS_PROTOCOL || 
		other->client->NPC_class == CLASS_R2D2 || 
		other->client->NPC_class == CLASS_R5D2 || 
		other->client->NPC_class == CLASS_SEEKER || 
		other->client->NPC_class == CLASS_REMOTE || 
		other->client->NPC_class == CLASS_RANCOR || 
		other->client->NPC_class == CLASS_WAMPA || 
		//other->client->NPC_class == CLASS_JAWA || //FIXME: in some cases it's okay?
		other->client->NPC_class == CLASS_UGNAUGHT || //FIXME: in some cases it's okay?
		other->client->NPC_class == CLASS_SENTRY )
	{//FIXME: some flag would be better
		//droids can't pick up items/weapons!
		return;
	}

	if ( CheckItemCanBePickedUpByNPC( ent, other ) )
	{
		if ( other->NPC && other->NPC->goalEntity && other->NPC->goalEntity->enemy == ent )
		{//they were running to pick me up, they did, so clear goal
			other->NPC->goalEntity = NULL;
			other->NPC->squadState = SQUAD_STAND_AND_SHOOT;
		}
	}
	else if ( !(ent->spawnflags &  ITMSF_ALLOWNPC) )
	{// NPCs cannot pick it up
		if ( other->s.eType == ET_NPC )
		{// Not the player?
			qboolean dontGo = qfalse;
			if (ent->item->giType == IT_AMMO &&
				ent->item->giTag == -1 &&
				other->s.NPC_class == CLASS_VEHICLE &&
				other->m_pVehicle &&
				other->m_pVehicle->m_pVehicleInfo->type == VH_WALKER &&
				g_healWalkerWithAmmoCans.integer)
			{ //yeah, uh, atst gets healed by these things
                if (other->maxHealth &&
					other->health < other->maxHealth)
				{
					other->health += 80;
					if (other->health > other->maxHealth)
					{
						other->health = other->maxHealth;
					}
					G_ScaleNetHealth(other);
					dontGo = qtrue;
				}
			}

			if (!dontGo)
			{
				return;
			}
		}
	}

	predict = other->client->pers.predictItemPickup;

	// call the item-specific pickup function
	switch( ent->item->giType ) {
	case IT_WEAPON:
		respawn = Pickup_Weapon(ent, other);
		predict = qtrue;
		break;
	case IT_AMMO:
		respawn = Pickup_Ammo(ent, other);
		if (ent->item->giTag == AMMO_THERMAL || ent->item->giTag == AMMO_TRIPMINE || ent->item->giTag == AMMO_DETPACK)
		{
			int weapForAmmo = 0;

			if (ent->item->giTag == AMMO_THERMAL)
			{
				weapForAmmo = WP_THERMAL;
			}
			else if (ent->item->giTag == AMMO_TRIPMINE)
			{
				weapForAmmo = WP_TRIP_MINE;
			}
			else
			{
				weapForAmmo = WP_DET_PACK;
			}

			if (other && other->client && other->client->ps.ammo[weaponData[weapForAmmo].ammoIndex] > 0 )
			{
				other->client->ps.stats[STAT_WEAPONS] |= (1 << weapForAmmo);
			}
		}
		predict = qtrue;
		break;
	case IT_ARMOR:
		respawn = Pickup_Armor(ent, other);
		predict = qtrue;
		break;
	case IT_HEALTH:
		respawn = Pickup_Health(ent, other);
		predict = qtrue;
		break;
	case IT_POWERUP:
		respawn = Pickup_Powerup(ent, other);
		predict = qfalse;
		break;
	case IT_TEAM:
		respawn = Pickup_Team(ent, other);
		break;
	case IT_HOLDABLE:
		respawn = Pickup_Holdable(ent, other);
		break;
	default:
		return;
	}

	if ( !respawn ) {
		return;
	}

	G_LogPrintf("Item: %i %s\n", other->s.number, ent->item->classname);

	// play the normal pickup sound
	if (predict) {
		if (other->client)
		{
			BG_AddPredictableEventToPlayerstate( EV_ITEM_PICKUP, ent->s.number, &other->client->ps);
		}
		else
		{
			G_AddPredictableEvent( other, EV_ITEM_PICKUP, ent->s.number );
		}
	} else {
		G_AddEvent( other, EV_ITEM_PICKUP, ent->s.number );
	}

	// powerup pickups are global broadcasts
	if ( /*ent->item->giType == IT_POWERUP ||*/ ent->item->giType == IT_TEAM) {
		// if we want the global sound to play
		if (!ent->speed) {
			gentity_t	*te;

			te = G_TempEntity( ent->s.pos.trBase, EV_GLOBAL_ITEM_PICKUP );
			te->s.eventParm = ent->s.modelindex;
			te->r.svFlags |= SVF_BROADCAST;
		} else {
			gentity_t	*te;

			te = G_TempEntity( ent->s.pos.trBase, EV_GLOBAL_ITEM_PICKUP );
			te->s.eventParm = ent->s.modelindex;
			// only send this temp entity to a single client
			te->r.svFlags |= SVF_SINGLECLIENT;
			te->r.singleClient = other->s.number;
		}
	}

	// fire item targets
	G_UseTargets (ent, other);

	// wait of -1 will not respawn
	if ( ent->wait == -1 ) {
		if ( ent->item->giType != IT_TEAM ) {
			HoldTakenItem( ent );
			return;
		}
		ent->r.svFlags |= SVF_NOCLIENT;
		ent->s.eFlags |= EF_NODRAW;
		ent->r.contents = 0;
		ent->unlinkAfterEvent = qtrue;
		return;
	}

	// non zero wait overrides respawn time
	if ( ent->wait ) {
		respawn = ent->wait;
	}

	// random can be used to vary the respawn time
	if ( ent->random ) {
		respawn += crandom() * ent->random;
		if ( respawn < 1 ) {
			respawn = 1;
		}
	}

	// dropped items will not respawn
	if ( ( ( ent->flags & FL_DROPPED_ITEM ) || ent->genericValue9 ) && ent->item->giType != IT_TEAM ) {
		HoldTakenItem( ent );	// freed when the hold ends
		ent->think = 0;
		ent->nextthink = 0;
		return;
	}
	if ( ent->flags & FL_DROPPED_ITEM ) {
		ent->freeAfterEvent = qtrue;
	}

	// picked up items still stay around, they just don't
	// draw anything.  This allows respawnable items
	// to be placed on movers.
	if (!(ent->flags & FL_DROPPED_ITEM) && (ent->item->giType==IT_WEAPON || ent->item->giType==IT_POWERUP))
	{
		ent->s.eFlags |= EF_ITEMPLACEHOLDER;
		ent->s.eFlags &= ~EF_NODRAW;
	}
	else if ( ent->item->giType != IT_TEAM )
	{
		HoldTakenItem( ent );
	}
	else
	{
		ent->s.eFlags |= EF_NODRAW;
		ent->r.svFlags |= SVF_NOCLIENT;
	}
	ent->r.contents = 0;

	// ZOID
	// A negative respawn times means to never respawn this item (but don't 
	// delete it).  This is used by items that are respawned by third party 
	// events such as ctf flags
	if ( respawn <= 0 ) {
		ent->nextthink = 0;
		ent->think = 0;
	} else {
		ent->nextthink = level.time + respawn * 1000;
		ent->think = RespawnItem;
	}
	trap_LinkEntity( ent );
}


//======================================================================

/*
================
LaunchItem

Spawns an item and tosses it forward
================
*/
gentity_t *LaunchItem( gitem_t *item, vec3_t origin, vec3_t velocity ) {
	gentity_t	*dropped;

	dropped = G_Spawn();

	dropped->s.eType = ET_ITEM;
	dropped->s.modelindex = item - bg_itemlist;	// store item number in modelindex
	if (dropped->s.modelindex < 0)
	{
		dropped->s.modelindex = 0;
	}

	dropped->s.modelindex2 = 1; // This is non-zero is it's a dropped item

	dropped->classname = item->classname;
	dropped->item = item;
	VectorSet (dropped->r.mins, -ITEM_RADIUS, -ITEM_RADIUS, -ITEM_RADIUS);
	VectorSet (dropped->r.maxs, ITEM_RADIUS, ITEM_RADIUS, ITEM_RADIUS);

	dropped->r.contents = CONTENTS_TRIGGER;

	dropped->touch = Touch_Item;

	G_SetOrigin( dropped, origin );
	dropped->s.pos.trType = TR_GRAVITY;
	dropped->s.pos.trTime = level.time;
	VectorCopy( velocity, dropped->s.pos.trDelta );

	dropped->flags |= FL_BOUNCE_HALF;
	if ((g_gametype.integer == GT_CTF || g_gametype.integer == GT_CTY) && item->giType == IT_TEAM) { // Special case for CTF flags
		dropped->think = Team_DroppedFlagThink;
		dropped->nextthink = level.time + 30000;

		Team_CheckDroppedItem( dropped );

		//rww - so bots know
		if (dropped->item->giTag == PW_REDFLAG)	{
			droppedRedFlag = dropped;
		} else if (dropped->item->giTag == PW_BLUEFLAG)	{
			droppedBlueFlag = dropped;
		}

	} else { // auto-remove after 30 seconds
		dropped->think = G_FreeEntity;
		dropped->nextthink = level.time + 30000;
	}

	dropped->flags = FL_DROPPED_ITEM;

	if (item->giType == IT_WEAPON || item->giType == IT_POWERUP)
	{
		dropped->s.eFlags |= EF_DROPPEDWEAPON;
	}

	vectoangles(velocity, dropped->s.angles);
	dropped->s.angles[PITCH] = 0;

	if (item->giTag == WP_TRIP_MINE ||
		item->giTag == WP_DET_PACK)
	{
		dropped->s.angles[PITCH] = -90;
	}

	if (item->giTag != WP_BOWCASTER &&
		item->giTag != WP_DET_PACK &&
		item->giTag != WP_THERMAL)
	{
		dropped->s.angles[ROLL] = -90;
	}

	dropped->physicsObject = qtrue;

	//debug
	trap_LinkEntity (dropped); 

	return dropped;
}

/*
================
Drop_Item

Spawns an item and tosses it forward
================
*/
gentity_t *Drop_Item( gentity_t *ent, gitem_t *item, float angle ) {
	vec3_t	velocity;
	vec3_t	angles;

	VectorCopy( ent->s.apos.trBase, angles );
	angles[YAW] += angle;
	angles[PITCH] = 0;	// always forward

	AngleVectors( angles, velocity, NULL, NULL );
	VectorScale( velocity, 150, velocity );
	velocity[2] += 200 + crandom() * 50;
	
	return LaunchItem( item, ent->s.pos.trBase, velocity );
}


/*
================
Use_Item

Respawn the item
================
*/
void Use_Item( gentity_t *ent, gentity_t *other, gentity_t *activator ) {
	RespawnItem( ent );
}

//======================================================================

/*
================
FinishSpawningItem

Traces down to find where an item should rest, instead of letting them
free fall from their spawn points
================
*/
void FinishSpawningItem( gentity_t *ent ) {
	trace_t		tr;
	vec3_t		dest;

	if (g_gametype.integer != GT_JEDIMASTER)
	{
		if (HasSetSaberOnly())
		{
			if (ent->item->giType == IT_AMMO)
			{
				G_FreeEntity( ent );
				return;
			}

			if (ent->item->giType == IT_HOLDABLE)
			{
				if (ent->item->giTag == HI_SEEKER ||
					ent->item->giTag == HI_SHIELD ||
					ent->item->giTag == HI_SENTRY_GUN)
				{
					G_FreeEntity( ent );
					return;
				}
			}
		}
	}
	else
	{ //no powerups in jedi master
		if (ent->item->giType == IT_POWERUP)
		{
			G_FreeEntity(ent);
			return;
		}
	}

	if (g_gametype.integer == GT_HOLOCRON)
	{
		if (ent->item->giType == IT_POWERUP)
		{
			if (ent->item->giTag == PW_FORCE_ENLIGHTENED_LIGHT ||
				ent->item->giTag == PW_FORCE_ENLIGHTENED_DARK)
			{
				G_FreeEntity(ent);
				return;
			}
		}
	}

	if (g_forcePowerDisable.integer)
	{ //if force powers disabled, don't add force powerups
		if (ent->item->giType == IT_POWERUP)
		{
			if (ent->item->giTag == PW_FORCE_ENLIGHTENED_LIGHT ||
				ent->item->giTag == PW_FORCE_ENLIGHTENED_DARK ||
				ent->item->giTag == PW_FORCE_BOON)
			{
				G_FreeEntity(ent);
				return;
			}
		}
	}

	if (g_gametype.integer == GT_DUEL || g_gametype.integer == GT_POWERDUEL)
	{
		if ( ent->item->giType == IT_ARMOR ||
			ent->item->giType == IT_HEALTH ||
			(ent->item->giType == IT_HOLDABLE && (ent->item->giTag == HI_MEDPAC || ent->item->giTag == HI_MEDPAC_BIG)) )
		{
			G_FreeEntity(ent);
			return;
		}
	}

	if (g_gametype.integer != GT_CTF &&
		g_gametype.integer != GT_CTY &&
		ent->item->giType == IT_TEAM)
	{
		int killMe = 0;

		switch (ent->item->giTag)
		{
		case PW_REDFLAG:
			killMe = 1;
			break;
		case PW_BLUEFLAG:
			killMe = 1;
			break;
		case PW_NEUTRALFLAG:
			killMe = 1;
			break;
		default:
			break;
		}

		if (killMe)
		{
			G_FreeEntity( ent );
			return;
		}
	}

	VectorSet (ent->r.mins, -8, -8, -0);
	VectorSet (ent->r.maxs, 8, 8, 16);

	ent->s.eType = ET_ITEM;
	ent->s.modelindex = ent->item - bg_itemlist;		// store item number in modelindex
	ent->s.modelindex2 = 0; // zero indicates this isn't a dropped item

	ent->r.contents = CONTENTS_TRIGGER;
	ent->touch = Touch_Item;
	// useing an item causes it to respawn
	ent->use = Use_Item;

	// create a Ghoul2 model if the world model is a glm
	if ( ent->spawnflags & ITMSF_SUSPEND ) {
		// suspended
		G_SetOrigin( ent, ent->s.origin );
	} else {
		// drop to floor

		//if it is directly even with the floor it will return startsolid, so raise up by 0.1
		//and temporarily subtract 0.1 from the z maxs so that going up doesn't push into the ceiling
		ent->s.origin[2] += 0.1;
		ent->r.maxs[2] -= 0.1;

		VectorSet( dest, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] - 4096 );
		trap_Trace( &tr, ent->s.origin, ent->r.mins, ent->r.maxs, dest, ent->s.number, MASK_SOLID );
		if ( tr.startsolid ) {
			G_Printf ("FinishSpawningItem: %s startsolid at %s\n", ent->classname, vtos(ent->s.origin));
			G_FreeEntity( ent );
			return;
		}

		//add the 0.1 back after the trace
		ent->r.maxs[2] += 0.1;

		// allow to ride movers
		ent->s.groundEntityNum = tr.entityNum;

		G_SetOrigin( ent, tr.endpos );
	}

	// team slaves and targeted items aren't present at start
	if ( ( ent->flags & FL_TEAMSLAVE ) || ent->targetname ) {
		ent->s.eFlags |= EF_NODRAW;
		ent->r.contents = 0;
		return;
	}

	trap_LinkEntity (ent);
}


qboolean	itemRegistered[MAX_ITEMS];

/*
==================
G_CheckTeamItems
==================
*/
void G_CheckTeamItems( void ) {

	// Set up team stuff
	Team_InitGame();

	if( g_gametype.integer == GT_CTF || g_gametype.integer == GT_CTY ) {
		gitem_t	*item;

		// check for the two flags
		item = BG_FindItem( "team_CTF_redflag" );
		if ( !item || !itemRegistered[ item - bg_itemlist ] ) {
			G_Printf( S_COLOR_YELLOW "WARNING: No team_CTF_redflag in map" );
		}
		item = BG_FindItem( "team_CTF_blueflag" );
		if ( !item || !itemRegistered[ item - bg_itemlist ] ) {
			G_Printf( S_COLOR_YELLOW "WARNING: No team_CTF_blueflag in map" );
		}
	}
}

/*
==============
ClearRegisteredItems
==============
*/
void ClearRegisteredItems( void ) {
	memset( itemRegistered, 0, sizeof( itemRegistered ) );

	// players always start with the base weapon
	RegisterItem( BG_FindItemForWeapon( WP_BRYAR_PISTOL ) );
	RegisterItem( BG_FindItemForWeapon( WP_STUN_BATON ) );
	RegisterItem( BG_FindItemForWeapon( WP_MELEE ) );
	RegisterItem( BG_FindItemForWeapon( WP_SABER ) );

	if (g_gametype.integer == GT_SIEGE)
	{ //kind of cheesy, maybe check if siege class with disp's is gonna be on this map too
		G_PrecacheDispensers();
	}
}

/*
===============
RegisterItem

The item will be added to the precache list
===============
*/
void RegisterItem( gitem_t *item ) {
	if ( !item ) {
		G_Error( "RegisterItem: NULL" );
	}
	itemRegistered[ item - bg_itemlist ] = qtrue;
}


/*
===============
SaveRegisteredItems

Write the needed items to a config string
so the client will know which ones to precache
===============
*/
void SaveRegisteredItems( void ) {
	char	string[MAX_ITEMS+1];
	int		i;
	int		count;

	count = 0;
	for ( i = 0 ; i < bg_numItems ; i++ ) {
		if ( itemRegistered[i] ) {
			count++;
			string[i] = '1';
		} else {
			string[i] = '0';
		}
	}
	string[ bg_numItems ] = 0;

	trap_SetConfigstring(CS_ITEMS, string);
}

/*
============
G_ItemDisabled
============
*/
int G_ItemDisabled( gitem_t *item ) {

	char name[128];

	Com_sprintf(name, sizeof(name), "disable_%s", item->classname);
	return trap_Cvar_VariableIntegerValue( name );
}

/*
============
G_SpawnItem

Sets the clipping size and plants the object on the floor.

Items can't be immediately dropped to floor, because they might
be on an entity that hasn't spawned yet.
============
*/
void G_SpawnItem (gentity_t *ent, gitem_t *item) {
	int wDisable = 0;

	G_SpawnFloat( "random", "0", &ent->random );
	G_SpawnFloat( "wait", "0", &ent->wait );

	if (g_gametype.integer == GT_DUEL || g_gametype.integer == GT_POWERDUEL)
	{
		wDisable = g_duelWeaponDisable.integer;
	}
	else
	{
		wDisable = g_weaponDisable.integer;
	}

	if (item->giType == IT_WEAPON &&
		wDisable &&
		(wDisable & (1 << item->giTag)))
	{
		if (g_gametype.integer != GT_JEDIMASTER)
		{
			G_FreeEntity( ent );
			return;
		}
	}

	RegisterItem( item );
	if ( G_ItemDisabled(item) )
		return;

	ent->item = item;
	// some movers spawn on the second frame, so delay item
	// spawns until the third frame so they can ride trains
	ent->nextthink = level.time + FRAMETIME * 2;
	ent->think = FinishSpawningItem;

	ent->physicsBounce = 0.50;		// items are bouncy

	if ( item->giType == IT_POWERUP ) {
		G_SoundIndex( "sound/items/respawn1" );
		G_SpawnFloat( "noglobalsound", "0", &ent->speed);
	}
}


/*
================
G_BounceItem

================
*/
void G_BounceItem(gentity_t *ent, trace_t *trace) {
    vec3_t	velocity;
    float	dot;
    int		hitTime;

    // reflect the velocity on the trace plane
    hitTime = level.previousTime + (level.time - level.previousTime) * trace->fraction;
    if (TICKFIX(Weapons) && hitTime < ent->s.pos.trTime)
        hitTime = level.time; // a trace that starts solid gives the frame start, which can precede a trajectory restarted this frame
    BG_EvaluateTrajectoryDelta(&ent->s.pos, hitTime, velocity);
    dot = DotProduct(velocity, trace->plane.normal);
    VectorMA(velocity, -2 * dot, trace->plane.normal, ent->s.pos.trDelta);

    // cut the velocity to keep from bouncing forever
    VectorScale(ent->s.pos.trDelta, ent->physicsBounce, ent->s.pos.trDelta);

    if ((ent->s.weapon == WP_DET_PACK && ent->s.eType == ET_GENERAL && ent->physicsObject))
    { //detpacks only
        if (ent->touch)
        {
            ent->touch(ent, &g_entities[trace->entityNum], trace);
        }
		return;
    }

	// check for stop
    if (trace->plane.normal[2] > 0 && ent->s.pos.trDelta[2] < 40) {
        trace->endpos[2] += 1.0;	// make sure it is off ground
        SnapVector(trace->endpos);
        G_SetOrigin(ent, trace->endpos);
        ent->s.groundEntityNum = trace->entityNum;

        // check if flag is falling to death, to avoid overboarding
        if ( ent->item &&
             ent->item->giType == IT_TEAM &&
             !g_flags_overboarding.integer )
        {
                vec3_t		origin;
                trace_t		tr;    
                BG_EvaluateTrajectory(&ent->s.pos, level.time, origin);
                trap_Trace(&tr, ent->r.currentOrigin, ent->r.mins, ent->r.maxs, origin,
                    ent->r.ownerNum, CONTENTS_TRIGGER);

                if ( (tr.startsolid || tr.fraction != 1) && 
                     g_entities[tr.entityNum].damage == -1 )
                {
                    ent->nextthink = level.time;
                }    
        }
		return;
	}

	VectorAdd( ent->r.currentOrigin, trace->plane.normal, ent->r.currentOrigin);
	VectorCopy( ent->r.currentOrigin, ent->s.pos.trBase );
	ent->s.pos.trTime = TICKFIX(Weapons) ? hitTime : level.time; // the hit time keeps the rest of the frame's travel

	if (ent->s.eType == ET_HOLOCRON ||
		(ent->s.shouldtarget && ent->s.eType == ET_GENERAL && ent->physicsObject))
	{ //holocrons and sentry guns
		if (ent->touch)
		{
			ent->touch(ent, &g_entities[trace->entityNum], trace);
		}
	}
}


/*
================
G_RunItem

================
*/
void G_RunItem( gentity_t *ent ) {
	vec3_t		origin;
	trace_t		tr;
	int			contents;
	int			mask;

	// if groundentity has been set to -1, it may have been pushed off an edge
	if ( ent->s.groundEntityNum == -1 ) {
		if ( ent->s.pos.trType != TR_GRAVITY ) {
			ent->s.pos.trType = TR_GRAVITY;
			ent->s.pos.trTime = level.time;
		}
	}

	if ( ent->s.pos.trType == TR_STATIONARY ) {
		// check think function
		G_RunThink( ent );
		return;
	}

	// get current position
	BG_EvaluateTrajectory( &ent->s.pos, level.time, origin );

	// trace a line from the previous position to the current position
	if ( ent->clipmask ) {
		mask = ent->clipmask;
	} else {
		mask = MASK_PLAYERSOLID & ~CONTENTS_BODY;
	}
	trap_Trace( &tr, ent->r.currentOrigin, ent->r.mins, ent->r.maxs, origin, 
		ent->r.ownerNum, mask );

	VectorCopy( tr.endpos, ent->r.currentOrigin );

	if ( tr.startsolid ) {
		tr.fraction = 0;
	}

	trap_LinkEntity( ent );	// FIXME: avoid this for stationary?

	// check think function
	G_RunThink( ent );

	if ( tr.fraction == 1 ) {
		return;
	}

	// if it is in a nodrop volume, remove it
	contents = trap_PointContents(ent->r.currentOrigin, -1);
	if (contents & CONTENTS_NODROP) {
		if (ent->item && ent->item->giType == IT_TEAM) {
			if (!g_flags_overboarding.integer) {
				Team_FreeEntity(ent);
			}
		}
		else {
			if (ent->die)
			{
				ent->die(ent, ent, ent, 100, MOD_UNKNOWN);
			}
			else
			{
				G_FreeEntity(ent);
			}
		}
		return;
	}

	G_BounceItem(ent, &tr);
}

