// lag command: per-second sampling, usual-ping baselines and the per-player table

#include "g_local.h"
#include "g_database.h"
#include "g_lag.h"

#define LAGS_ENGINE		1	// engine counters valid for this second
#define LAGS_HEALTHY	2	// counts toward the usual ping
#define LAGS_STALLCONT	4	// the gap continues a stall the previous sample already saw
#define LAGS_LAGGING	8	// the player was judged lagging when this sample was taken

typedef struct {
	short			ping;
	short			jitter10;		// ms * 10, averaged over the second
	short			maxGap;			// longest packet gap that second, ms, server freeze taken off
	unsigned short	upPackets, upDropped;
	byte			flags;
} lagSample_t;

typedef struct {
	qboolean		active;
	int				count;			// samples taken this session
	lagSample_t		ring[LAG_RING_SEC];
	unsigned short	hist[LAG_HIST_BINS];	// healthy seconds by ping
	int				healthy;
	int				storedMid;		// stored usual median, -1 = none; also decides whether the session is learned
	int				usualMid, usualLo, usualHi;	// usual in use (stored, else this session's earlier minutes), -1 = none
	char			usualKey[128];	// location key the usual range was looked up with
	int				scoreSev;		// the lag reply's severity
	int				boardSev;		// scoreboard color
	qboolean		web;
	qboolean		stallOpen;		// the last sample ended inside a stall
	qboolean		havePrev;
	int				prevReset, prevUpPackets, prevUpDropped;
} lagClient_t;

typedef struct {
	unsigned short	frames, above, late;
	short			worst;
} lagServerSample_t;

static lagClient_t			lagClients[MAX_CLIENTS];
static lagServerSample_t	lagServerRing[LAG_WINDOW_SEC];	// worst is the whole frame time, frames/above/late are counts
static int					lagServerCount;
static qboolean				lagServerHavePrev;
static int					lagServerPrevFrames, lagServerPrevAbove, lagServerPrevLate;
static lagStats_t			lagStats;
static qboolean				lagEngine;		// engine has the trap
static qboolean				lagEngineOk;	// last read succeeded
static int					lagDeadline;
static qboolean				lagMigrated;
static int					lagMigratedTime;
static char					lagRegion[32];

static qboolean Lag_IsHuman( int clientNum )
{
	return level.clients[clientNum].pers.connected == CON_CONNECTED && !( g_entities[clientNum].r.svFlags & SVF_BOT );
}

static qboolean Lag_Standby( void )
{
	return trap_Cvar_VariableIntegerValue( "sv_migrateStandby" ) != 0;
}

// player location key: account or cuid plus the first two octets of the ip; matching only, never shown
static void Lag_LocationKey( gclient_t *cl, char *out, int size )
{
	char prefix[16];
	const char *s = cl->sess.ipString;
	int i = 0, dots = 0;

	while ( *s && *s != ':' && i < (int)sizeof( prefix ) - 1 ) {
		if ( *s == '.' && ++dots == 2 ) {
			break;
		}
		prefix[i++] = *s++;
	}
	prefix[i] = '\0';

	out[0] = '\0';
	if ( cl->account ) {
		Com_sprintf( out, size, "a%d|%s", cl->account->id, prefix );
	}
#ifdef NEWMOD_SUPPORT
	else if ( cl->sess.cuidHash[0] ) {
		Com_sprintf( out, size, "c%s|%s", cl->sess.cuidHash, prefix );
	}
#endif
}

static void Lag_ResolveUsual( gclient_t *cl, lagClient_t *lc )
{
	float fmid, flo, fhi;
	int sessions;

	lc->storedMid = lc->usualMid = lc->usualLo = lc->usualHi = -1;
	Lag_LocationKey( cl, lc->usualKey, sizeof( lc->usualKey ) );
	if ( lc->usualKey[0] && G_DBLagGetUsual( lagRegion, lc->usualKey, &fmid, &flo, &fhi, &sessions ) > 0
			&& sessions >= LAG_LOCATION_MIN_SESSIONS ) {
		lc->usualMid = lc->storedMid = (int)( fmid + 0.5f );
		lc->usualLo = (int)( flo + 0.5f );
		lc->usualHi = (int)( fhi + 0.5f );
		if ( lc->usualHi < lc->usualLo ) {
			lc->usualHi = lc->usualLo;
		}
	}
}

