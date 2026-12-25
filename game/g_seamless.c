#include "g_local.h"

// a map change that feels like a teleport: players go on with the move they were in, without the spawn beam.
// g_seamlessMapChange 2 also keeps their health, weapons, force and so on

extern vmCvar_t	g_seamlessMapChange;

#ifndef ARRAY_LEN
#define ARRAY_LEN( x )	( (int)( sizeof( x ) / sizeof( *( x ) ) ) )
#endif

#define SEAMLESS_FILE		"seamless.dat"
#define SEAMLESS_MAX_FALL	-200	// slow enough that landing at the spawn point doesn't hurt
#define GROUND_SEARCH		8192	// how far down to look for the ground
#define MIN_FLOOR_NORMAL	0.7f	// MIN_WALK_NORMAL of the movement code
#define SAFE_HEIGHT			64		// above the floor, for a class that can't force jump
#define FLOOR_SEARCH		512		// the same, below a spawn point

// times are the milliseconds left
typedef struct {
	qboolean	valid;			// was playing: the fields below are set
	int			health, armor;
	int			ammo[MAX_WEAPONS];
	int			weapons;
	int			holdable, holdables;
	int			jetpackFuel, cloakFuel;
	int			powerups[MAX_POWERUPS];		// PERMANENT = no end
	int			forcePower, forceSelected;
	int			forceActive[NUM_FORCE_POWERS];
	int			forceDebounce[NUM_FORCE_POWERS];
	int			forceRegen, rageRecovery;
	int			mindtricked[4];
	qboolean	drone;			// a seeker for this long, with its next shot in
	int			droneLeft, droneFire;
} seamlessStats_t;

typedef struct {
	qboolean	valid;			// was connected when the map changed: no beam
	qboolean	playing;		// alive in the game: everything up to the weapon is set
	qboolean	moveDropped;	// spawns, but without the beam
	qboolean	pose;			// and in a move that can go on: the animations too
	team_t		team;
	qboolean	moving;			// has a velocity of his own
	vec3_t		velocity;
	vec3_t		viewangles;
	qboolean	inAir;			// this far above the ground
	float		height;
	qboolean	jumped;			// started this far below him
	float		jumpHeight;
	qboolean	levitating, inAirAnim;
	int			airTime;
	int			pmFlags;
	int			bobCycle;
	int			legsAnim, legsTimer;
	int			torsoAnim, torsoTimer;
	qboolean	legsFlip, torsoFlip;
	int			weapon, weaponstate, weaponTime;
	int			firing;			// EF_ flags: a held button is not pressed again
	int			charged, nextCharge;	// a charge since, and until it takes more ammo
	int			saberMove, saberHolstered, saberStance;
	int			zoomMode;		// scope or binoculars
	qboolean	zoomLocked;
	int			zoomHeld;
	float		zoomFov;
	qboolean	upperBody;		// weapon state, saber move and torso can be carried
	qboolean	bubbleKnown;	// was in the game, with this much spawn protection left
	int			bubble;
	qboolean	dead;
	int			deadHealth, deadYaw, respawnIn;
	qboolean	disintegrated;	// left no body
	int			follow;			// client number this spectator was watching, or -1
	qboolean	multiSpec;		// or two of them
	int			halfTarget[2];
	qboolean	halfAuto[2];
	seamlessStats_t stats;
} seamlessClient_t;

typedef struct {
	int					gametype;
	seamlessClient_t	clients[MAX_CLIENTS];
} seamlessFile_t;

#define PERMANENT			-1
#define FOLLOW_WAIT			60000	// how long a spectator waits for the player he was watching

qboolean BG_InKnockDown( int anim );	// bg_pmove.c

void WP_ResumeForcePower( gentity_t *self, int forcePower, int timeLeft );	// w_force.c
void WP_ResumeRageRecovery( gentity_t *self, int timeLeft );
extern qboolean gSiegeRoundBegun;
void body_die( gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int meansOfDeath );	// g_combat.c

static seamlessFile_t	seamless;
static qboolean			cameAlong[MAX_CLIENTS];	// was here before the map change
#define seamlessClients	seamless.clients

// the rest belong to a moment, a flag or something in the old map
static const int carriedPowerups[] = {
	PW_QUAD, PW_BATTLESUIT, PW_SPEEDBURST, PW_FORCE_ENLIGHTENED_LIGHT, PW_FORCE_ENLIGHTENED_DARK, PW_FORCE_BOON, PW_YSALAMIRI
};
static const int carriedPowers[] = { FP_SPEED, FP_TELEPATHY, FP_RAGE, FP_PROTECT, FP_ABSORB, FP_SEE };

static int TimeLeft( int time ) {
	return time > level.time ? time - level.time : 0;
}