// with no stored usual: this session's healthy seconds before the hold window
static void Lag_SessionUsual( lagClient_t *lc )
{
	unsigned short hist[LAG_HIST_BINS];
	int kept = lc->count < LAG_RING_SEC ? lc->count : LAG_RING_SEC;
	int i, n = 0, lo, hi;

	if ( lc->storedMid >= 0 || lc->count < LAG_SELF_USUAL_SEC ) {
		return;
	}
	// keep the usual while the player is lagging, or a long lag would become the usual
	if ( lc->usualMid >= 0 && lc->scoreSev != LAG_SEV_OK ) {
		return;
	}
	memset( hist, 0, sizeof( hist ) );
	for ( i = LAG_HOLD_SEC; i < kept; i++ ) {
		const lagSample_t *s = &lc->ring[( lc->count - 1 - i ) % LAG_RING_SEC];
		if ( ( s->flags & LAGS_HEALTHY ) && !( s->flags & LAGS_LAGGING ) ) {
			hist[s->ping / LAG_HIST_BIN_MS]++;
			n++;
		}
	}
	if ( n < LAG_SELF_USUAL_SEC - LAG_HOLD_SEC || !Lag_HistRange( hist, LAG_HIST_BINS, LAG_HIST_BIN_MS, &lo, &hi ) ) {
		return;
	}
	lc->usualMid = Lag_HistMedian( hist, LAG_HIST_BINS, LAG_HIST_BIN_MS );
	lc->usualLo = lo;
	lc->usualHi = hi;
}

// fold this session's healthy seconds into the location's usual, once; a session that was itself
// unusual is not learned, so repeated lag never becomes usual
static void Lag_Fold( int clientNum )
{
	lagClient_t *lc = &lagClients[clientNum];
	gclient_t *cl = &level.clients[clientNum];
	char key[128];
	float fmid, flo, fhi;
	int lo, hi, mid, sessions;
	qboolean ok;

	if ( !lc->active || lc->healthy < LAG_BASELINE_MIN_HEALTHY || Lag_Standby() ) {
		return;
	}
	ok = Lag_HistRange( lc->hist, LAG_HIST_BINS, LAG_HIST_BIN_MS, &lo, &hi );
	mid = Lag_HistMedian( lc->hist, LAG_HIST_BINS, LAG_HIST_BIN_MS );
	lc->healthy = 0;
	memset( lc->hist, 0, sizeof( lc->hist ) );
	if ( !ok || !Lag_SessionLearnable( mid, lc->storedMid ) ) {
		return;
	}
	Lag_LocationKey( cl, key, sizeof( key ) );
	if ( !key[0] ) {
		return;
	}
	switch ( G_DBLagGetUsual( lagRegion, key, &fmid, &flo, &fhi, &sessions ) ) {
	case -1:
		return;	// never overwrite a stored usual we could not read
	case 0:
		sessions = 0;
		fmid = flo = fhi = 0;
		break;
	}
	fmid = Lag_FoldValue( fmid, sessions, mid );
	flo = Lag_FoldValue( flo, sessions, lo );
	fhi = Lag_FoldValue( fhi, sessions, hi );
	G_DBLagPutUsual( lagRegion, key, fmid, flo, fhi, sessions + 1 );
}

static void Lag_StartSession( int clientNum )
{
	lagClient_t *lc = &lagClients[clientNum];

	memset( lc, 0, sizeof( *lc ) );
	lc->active = qtrue;
	Lag_ResolveUsual( &level.clients[clientNum], lc );
	level.clients[clientNum].pers.lagMaxGapMs = 0;
	level.clients[clientNum].pers.lagJitterSum = 0;
	level.clients[clientNum].pers.lagJitterCount = 0;
}

static void Lag_ReadRegion( void )
{
	trap_Cvar_VariableStringBuffer( "sv_migrateRegion", lagRegion, sizeof( lagRegion ) );
}

// the engine reloads the module on a map_restart too, so every restart (each siege round) starts new sessions
void G_LagInit( void )
{
	memset( lagClients, 0, sizeof( lagClients ) );
	memset( lagServerRing, 0, sizeof( lagServerRing ) );
	lagServerCount = 0;
	lagServerHavePrev = qfalse;
	lagDeadline = 0;
	lagMigrated = qfalse;
	lagEngineOk = qfalse;
	// an engine without the trap would drop the game on the call; it registers this rom cvar only when it has it
	lagEngine = trap_Cvar_VariableIntegerValue( "sv_lagStats" ) == 1 ? qtrue : qfalse;
	Lag_ReadRegion();
}

void G_LagShutdown( void )
{
	int i;

	// one transaction for all the baseline writes
	G_DBLagBatch( qtrue );
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( Lag_IsHuman( i ) ) {
			Lag_Fold( i );
		}
	}
	G_DBLagBatch( qfalse );
}

void G_LagClientConnect( int clientNum )
{
	if ( clientNum >= 0 && clientNum < MAX_CLIENTS ) {
		lagClients[clientNum].active = qfalse;
	}
}

// ClientBegin also runs on team changes: only the first one starts a session
void G_LagClientBegin( int clientNum )
{
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS || ( g_entities[clientNum].r.svFlags & SVF_BOT ) ) {
		return;
	}
	if ( !lagClients[clientNum].active ) {
		Lag_StartSession( clientNum );
	}
}

void G_LagClientDisconnect( int clientNum )
{
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	if ( !( g_entities[clientNum].r.svFlags & SVF_BOT ) && level.clients[clientNum].pers.connected == CON_CONNECTED ) {
		Lag_Fold( clientNum );
	}
	lagClients[clientNum].active = qfalse;
}

void G_LagOnMigrated( void )
{
	int i;

	Lag_ReadRegion();
	lagMigrated = qtrue;
	lagMigratedTime = level.time;
	lagServerCount = 0;
	lagServerHavePrev = qfalse;
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( Lag_IsHuman( i ) ) {
			Lag_StartSession( i );
		} else {
			lagClients[i].active = qfalse;
		}
	}
}

int G_LagScoreSeverity( int clientNum )
{
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS || !lagClients[clientNum].active ) {
		return 0;
	}
	return lagClients[clientNum].boardSev;
}

// packet arrival timing for the lag samples; only the engine's think path calls this, so a
// server-driven think (a respawn) never looks like a packet
void G_LagPacket( int clientNum )
{
	clientPersistant_t *pers;
	int ms, d;

	if ( clientNum < 0 || clientNum >= MAX_CLIENTS || ( g_entities[clientNum].r.svFlags & SVF_BOT ) ) {
		return;
	}
	pers = &level.clients[clientNum].pers;
	ms = trap_Milliseconds();
	if ( ms == pers->lagLastPacketMs ) {
		return;	// several usercmds of one packet
	}
	d = ms - pers->lagLastPacketMs;
	if ( pers->lagLastPacketMs ) {
		if ( d > pers->lagMaxGapMs ) {
			pers->lagMaxGapMs = d;
		}
		if ( d <= 1000 ) {	// longer gaps are stalls, not intervals
			if ( !pers->lagIntervalAvg ) {
				pers->lagIntervalAvg = d;
			} else {
				pers->lagJitterAvg += ( fabs( d - pers->lagIntervalAvg ) - pers->lagJitterAvg ) * 0.125f;
				pers->lagIntervalAvg += ( d - pers->lagIntervalAvg ) * 0.125f;
				pers->lagJitterSum += pers->lagJitterAvg;
				pers->lagJitterCount++;
			}
		}
	}
	pers->lagLastPacketMs = ms;
}