static void SaveStats( const playerState_t *ps, seamlessStats_t *s ) {
	int i;

	if ( ( ps->stats[STAT_WEAPONS] & ~( 1 << WP_NONE ) ) == ( ( 1 << WP_DISRUPTOR ) | ( 1 << WP_MELEE ) ) ) {
		return;		// instagib: only for the map or the mode that gave it
	}

	s->valid = qtrue;
	s->health = ps->stats[STAT_HEALTH];
	s->armor = ps->stats[STAT_ARMOR];
	memcpy( s->ammo, ps->ammo, sizeof( s->ammo ) );
	s->weapons = ps->stats[STAT_WEAPONS] & ~( 1 << WP_EMPLACED_GUN );	// stays behind
	s->holdable = ps->stats[STAT_HOLDABLE_ITEM];
	s->holdables = ps->stats[STAT_HOLDABLE_ITEMS];
	s->jetpackFuel = ps->jetpackFuel;
	s->cloakFuel = ps->cloakFuel;

	for ( i = 0; i < ARRAY_LEN( carriedPowerups ); i++ ) {
		const int pw = carriedPowerups[i];
		s->powerups[pw] = ps->powerups[pw] == Q3_INFINITE ? PERMANENT : TimeLeft( ps->powerups[pw] );
	}

	s->forcePower = ps->fd.forcePower;
	s->forceSelected = ps->fd.forcePowerSelected;
	for ( i = 0; i < ARRAY_LEN( carriedPowers ); i++ ) {
		if ( ps->fd.forcePowersActive & ( 1 << carriedPowers[i] ) ) {
			s->forceActive[carriedPowers[i]] = TimeLeft( ps->fd.forcePowerDuration[carriedPowers[i]] );
		}
	}
	for ( i = 0; i < NUM_FORCE_POWERS; i++ ) {
		s->forceDebounce[i] = TimeLeft( ps->fd.forcePowerDebounce[i] );
	}
	s->forceRegen = TimeLeft( ps->fd.forcePowerRegenDebounceTime );
	s->rageRecovery = TimeLeft( ps->fd.forceRageRecoveryTime );
	s->mindtricked[0] = ps->fd.forceMindtrickTargetIndex;
	s->mindtricked[1] = ps->fd.forceMindtrickTargetIndex2;
	s->mindtricked[2] = ps->fd.forceMindtrickTargetIndex3;
	s->mindtricked[3] = ps->fd.forceMindtrickTargetIndex4;

	if ( ps->eFlags & EF_SEEKERDRONE ) {
		s->drone = qtrue;
		s->droneLeft = TimeLeft( (int)ps->droneExistTime );
		s->droneFire = TimeLeft( (int)ps->droneFireTime );
	}
}

// somebody or something else decides where he goes
static qboolean Held( const playerState_t *ps ) {
	return (qboolean)( ps->m_iVehicleNum || ps->emplacedIndex || ps->heldByClient || ps->saberLockTime > level.time ||
		ps->fd.forceGripBeingGripped > level.time || ( ps->pm_flags & PMF_STUCK_TO_WALL ) );
}

// moves that hang on something of the old map or on another player
static qboolean TiedToOldMap( const playerState_t *ps ) {
	const int anims[2] = { ps->legsAnim, ps->torsoAnim };
	int i;

	if ( Held( ps ) || ps->hackingTime > level.time ) {
		return qtrue;
	}

	switch ( ps->forceHandExtend ) {
	case HANDEXTEND_NONE:
	case HANDEXTEND_FORCEPUSH:		// these only take the arms
	case HANDEXTEND_FORCEPULL:
	case HANDEXTEND_FORCE_HOLD:
	case HANDEXTEND_SABERPULL:
	case HANDEXTEND_WEAPONREADY:
	case HANDEXTEND_DUELCHALLENGE:
	case HANDEXTEND_TAUNT:
	case HANDEXTEND_JEDITAUNT:
		break;
	default:
		return qtrue;
	}

	for ( i = 0; i < 2; i++ ) {
		if ( BG_InKnockDown( anims[i] ) || BG_InGrappleMove( anims[i] ) || BG_InReboundHold( anims[i] ) || BG_InDeathAnim( anims[i] ) ) {
			return qtrue;
		}
		switch ( anims[i] ) {
		case BOTH_WALL_RUN_RIGHT:
		case BOTH_WALL_RUN_LEFT:
		case BOTH_FORCEWALLRUNFLIP_START:
			return qtrue;
		}
	}

	return qfalse;
}