static unsigned short Lag_U16( int v )
{
	return (unsigned short)Com_Clampi( 0, 65535, v );
}

static void Lag_SampleServer( void )
{
	lagServerSample_t *s = &lagServerRing[lagServerCount % LAG_WINDOW_SEC];

	memset( s, 0, sizeof( *s ) );
	if ( lagEngineOk ) {
		if ( lagServerHavePrev ) {
			s->frames = Lag_U16( Lag_CounterDelta( lagServerPrevFrames, lagStats.totalFrames, 0, 0 ) );
			s->above = Lag_U16( Lag_CounterDelta( lagServerPrevAbove, lagStats.framesAboveIdeal, 0, 0 ) );
			s->late = Lag_U16( Lag_CounterDelta( lagServerPrevLate, lagStats.framesLate, 0, 0 ) );
			s->worst = (short)Com_Clampi( 0, 30000, lagStats.worstFrameMsecSinceRead );
		}
		lagServerPrevFrames = lagStats.totalFrames;
		lagServerPrevAbove = lagStats.framesAboveIdeal;
		lagServerPrevLate = lagStats.framesLate;
		lagServerHavePrev = qtrue;
	}
	lagServerCount++;
}

static void Lag_SampleClient( int clientNum, int nowMs, int serverFreezeMs )
{
	lagClient_t *lc = &lagClients[clientNum];
	gclient_t *cl = &level.clients[clientNum];
	lagSample_t *s = &lc->ring[lc->count % LAG_RING_SEC];
	int gap = cl->pers.lagMaxGapMs;
	float jitter;
	qboolean ongoing = qfalse;

	// the cuid or account can arrive after begin: look the usual ping up again when the key changes
	{
		char key[128];
		Lag_LocationKey( cl, key, sizeof( key ) );
		if ( strcmp( key, lc->usualKey ) ) {
			Lag_ResolveUsual( cl, lc );
		}
	}

	memset( s, 0, sizeof( *s ) );
	s->ping = (short)Com_Clampi( 0, 999, cl->realPing );
	jitter = cl->pers.lagJitterCount ? cl->pers.lagJitterSum / cl->pers.lagJitterCount : cl->pers.lagJitterAvg;
	s->jitter10 = (short)Com_Clampi( 0, 30000, (int)( jitter * 10.0f ) );
	cl->pers.lagJitterSum = 0;
	cl->pers.lagJitterCount = 0;
	if ( cl->pers.lagLastPacketMs && nowMs - cl->pers.lagLastPacketMs > gap ) {
		gap = nowMs - cl->pers.lagLastPacketMs;	// a stall still going on
		ongoing = qtrue;
	}
	// a server freeze is everyone's gap, not this player's; joining stalls are not the connection either
	gap -= serverFreezeMs;
	if ( lc->count < LAG_JOIN_GRACE_SEC ) {
		gap = 0;
	}
	s->maxGap = (short)Com_Clampi( 0, 30000, gap );
	cl->pers.lagMaxGapMs = 0;
	// one stall spanning sample boundaries is counted once
	if ( lc->stallOpen ) {
		s->flags |= LAGS_STALLCONT;
	}
	if ( lc->scoreSev != LAG_SEV_OK ) {
		s->flags |= LAGS_LAGGING;
	}
	lc->stallOpen = ongoing && s->maxGap >= LAG_BAD_STALL_MS;

	if ( lagEngineOk && lagStats.clients[clientNum].valid ) {
		const lagClientStats_t *e = &lagStats.clients[clientNum];
		if ( lc->havePrev ) {
			int r = lc->prevReset;
			s->upPackets = Lag_U16( Lag_CounterDelta( lc->prevUpPackets, e->upPackets, r, e->resetCount ) );
			// packets lost while joining or during a map load are not the connection either
			s->upDropped = lc->count < LAG_JOIN_GRACE_SEC ? 0
				: Lag_U16( Lag_CounterDelta( lc->prevUpDropped, e->upDropped, r, e->resetCount ) );
			s->flags |= LAGS_ENGINE;
		}
		lc->prevReset = e->resetCount;
		lc->prevUpPackets = e->upPackets;
		lc->prevUpDropped = e->upDropped;
		lc->havePrev = qtrue;
		lc->web = e->webTransport ? qtrue : qfalse;
	}
	if ( s->ping < 999 && s->maxGap < LAG_BAD_STALL_MS
			&& ( !s->upDropped || s->upDropped * 100 < LAG_HEALTHY_LOSS_PCT * ( s->upPackets + s->upDropped ) ) ) {
		int bin = s->ping / LAG_HIST_BIN_MS;
		s->flags |= LAGS_HEALTHY;
		// seconds spent lagging are never learned
		if ( !( s->flags & LAGS_LAGGING ) && bin < LAG_HIST_BINS && lc->hist[bin] < 65535 ) {
			lc->hist[bin]++;
			lc->healthy++;
		}
	}
	lc->count++;
	Lag_SessionUsual( lc );
}

static void Lag_Summarize( int clientNum, lagPlayerSummary_t *p, qboolean *lossKnown )
{
	lagClient_t *lc = &lagClients[clientNum];
	gclient_t *cl = &level.clients[clientNum];
	int n = lc->count < LAG_WINDOW_SEC ? lc->count : LAG_WINDOW_SEC;
	int kept = lc->count < LAG_RING_SEC ? lc->count : LAG_RING_SEC;
	int pings[LAG_HOLD_SEC];
	int i, j, jitterSum = 0, engineSamples = 0;
	int upPk = 0, upDrop = 0;

	memset( p, 0, sizeof( *p ) );
	p->samples = n;
	p->usualMid = lc->usualMid;
	p->usualLo = lc->usualLo;
	p->usualHi = lc->usualHi;
	p->web = lc->web;
	Q_strncpyz( p->countryKey, cl->sess.country, sizeof( p->countryKey ) );

	for ( i = 0; i < n; i++ ) {
		const lagSample_t *s = &lc->ring[( lc->count - 1 - i ) % LAG_RING_SEC];
		int v = s->ping;
		for ( j = i; j > 0 && pings[j - 1] > v; j-- ) {
			pings[j] = pings[j - 1];
		}
		pings[j] = v;
		jitterSum += s->jitter10;
		if ( s->maxGap > p->stallsMs ) {
			p->stallsMs = s->maxGap;
		}
		if ( s->maxGap >= LAG_BAD_STALL_MS && !( s->flags & LAGS_STALLCONT ) ) {
			p->stallCount++;
		}
		if ( s->flags & LAGS_ENGINE ) {
			engineSamples++;
			upPk += s->upPackets;
			upDrop += s->upDropped;
		}
	}
	// median of the window (robust to spikes); never the instantaneous ping
	p->pingMedian = n >= LAG_MIN_SAMPLES ? pings[n / 2] : -1;
	p->pingMedianHold = -1;
	if ( lc->count >= LAG_HOLD_SEC ) {
		for ( i = n; i < LAG_HOLD_SEC; i++ ) {
			int v = lc->ring[( lc->count - 1 - i ) % LAG_RING_SEC].ping;
			for ( j = i; j > 0 && pings[j - 1] > v; j-- ) {
				pings[j] = pings[j - 1];
			}
			pings[j] = v;
		}
		p->pingMedianHold = pings[LAG_HOLD_SEC / 2];
	}
	p->jitterMs = n ? jitterSum / ( 10.0f * n ) : 0;
	p->upLossPct = upPk + upDrop > 0 ? upDrop * 100.0f / ( upPk + upDrop ) : 0;
	*lossKnown = engineSamples > 0 ? qtrue : qfalse;

	for ( i = n; i < kept; i++ ) {
		const lagSample_t *s = &lc->ring[( lc->count - 1 - i ) % LAG_RING_SEC];
		if ( s->maxGap > p->recentSpikeMs ) {
			p->recentSpikeMs = s->maxGap;
			p->recentSpikeAgoSec = i;
		}
	}
}