// whether something between a player and the ground below him kills
static qboolean PitBelow( const vec3_t from, const vec3_t ground, const vec3_t mins, const vec3_t maxs ) {
	vec3_t	absmin, absmax;
	int		touch[MAX_GENTITIES];
	int		num, i;

	VectorAdd( ground, mins, absmin );
	VectorAdd( from, maxs, absmax );
	num = trap_EntitiesInBox( absmin, absmax, touch, MAX_GENTITIES );
	for ( i = 0; i < num; i++ ) {
		const gentity_t *hurt = &g_entities[touch[i]];
		if ( hurt->classname && !Q_stricmp( hurt->classname, "trigger_hurt" ) && ( hurt->damage == -1 || hurt->damage >= 100 ) &&
			trap_EntityContact( absmin, absmax, hurt ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void SaveHeight( const gentity_t *ent, seamlessClient_t *s ) {
	const playerState_t	*ps = &ent->client->ps;
	vec3_t				down;
	trace_t				tr;

	if ( ps->groundEntityNum != ENTITYNUM_NONE || ent->waterlevel > 1 ) {
		return;
	}

	s->jumped = (qboolean)( ps->fd.forceJumpZStart != 0 );
	s->jumpHeight = ps->origin[2] - ps->fd.forceJumpZStart;
	s->levitating = (qboolean)!!( ps->fd.forcePowersActive & ( 1 << FP_LEVITATION ) );
	s->inAirAnim = ps->inAirAnim;
	s->airTime = level.time - ps->lastOnGround;

	VectorCopy( ps->origin, down );
	down[2] -= GROUND_SEARCH;
	trap_Trace( &tr, ps->origin, ent->r.mins, ent->r.maxs, down, ent->s.number, MASK_PLAYERSOLID );
	if ( tr.startsolid ) {
		return;
	}
	if ( tr.fraction < 1 && !ps->fallingToDeath && !PitBelow( ps->origin, tr.endpos, ent->r.mins, ent->r.maxs ) ) {
		s->height = ps->origin[2] - tr.endpos[2];
	} else if ( s->jumped && !ps->fallingToDeath ) {
		s->height = s->jumpHeight;		// over a pit: as high as above where he jumped off
	}
	s->inAir = (qboolean)( s->height > 1 );
}

static void SaveClient( const gentity_t *ent, seamlessClient_t *s ) {
	const gclient_t		*cl = ent->client;
	const playerState_t	*ps = &cl->ps;

	s->valid = qtrue;
	s->team = cl->sess.sessionTeam;
	if ( g_gametype.integer == GT_SIEGE && s->team == TEAM_SPECTATOR &&
		( cl->sess.siegeDesiredTeam == TEAM_RED || cl->sess.siegeDesiredTeam == TEAM_BLUE ) ) {
		s->team = cl->sess.siegeDesiredTeam;	// was about to spawn
	}
	s->follow = -1;
	s->multiSpec = (qboolean)( s->team == TEAM_SPECTATOR && G_MultiSpec_Save( ent - g_entities, s->halfTarget, s->halfAuto ) );

	if ( cl->pers.connected == CON_CONNECTED && !level.intermissiontime ) {
		if ( cl->sess.sessionTeam == TEAM_SPECTATOR ) {
			if ( cl->sess.spectatorState == SPECTATOR_FOLLOW && cl->sess.spectatorClient >= 0 && cl->sess.spectatorClient < MAX_CLIENTS ) {
				s->follow = cl->sess.spectatorClient;
			}
		} else if ( g_gametype.integer == GT_SIEGE && ( ps->pm_type == PM_DEAD || ps->stats[STAT_HEALTH] <= 0 || cl->tempSpectate > level.time ) ) {
			// spawns
		} else if ( ps->pm_type == PM_DEAD || ps->stats[STAT_HEALTH] <= 0 ) {
			s->dead = qtrue;
			s->deadHealth = ps->stats[STAT_HEALTH];
			s->deadYaw = ps->stats[STAT_DEAD_YAW];
			s->disintegrated = (qboolean)!!( ps->eFlags & EF_DISINTEGRATION );
			s->respawnIn = TimeLeft( cl->respawnTime );
			s->legsAnim = ps->legsAnim;
			s->legsTimer = ps->legsTimer;
			s->torsoAnim = ps->torsoAnim;
			s->torsoTimer = ps->torsoTimer;
			s->moving = (qboolean)!ps->fallingToDeath;
			VectorCopy( ps->velocity, s->velocity );
			VectorCopy( ps->viewangles, s->viewangles );
			SaveHeight( ent, s );
		} else {
			s->playing = qtrue;
			s->moving = (qboolean)( ps->pm_type == PM_NORMAL && level.pause.state == PAUSE_NONE && !ps->fallingToDeath && !Held( ps ) );
			VectorCopy( ps->velocity, s->velocity );
			VectorCopy( ps->viewangles, s->viewangles );
			if ( s->moving ) {
				SaveHeight( ent, s );
			}
			s->weapon = ps->weapon;
			s->saberHolstered = ps->saberInFlight ? 0 : ps->saberHolstered;
			s->bubbleKnown = qtrue;
			s->bubble = ( ps->eFlags & EF_INVULNERABLE ) ? TimeLeft( cl->invulnerableTimer ) : 0;
			if ( g_seamlessMapChange.integer >= 2 && !ps->stats[STAT_RACEMODE] ) {
				SaveStats( ps, &s->stats );
			}
		}
	}

	// ExitLevel already has everyone connecting
	if ( !s->playing || !s->moving || ( ps->pm_flags & PMF_FOLLOW ) || TiedToOldMap( ps ) ) {
		return;
	}

	s->pose = qtrue;
	s->pmFlags = ps->pm_flags & ( PMF_DUCKED | PMF_ROLLING | PMF_JUMP_HELD | PMF_BACKWARDS_JUMP | PMF_USE_ITEM_HELD );
	s->bobCycle = ps->bobCycle;
	s->legsAnim = ps->legsAnim;
	s->legsTimer = ps->legsTimer;
	s->legsFlip = ps->legsFlip;
	s->torsoAnim = ps->torsoAnim;
	s->torsoTimer = ps->torsoTimer;
	s->torsoFlip = ps->torsoFlip;
	s->weaponstate = ps->weaponstate;
	s->weaponTime = ps->weaponTime;
	s->firing = ps->eFlags & ( EF_FIRING | EF_ALT_FIRING );
	s->charged = level.time - ps->weaponChargeTime;
	s->nextCharge = ps->weaponChargeSubtractTime - level.time;
	s->saberMove = ps->saberMove;
	s->saberStance = ps->fd.saberAnimLevel;
	if ( ( ps->weapon == WP_DISRUPTOR && ps->zoomMode == 1 ) || ps->zoomMode == 2 ) {
		s->zoomMode = ps->zoomMode;
		s->zoomLocked = ps->zoomLocked;
		s->zoomHeld = level.time - ps->zoomLockTime;
		s->zoomFov = ps->zoomFov;
	}
	s->upperBody = (qboolean)( ps->forceHandExtend == HANDEXTEND_NONE && !ps->saberInFlight &&
		!( ps->weapon == WP_SABER && !ps->saberEntityNum ) );
}

// the map changed again before he was in, or before he got back whoever he was watching
static void KeepWaiting( const gclient_t *cl, const seamlessClient_t *old, seamlessClient_t *s ) {
	if ( cl->pers.connected == CON_CONNECTING && old->valid && old->team == s->team && s->team != TEAM_SPECTATOR ) {
		*s = *old;
		return;
	}
	if ( !old->valid || old->team != TEAM_SPECTATOR || s->team != TEAM_SPECTATOR || s->multiSpec || s->follow >= 0 ||
		level.time - level.startTime > FOLLOW_WAIT ||
		( cl->pers.connected == CON_CONNECTED && cl->sess.spectatorState != SPECTATOR_FREE ) ) {
		return;
	}
	s->follow = old->follow;
	s->multiSpec = old->multiSpec;
	memcpy( s->halfTarget, old->halfTarget, sizeof( s->halfTarget ) );
	memcpy( s->halfAuto, old->halfAuto, sizeof( s->halfAuto ) );
}

// tells the clients what they are loading, before the engine does
static void AnnounceMap( const char *map ) {
	char	name[MAX_QPATH];
	char	*c;

	Q_strncpyz( name, map, sizeof( name ) );
	for ( c = name; *c; c++ ) {
		if ( !isalnum( (unsigned char)*c ) && !strchr( "_-./+", *c ) ) {
			return;
		}
	}
	if ( name[0] ) {
		trap_SendServerCommand( -1, va( "kls -1 -1 sgc \"map %s\"", name ) );
	}
}

// at the start of G_ShutdownGame, while the command that ends the map is still the current one
void G_Seamless_Save( void ) {
	static seamlessFile_t	old;
	char			arg[MAX_QPATH];
	fileHandle_t	f;
	int				i;

	if ( !g_seamlessMapChange.integer ) {
		return;
	}

	trap_Argv( 0, arg, sizeof( arg ) );
	if ( Q_stricmp( arg, "map" ) && Q_stricmpn( arg, "devmap", 6 ) ) {
		return;		// the server is closing
	}
	trap_Argv( 1, arg, sizeof( arg ) );
	AnnounceMap( arg );

	old = seamless;
	memset( &seamless, 0, sizeof( seamless ) );
	seamless.gametype = g_gametype.integer;
	for ( i = 0; i < level.maxclients; i++ ) {
		if ( level.clients[i].pers.connected != CON_DISCONNECTED ) {
			SaveClient( &g_entities[i], &seamlessClients[i] );
			KeepWaiting( &level.clients[i], &old.clients[i], &seamlessClients[i] );
		}
	}

	trap_FS_FOpenFile( SEAMLESS_FILE, &f, FS_WRITE );
	if ( f ) {
		trap_FS_Write( &seamless, sizeof( seamless ), f );
		trap_FS_FCloseFile( f );
	}
}

void G_Seamless_Load( void ) {
	fileHandle_t	f;
	int				size, i;

	memset( &seamless, 0, sizeof( seamless ) );

	size = trap_FS_FOpenFile( SEAMLESS_FILE, &f, FS_READ );
	if ( !f ) {
		return;
	}
	if ( g_seamlessMapChange.integer && size == sizeof( seamless ) ) {
		trap_FS_Read( &seamless, sizeof( seamless ), f );
	}
	trap_FS_FCloseFile( f );

	if ( seamless.gametype != g_gametype.integer ) {
		memset( &seamless, 0, sizeof( seamless ) );		// everybody starts afresh
	}
	if ( g_seamlessMapChange.integer < 2 ) {
		for ( i = 0; i < MAX_CLIENTS; i++ ) {
			seamlessClients[i].stats.valid = qfalse;
		}
	}
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		cameAlong[i] = seamlessClients[i].valid;
	}

	// good for this map only
	if ( size > 0 ) {
		trap_FS_FOpenFile( SEAMLESS_FILE, &f, FS_WRITE );
		if ( f ) {
			trap_FS_FCloseFile( f );
		}
	}
}

// somebody new has the slot
void G_Seamless_Forget( int clientNum ) {
	int i;

	seamlessClients[clientNum].valid = cameAlong[clientNum] = qfalse;
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( seamlessClients[i].follow == clientNum ) {
			seamlessClients[i].follow = -1;
		}
		if ( seamlessClients[i].halfTarget[0] == clientNum ) {
			seamlessClients[i].halfTarget[0] = -1;
		}
		if ( seamlessClients[i].halfTarget[1] == clientNum ) {
			seamlessClients[i].halfTarget[1] = -1;
		}
	}
}

// was here before the map change, in the same gametype
qboolean G_Seamless_PlaysOn( int clientNum ) {
	return (qboolean)( G_Seamless_CameAlong( clientNum ) && seamless.gametype == g_gametype.integer );
}

// has to wait for the round to begin: too late to go on with a move
void G_Seamless_DropMove( int clientNum ) {
	if ( clientNum >= 0 && clientNum < MAX_CLIENTS ) {
		seamlessClients[clientNum].moveDropped = qtrue;
	}
}

qboolean G_Seamless_CameAlong( int clientNum ) {
	return (qboolean)( clientNum >= 0 && clientNum < MAX_CLIENTS && cameAlong[clientNum] );
}

void G_Seamless_ForgetMultiSpec( int clientNum ) {
	seamlessClients[clientNum].multiSpec = qfalse;
}

// once there is somebody to watch
static void ResumeMultiSpec( gentity_t *ent, seamlessClient_t *s ) {
	int i;

	if ( ent->client->sess.sessionTeam != TEAM_SPECTATOR || ent->client->sess.spectatorState != SPECTATOR_FREE ||
		( g_gametype.integer == GT_SIEGE && ( ent->client->sess.siegeDesiredTeam == TEAM_RED || ent->client->sess.siegeDesiredTeam == TEAM_BLUE ) ) ) {
		s->multiSpec = qfalse;		// has moved on
		return;
	}
	if ( g_gametype.integer == GT_SIEGE && !gSiegeRoundBegun ) {
		return;
	}
	if ( g_gametype.integer != GT_CTF && g_gametype.integer != GT_CTY ) {
		for ( i = 0; i < level.maxclients; i++ ) {
			if ( level.clients[i].pers.connected == CON_CONNECTED && level.clients[i].sess.sessionTeam != TEAM_SPECTATOR ) {
				break;
			}
		}
		if ( i == level.maxclients ) {
			return;
		}
	}
	s->multiSpec = qfalse;
	G_MultiSpec_Resume( ent, s->halfTarget, s->halfAuto );
}

// after somebody began: spectators go on watching the player they were watching
void G_Seamless_Follow( void ) {
	int i;

	// a player who began as a spectator gets nothing back when he joins later; in siege that is the normal wait for the round
	for ( i = 0; i < level.maxclients && g_gametype.integer != GT_SIEGE; i++ ) {
		if ( seamlessClients[i].valid && seamlessClients[i].team != TEAM_SPECTATOR &&
			level.clients[i].pers.connected == CON_CONNECTED && level.clients[i].sess.sessionTeam == TEAM_SPECTATOR ) {
			seamlessClients[i].valid = qfalse;
		}
	}

	if ( !g_seamlessMapChange.integer || level.time - level.startTime > FOLLOW_WAIT ) {
		return;
	}

	for ( i = 0; i < level.maxclients; i++ ) {
		seamlessClient_t	*s = &seamlessClients[i];
		clientSession_t		*sess = &level.clients[i].sess;
		const gclient_t		*target;

		if ( !s->valid || s->team != TEAM_SPECTATOR || level.clients[i].pers.connected != CON_CONNECTED ) {
			continue;
		}
		if ( s->multiSpec ) {
			ResumeMultiSpec( &g_entities[i], s );
			continue;
		}
		if ( s->follow < 0 ) {
			continue;
		}

		target = &level.clients[s->follow];
		if ( sess->sessionTeam != TEAM_SPECTATOR || G_MultiSpec_Active( &g_entities[i] ) || ( sess->spectatorState == SPECTATOR_FOLLOW && sess->spectatorClient != s->follow ) ||
			target->pers.connected == CON_DISCONNECTED ) {
			s->follow = -1;		// he has moved on, or there is nobody to watch
			continue;
		}
		if ( target->pers.connected != CON_CONNECTED ) {
			continue;
		}
		if ( target->sess.sessionTeam != TEAM_SPECTATOR ) {
			sess->spectatorState = SPECTATOR_FOLLOW;
			sess->spectatorClient = s->follow;
		}
		s->follow = -1;
	}
}

static void RestoreStats( gentity_t *ent, const seamlessStats_t *s ) {
	// what the spawn decides: saber or fists, depending on the force config
	const int		spawned = ( 1 << WP_NONE ) | ( 1 << WP_MELEE ) | ( 1 << WP_SABER );
	const int		disabled = ( g_gametype.integer == GT_DUEL || g_gametype.integer == GT_POWERDUEL ) ? g_duelWeaponDisable.integer : g_weaponDisable.integer;
	playerState_t	*ps = &ent->client->ps;
	int				i;

	if ( ps->stats[STAT_RACEMODE] || ( ps->stats[STAT_WEAPONS] & ( 1 << WP_DISRUPTOR ) ) ) {
		return;		// a mode with its own equipment
	}

	ent->health = ps->stats[STAT_HEALTH] = s->health;
	ps->stats[STAT_ARMOR] = s->armor;
	memcpy( ps->ammo, s->ammo, sizeof( ps->ammo ) );
	ps->stats[STAT_WEAPONS] = ( ps->stats[STAT_WEAPONS] & spawned ) | ( s->weapons & ~spawned & ~disabled );
	ps->stats[STAT_HOLDABLE_ITEM] = s->holdable;
	ps->stats[STAT_HOLDABLE_ITEMS] = s->holdables;
	ps->jetpackFuel = s->jetpackFuel;
	ps->cloakFuel = s->cloakFuel;
	if ( !( ps->stats[STAT_WEAPONS] & ( 1 << ps->weapon ) ) ) {
		ps->weapon = ( ps->stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) ? WP_SABER : WP_MELEE;
	}

	for ( i = 0; i < ARRAY_LEN( carriedPowerups ); i++ ) {
		const int pw = carriedPowerups[i];
		if ( s->powerups[pw] ) {
			ps->powerups[pw] = s->powerups[pw] == PERMANENT ? Q3_INFINITE : level.time + s->powerups[pw];
		}
	}

	ps->fd.forcePower = s->forcePower > ps->fd.forcePowerMax ? ps->fd.forcePowerMax : s->forcePower;
	if ( s->forceSelected >= 0 && s->forceSelected < NUM_FORCE_POWERS && ( ps->fd.forcePowersKnown & ( 1 << s->forceSelected ) ) ) {
		ps->fd.forcePowerSelected = s->forceSelected;
	}
	for ( i = 0; i < NUM_FORCE_POWERS; i++ ) {
		if ( s->forceDebounce[i] ) {
			ps->fd.forcePowerDebounce[i] = level.time + s->forceDebounce[i];
		}
	}
	ps->fd.forcePowerRegenDebounceTime = level.time + s->forceRegen;
	WP_ResumeRageRecovery( ent, s->rageRecovery );
	for ( i = 0; i < ARRAY_LEN( carriedPowers ); i++ ) {
		WP_ResumeForcePower( ent, carriedPowers[i], s->forceActive[carriedPowers[i]] );
	}
	if ( s->drone && s->droneLeft ) {
		ps->eFlags |= EF_SEEKERDRONE;
		ps->droneExistTime = level.time + s->droneLeft;
		ps->droneFireTime = level.time + s->droneFire;
	}
	if ( ps->fd.forcePowersActive & ( 1 << FP_TELEPATHY ) ) {
		ps->fd.forceMindtrickTargetIndex = s->mindtricked[0];
		ps->fd.forceMindtrickTargetIndex2 = s->mindtricked[1];
		ps->fd.forceMindtrickTargetIndex3 = s->mindtricked[2];
		ps->fd.forceMindtrickTargetIndex4 = s->mindtricked[3];
	}
}

static void RestoreBubble( gentity_t *ent, int timeLeft ) {
	if ( timeLeft > 0 ) {
		ent->client->ps.eFlags |= EF_INVULNERABLE;
		ent->client->invulnerableTimer = level.time + timeLeft;
	} else {
		ent->client->ps.eFlags &= ~EF_INVULNERABLE;
		ent->client->invulnerableTimer = 0;
	}
}

static void TurnedVelocity( const playerState_t *ps, const seamlessClient_t *s, vec3_t out ) {
	// the spawn point decides the direction, the movement turns with it
	const float yaw = DEG2RAD( AngleSubtract( ps->viewangles[YAW], s->viewangles[YAW] ) );
	const float c = cos( yaw ), sn = sin( yaw );

	out[0] = s->velocity[0] * c - s->velocity[1] * sn;
	out[1] = s->velocity[0] * sn + s->velocity[1] * c;
	out[2] = s->velocity[2];
}

// spawn points hang above the floor: he stands on it, or is as high above it as he was in the old map
static void Place( gentity_t *ent, const seamlessClient_t *s ) {
	playerState_t	*ps = &ent->client->ps;
	vec3_t			end, origin;
	trace_t			tr;

	if ( s->moving ) {
		TurnedVelocity( ps, s, ps->velocity );
	} else {
		VectorClear( ps->velocity );
	}
	ps->groundEntityNum = ENTITYNUM_NONE;

	VectorCopy( ps->origin, end );
	end[2] -= FLOOR_SEARCH;
	trap_Trace( &tr, ps->origin, ent->r.mins, ent->r.maxs, end, ent->s.number, MASK_PLAYERSOLID );
	if ( tr.startsolid || tr.fraction == 1 || tr.plane.normal[2] < MIN_FLOOR_NORMAL ||
		PitBelow( ps->origin, tr.endpos, ent->r.mins, ent->r.maxs ) ) {
		// no floor to go by: falls from the spawn point
		if ( ps->velocity[2] < SEAMLESS_MAX_FALL ) {
			ps->velocity[2] = SEAMLESS_MAX_FALL;
		}
		return;
	}
	VectorCopy( tr.endpos, origin );

	if ( s->inAir ) {
		trace_t up;

		// stops below a ceiling, another floor or another player
		VectorCopy( origin, end );
		end[2] += s->height;
		trap_Trace( &up, origin, ent->r.mins, ent->r.maxs, end, ent->s.number, MASK_PLAYERSOLID );
		if ( !up.startsolid ) {
			if ( up.fraction < 1 ) {
				up.endpos[2] -= 1;
			}
			if ( up.endpos[2] > origin[2] + 1 && !PitBelow( up.endpos, origin, ent->r.mins, ent->r.maxs ) ) {
				VectorCopy( up.endpos, origin );
				G_SetOrigin( ent, origin );
				VectorCopy( origin, ps->origin );
				ps->fd.forceJumpZStart = 0;
				if ( s->jumped ) {
					ps->fd.forceJumpZStart = origin[2] - s->jumpHeight;
					if ( !ps->fd.forceJumpZStart ) {
						ps->fd.forceJumpZStart = -0.1f;
					}
				}
				if ( s->levitating ) {
					ps->fd.forcePowersActive |= ( 1 << FP_LEVITATION );
				}
				ps->inAirAnim = s->inAirAnim;
				ps->lastOnGround = level.time - s->airTime;
				return;
			}
		}
	}

	G_SetOrigin( ent, origin );
	VectorCopy( origin, ps->origin );
	ps->groundEntityNum = tr.entityNum;
	ps->lastOnGround = level.time;
	ps->velocity[2] = 0;
}

// as player_die left him
static void RestoreDead( gentity_t *ent, const seamlessClient_t *s ) {
	playerState_t *ps = &ent->client->ps;

	Place( ent, s );
	RestoreBubble( ent, 0 );
	ent->health = ps->stats[STAT_HEALTH] = s->deadHealth < 0 ? s->deadHealth : 0;
	ps->stats[STAT_ARMOR] = 0;
	ps->stats[STAT_DEAD_YAW] = s->deadYaw;
	ps->pm_type = PM_DEAD;
	ps->pm_flags &= ~( PMF_TIME_KNOCKBACK | PMF_RESPAWNED );
	ps->pm_time = 0;
	ps->eFlags |= EF_DEAD;
	if ( s->disintegrated ) {
		ps->eFlags |= EF_NODRAW;	// EF_DISINTEGRATION would show it all again
		ent->client->noCorpse = qtrue;
	}
	ps->weapon = WP_NONE;
	memset( ps->powerups, 0, sizeof( ps->powerups ) );
	ps->legsAnim = s->legsAnim;
	ps->legsTimer = s->legsTimer;
	ps->torsoAnim = s->torsoAnim;
	ps->torsoTimer = s->torsoTimer;

	ent->client->respawnTime = level.time + s->respawnIn;
	ent->takedamage = qtrue;
	ent->die = body_die;
	ent->r.contents = CONTENTS_CORPSE;
	ent->r.maxs[2] = -8;

	BG_PlayerStateToEntityState( ps, &ent->s, qtrue );
	ent->s.number = ent - g_entities;
	ent->s.weapon = WP_NONE;
	ent->s.powerups = 0;
	trap_LinkEntity( ent );
}

// already has the weapon in hand, instead of drawing it
static int ReadyAnim( const playerState_t *ps ) {
	if ( ps->weapon != WP_SABER ) {
		return WeaponReadyAnim[ps->weapon];
	}
	if ( ps->saberHolstered == 2 ) {
		return BOTH_STAND1;
	}
	switch ( ps->fd.saberAnimLevel ) {
	case SS_FAST:
		return BOTH_SABERFAST_STANCE;
	case SS_STRONG:
		return BOTH_SABERSLOW_STANCE;
	case SS_DUAL:
		return BOTH_SABERDUAL_STANCE;
	case SS_STAFF:
		return BOTH_SABERSTAFF_STANCE;
	default:
		return BOTH_STAND2;
	}
}

static void RestorePose( gentity_t *ent, const seamlessClient_t *s ) {
	playerState_t	*ps = &ent->client->ps;
	const qboolean	armed = (qboolean)( s->playing && ( ps->stats[STAT_WEAPONS] & ( 1 << s->weapon ) ) );
	// a siege class of the new map may have another saber
	const qboolean	sameWeapon = (qboolean)( armed && ( g_gametype.integer != GT_SIEGE || s->weapon != WP_SABER || ps->fd.saberAnimLevel == s->saberStance ) );
	const qboolean	upper = (qboolean)( sameWeapon && s->pose && s->upperBody );
	const qboolean	legs = (qboolean)( s->pose && ( sameWeapon || g_gametype.integer != GT_SIEGE || s->saberMove <= LS_PUTAWAY ) );
	vec3_t			angles;

	Place( ent, s );
	if ( s->playing ) {
		VectorSet( angles, s->viewangles[PITCH], ps->viewangles[YAW], 0 );
		SetClientViewAngle( ent, angles );
	}
	if ( armed ) {
		ps->weapon = s->weapon;
		if ( s->weapon == WP_SABER ) {
			ps->saberHolstered = s->saberHolstered;
			if ( ps->saberHolstered == 1 && !ent->client->saber[1].model[0] && ent->client->saber[0].numBlades < 2 ) {
				ps->saberHolstered = 0;		// one blade off, and this saber has only one
			}
		}
	}

	ps->torsoAnim = ReadyAnim( ps );
	ps->torsoTimer = 0;
	ps->weaponstate = WEAPON_READY;
	ps->weaponTime = 0;

	ps->pm_flags &= ~( PMF_TIME_KNOCKBACK | PMF_RESPAWNED );	// a held attack goes on
	ps->pm_time = 0;

	if ( s->pose ) {
		ps->pm_flags |= s->pmFlags;
		if ( ps->pm_flags & ( PMF_DUCKED | PMF_ROLLING ) ) {
			ent->r.maxs[2] = ps->crouchheight;
			if ( ps->pm_flags & PMF_DUCKED ) {
				ps->viewheight = CROUCH_VIEWHEIGHT;
			}
		}
		ps->bobCycle = s->bobCycle;
	}
	if ( legs ) {
		ps->legsAnim = s->legsAnim;
		ps->legsTimer = s->legsTimer;
		ps->legsFlip = s->legsFlip;
	} else {
		ps->legsAnim = ps->groundEntityNum == ENTITYNUM_NONE ? BOTH_INAIR1 : ps->torsoAnim;
		ps->legsTimer = 0;
	}

	if ( upper ) {
		ps->weaponTime = s->weaponTime;
		ps->weaponstate = s->weaponstate;
		ps->eFlags |= s->firing;
		if ( s->weaponstate == WEAPON_CHARGING || s->weaponstate == WEAPON_CHARGING_ALT ) {
			ps->weaponChargeTime = level.time - s->charged;
			ps->weaponChargeSubtractTime = level.time + s->nextCharge;
		}
		if ( s->weapon == WP_SABER ) {
			ps->saberMove = s->saberMove;
		}
		if ( s->zoomMode == 1 || ( s->zoomMode == 2 && ( ps->stats[STAT_HOLDABLE_ITEMS] & ( 1 << HI_BINOCULARS ) ) ) ) {
			ps->zoomMode = s->zoomMode;
			ps->zoomLocked = s->zoomLocked;
			ps->zoomLockTime = level.time - s->zoomHeld;
			ps->zoomFov = s->zoomFov;
		}
	}
	if ( upper || ( legs && s->torsoAnim == s->legsAnim ) ) {
		ps->torsoAnim = s->torsoAnim;
		ps->torsoTimer = s->torsoTimer;
		ps->torsoFlip = s->torsoFlip;
	}

	// or g_forceClientUpdateRate runs an empty command before the first real one
	ent->client->lastCmdTime = level.time;

	BG_PlayerStateToEntityState( ps, &ent->s, qtrue );
	ent->s.number = ent - g_entities;
	trap_LinkEntity( ent );
}

// right after the first spawn in the new map; qtrue = no spawn beam
qboolean G_Seamless_Restore( gentity_t *ent ) {
	const int			num = ent - g_entities;
	seamlessClient_t	*s;

	if ( num < 0 || num >= MAX_CLIENTS || !seamlessClients[num].valid ) {
		return qfalse;
	}

	s = &seamlessClients[num];
	if ( ent->client->sess.sessionTeam != s->team || s->team == TEAM_SPECTATOR ) {
		s->valid = qfalse;
		return qfalse;
	}
	s->valid = qfalse;

	if ( ent->client->ps.stats[STAT_RACEMODE] ) {
		ent->client->runInvalid = qtrue;	// arrives with the speed he had
	}

	G_RunHeldCmds( ent );	// the spawn's own empty command must not run after this

	if ( !s->moveDropped && ent->client->ps.pm_type == PM_NORMAL && ent->health > 0 && !level.intermissiontime ) {
		if ( s->dead ) {
			RestoreDead( ent, s );
			return qtrue;
		}
		if ( s->bubbleKnown ) {
			RestoreBubble( ent, s->bubble );
		}
		if ( g_gametype.integer == GT_SIEGE ) {
			// the class of the new map decides everything but the move and the spawn protection
			if ( !( ent->client->ps.fd.forcePowersKnown & ( 1 << FP_LEVITATION ) ) ) {
				s->levitating = qfalse;
				if ( s->height > SAFE_HEIGHT || s->velocity[2] > JUMP_VELOCITY ) {
					s->inAir = qfalse;
				}
			}
		} else {
			if ( s->stats.valid ) {
				RestoreStats( ent, &s->stats );
			}
		}
		RestorePose( ent, s );
	}
	if ( s->team == TEAM_RED || s->team == TEAM_BLUE ) {
		TeamplayInfoMessage( ent );		// the team overlay doesn't wait for its next turn
	}
	return qtrue;
}