// d_lagFake "<clientNum> <pingAdd> <country>;...": test hook (sv_cheats 1 only), applied to summaries only
static void Lag_ApplyFake( lagPlayerSummary_t *players, const int *clientNums, int count )
{
	char buf[MAX_CVAR_VALUE_STRING], *entry, *next;

	trap_Cvar_VariableStringBuffer( "d_lagFake", buf, sizeof( buf ) );
	for ( entry = buf; entry && *entry; entry = next ) {
		int clientNum, pingAdd, consumed = 0, i;
		next = strchr( entry, ';' );
		if ( next ) {
			*next++ = '\0';
		}
		if ( sscanf( entry, " %d %d %n", &clientNum, &pingAdd, &consumed ) < 2 ) {
			continue;
		}
		for ( i = 0; i < count; i++ ) {
			if ( clientNums[i] == clientNum ) {
				if ( players[i].pingMedian >= 0 ) {
					players[i].pingMedian += pingAdd;
				}
				if ( players[i].pingMedianHold >= 0 ) {
					players[i].pingMedianHold += pingAdd;
				}
				if ( entry[consumed] ) {
					Q_strncpyz( players[i].countryKey, entry + consumed, sizeof( players[i].countryKey ) );
				}
			}
		}
	}
}

static int Lag_SummarizeAll( lagPlayerSummary_t *players, int *clientNums, qboolean *lossKnown )
{
	int i, count = 0;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( !Lag_IsHuman( i ) || !lagClients[i].active ) {
			continue;
		}
		clientNums[count] = i;
		Lag_Summarize( i, &players[count], &lossKnown[count] );
		count++;
	}
	if ( trap_Cvar_VariableIntegerValue( "sv_cheats" ) == 1 ) {
		Lag_ApplyFake( players, clientNums, count );
	}
	return count;
}

static void Lag_SummarizeServer( lagServerSummary_t *s )
{
	int n = lagServerCount < LAG_WINDOW_SEC ? lagServerCount : LAG_WINDOW_SEC;
	int i, frames = 0, above = 0, late = 0;

	memset( s, 0, sizeof( *s ) );
	for ( i = 0; i < n; i++ ) {
		const lagServerSample_t *r = &lagServerRing[( lagServerCount - 1 - i ) % LAG_WINDOW_SEC];
		frames += r->frames;
		above += r->above;
		late += r->late;
		if ( r->worst > s->worstFrameMsec ) {
			s->worstFrameMsec = r->worst;
			s->worstFrameAgoSec = i;
		}
	}
	s->engineOk = lagEngineOk;
	s->samples = n;
	s->aboveIdealPct = frames > 0 ? above * 100.0f / frames : 0;
	s->latePct = frames > 0 ? late * 100.0f / frames : 0;
	s->migratedAgoSec = lagMigrated ? ( level.time - lagMigratedTime ) / 1000 : -1;
}

void G_LagFrame( void )
{
	lagPlayerSummary_t players[MAX_CLIENTS];
	lagVerdict_t verdicts[MAX_CLIENTS];
	qboolean lossKnown[MAX_CLIENTS];
	int clientNums[MAX_CLIENTS];
	lagServerSummary_t server;
	int i, count, nowMs, freezeMs;

	if ( G_TickDue( &lagDeadline, 1000 ) <= 0 ) {
		return;
	}

	lagEngineOk = qfalse;
	if ( lagEngine ) {
		lagStats.version = 0;
		trap_GetLagStats( &lagStats, sizeof( lagStats ) );	// resets the engine's worst frame, so only here
		lagEngineOk = lagStats.version == LAGSTATS_VERSION ? qtrue : qfalse;
	}
	Lag_SampleServer();
	freezeMs = lagServerCount > 0 ? lagServerRing[( lagServerCount - 1 ) % LAG_WINDOW_SEC].worst : 0;

	nowMs = trap_Milliseconds();
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( Lag_IsHuman( i ) && lagClients[i].active ) {
			Lag_SampleClient( i, nowMs, freezeMs );
		}
	}

	count = Lag_SummarizeAll( players, clientNums, lossKnown );
	Lag_SummarizeServer( &server );
	Lag_AssessAll( players, count, &server, verdicts );
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		lagClients[i].scoreSev = lagClients[i].boardSev = 0;
	}
	for ( i = 0; i < count; i++ ) {
		if ( players[i].samples >= LAG_MIN_SAMPLES ) {
			lagClients[clientNums[i]].scoreSev = verdicts[i].sev;
			lagClients[clientNums[i]].boardSev = Lag_BoardSeverity( &players[i] );
		}
	}

	// d_lagHitch <ms>: test hook (sv_cheats 1 only), stalls this frame once, then clears itself
	if ( trap_Cvar_VariableIntegerValue( "sv_cheats" ) == 1 ) {
		int hitch = trap_Cvar_VariableIntegerValue( "d_lagHitch" );
		if ( hitch > 0 ) {
			int end = trap_Milliseconds() + Com_Clampi( 1, 2000, hitch );
			trap_Cvar_Set( "d_lagHitch", "0" );
			while ( trap_Milliseconds() < end ) {
			}
		}
	}
}

typedef struct {
	int						clientNum;
	const lagPlayerSummary_t *p;
	const lagVerdict_t		*v;
	qboolean				lossKnown;
} lagRow_t;

// new and moved rows have nothing measured to show yet
static qboolean Lag_RowBlank( const lagRow_t *r )
{
	return r->v->cause == LAG_CAUSE_UNKNOWN || r->v->cause == LAG_CAUSE_MIGRATED;
}

static const char *Lag_SevColor( lagSeverity_t sev )
{
	switch ( sev ) {
	case LAG_SEV_UNUSUAL:	return "^3";
	case LAG_SEV_BAD:		return "^8";
	case LAG_SEV_SEVERE:	return "^1";
	default:				return "^7";
	}
}

static const char *LagCol_Name( void *rowContext )
{
	lagRow_t *r = rowContext;
	return va( "^7%s", level.clients[r->clientNum].pers.netname );
}

static const char *LagCol_Country( void *rowContext )
{
	lagRow_t *r = rowContext;
	return r->p->countryKey[0] && g_printCountry.integer && !Lag_RowBlank( r ) ? r->p->countryKey : "-";
}

static const char *LagCol_Ping( void *rowContext )
{
	lagRow_t *r = rowContext;
	return r->p->pingMedian >= 0 && !Lag_RowBlank( r ) ? va( "%d", r->p->pingMedian ) : "-";
}

static const char *LagCol_Usual( void *rowContext )
{
	lagRow_t *r = rowContext;
	if ( r->p->usualHi < 0 || Lag_RowBlank( r ) ) {
		return "-";
	}
	return r->p->usualLo == r->p->usualHi ? va( "%d", r->p->usualHi ) : va( "%d-%d", r->p->usualLo, r->p->usualHi );
}

static const char *LagCol_Steady( void *rowContext )
{
	lagRow_t *r = rowContext;
	if ( !r->p->samples || Lag_RowBlank( r ) ) {
		return "-";
	}
	if ( r->p->stallsMs >= LAG_BAD_STALL_MS ) {
		return "^1stalls";
	}
	if ( r->p->jitterMs >= LAG_UNUSUAL_JITTER_MS ) {
		return "^3unsteady";
	}
	return "ok";
}

static const char *LagCol_Loss( void *rowContext )
{
	lagRow_t *r = rowContext;
	if ( !r->lossKnown || Lag_RowBlank( r ) ) {
		return "-";
	}
	return va( "%d", (int)( r->p->upLossPct + 0.5f ) );
}

static const char *LagCol_Verdict( void *rowContext )
{
	lagRow_t *r = rowContext;
	const char *word;

	if ( r->p->web ) {
		return "web";
	}
	switch ( r->v->cause ) {
	case LAG_CAUSE_UNKNOWN:			return "new";
	case LAG_CAUSE_MIGRATED:		return "moved";
	case LAG_CAUSE_YOU:				word = "connection"; break;
	case LAG_CAUSE_ROUTE:			word = "routing"; break;
	case LAG_CAUSE_YOU_OR_ROUTE:	word = "conn or routing"; break;
	case LAG_CAUSE_SERVER:
	case LAG_CAUSE_SERVER_SLOW:		word = "server"; break;
	default:						return "ok";
	}
	return va( "%s%s", Lag_SevColor( r->v->sev ), word );
}

void Cmd_Lag_f( gentity_t *ent )
{
	static char buf[8192];
	lagPlayerSummary_t players[MAX_CLIENTS], selfNone;
	lagVerdict_t verdicts[MAX_CLIENTS], selfNoneVerdict;
	qboolean lossKnown[MAX_CLIENTS];
	int clientNums[MAX_CLIENTS];
	lagRow_t rows[MAX_CLIENTS];
	lagServerSummary_t server;
	int i, count, self = -1, clientNum = ent - g_entities, len;
	Table *t;

	count = Lag_SummarizeAll( players, clientNums, lossKnown );
	Lag_SummarizeServer( &server );
	Lag_AssessAll( players, count, &server, verdicts );
	for ( i = 0; i < count; i++ ) {
		if ( clientNums[i] == clientNum ) {
			self = i;
		}
	}

	if ( self >= 0 ) {
		len = Lag_FormatBullets( &players[self], &verdicts[self], players, verdicts, count, &server,
			buf, sizeof( buf ) );
	} else {
		memset( &selfNone, 0, sizeof( selfNone ) );
		selfNone.usualMid = selfNone.usualLo = selfNone.usualHi = -1;
		selfNone.pingMedian = selfNone.pingMedianHold = -1;
		selfNoneVerdict.sev = LAG_SEV_OK;
		selfNoneVerdict.cause = LAG_CAUSE_UNKNOWN;
		len = Lag_FormatBullets( &selfNone, &selfNoneVerdict, players, verdicts, count, &server,
			buf, sizeof( buf ) );
	}


	if ( count > 0 ) {
		t = Table_Initialize( qtrue );
		for ( i = 0; i < count; i++ ) {
			rows[i].clientNum = clientNums[i];
			rows[i].p = &players[i];
			rows[i].v = &verdicts[i];
			rows[i].lossKnown = lossKnown[i];
			Table_DefineRow( t, &rows[i] );
		}
		Table_DefineColumn( t, "^7Name", LagCol_Name, qtrue, 24 );
		Table_DefineColumn( t, "Country", LagCol_Country, qtrue, 20 );
		Table_DefineColumn( t, "Ping", LagCol_Ping, qfalse, 4 );
		Table_DefineColumn( t, "Usual", LagCol_Usual, qfalse, 7 );
		Table_DefineColumn( t, "Steady", LagCol_Steady, qtrue, 8 );
		Table_DefineColumn( t, "Loss", LagCol_Loss, qtrue, 7 );
		Table_DefineColumn( t, "Verdict", LagCol_Verdict, qtrue, 18 );
		Table_WriteToBuffer( t, buf + len, sizeof( buf ) - len );
		Table_Destroy( t );
	}

	PrintIngame( clientNum, "%s", buf );
}
