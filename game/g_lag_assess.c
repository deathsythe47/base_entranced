// lag assessment: severity and cause per player, plus the asker's bullet lines.
// pure: no trap calls, no level state, no allocation.

#ifdef LAG_HOST_TEST
#include <stdio.h>
#include <string.h>
#include "g_lag.h"
#define LAG_PRINTF snprintf
#else
#include "q_shared.h"
#include "g_lag.h"
#define LAG_PRINTF Com_sprintf
#endif

static lagSeverity_t Lag_MaxSev( lagSeverity_t a, lagSeverity_t b )
{
	return a > b ? a : b;
}

static lagSeverity_t Lag_LossSeverity( float loss )
{
	if ( loss >= LAG_SEVERE_LOSS_PCT ) {
		return LAG_SEV_SEVERE;
	}
	if ( loss >= LAG_BAD_LOSS_PCT ) {
		return LAG_SEV_BAD;
	}
	if ( loss >= LAG_UNUSUAL_LOSS_PCT ) {
		return LAG_SEV_UNUSUAL;
	}
	return LAG_SEV_OK;
}

lagSeverity_t Lag_PingSeverity( const lagPlayerSummary_t *p )
{
	int above, top;

	if ( p->usualMid < 0 || p->pingMedian < 0 ) {
		return LAG_SEV_OK;
	}
	above = p->pingMedian - p->usualMid;
	top = p->pingMedian - p->usualHi;
	if ( above >= LAG_SEVERE_PING_ABOVE ) {
		return LAG_SEV_SEVERE;
	}
	if ( above >= LAG_BAD_PING_ABOVE && top >= LAG_BAD_PING_TOP ) {
		return LAG_SEV_BAD;
	}
	// yellow only when it has lasted: the longer median must be past the same line
	if ( above >= LAG_UNUSUAL_PING_ABOVE && top >= LAG_UNUSUAL_PING_TOP && p->pingMedianHold >= 0
			&& p->pingMedianHold - p->usualMid >= LAG_UNUSUAL_PING_ABOVE
			&& p->pingMedianHold - p->usualHi >= LAG_UNUSUAL_PING_TOP ) {
		return LAG_SEV_UNUSUAL;
	}
	return LAG_SEV_OK;
}

lagSeverity_t Lag_Severity( const lagPlayerSummary_t *p )
{
	lagSeverity_t sev = Lag_PingSeverity( p );

	if ( p->jitterMs >= LAG_UNUSUAL_JITTER_MS ) {
		sev = Lag_MaxSev( sev, LAG_SEV_UNUSUAL );
	}
	sev = Lag_MaxSev( sev, Lag_LossSeverity( p->upLossPct ) );
	if ( p->stallsMs >= LAG_SEVERE_STALL_MS ) {
		sev = Lag_MaxSev( sev, LAG_SEV_SEVERE );
	} else if ( p->stallsMs >= LAG_BAD_STALL_MS ) {
		sev = Lag_MaxSev( sev, LAG_SEV_BAD );
	}
	return sev;
}

// scoreboard color: sustained ping only, so each color needs the 2 min median past its line too;
// freezes, loss and jitter are left to the lag reply
lagSeverity_t Lag_BoardSeverity( const lagPlayerSummary_t *p )
{
	lagPlayerSummary_t held;
	lagSeverity_t now, before;

	if ( p->pingMedianHold < 0 ) {
		return LAG_SEV_OK;
	}
	now = Lag_PingSeverity( p );
	held = *p;
	held.pingMedian = p->pingMedianHold;
	before = Lag_PingSeverity( &held );
	return now < before ? now : before;
}

static qboolean Lag_Judgeable( const lagPlayerSummary_t *p )
{
	return p->samples >= LAG_MIN_SAMPLES;
}

static qboolean Lag_StallsOrUnsteady( const lagPlayerSummary_t *p )
{
	return p->stallsMs >= LAG_BAD_STALL_MS || p->jitterMs >= LAG_UNUSUAL_JITTER_MS;
}

typedef struct {
	int		judged, affected;			// players with a usual ping
	int		countries, countriesAffected;
	qboolean	everyone;				// the server's network is the likely cause
} lagCrowd_t;

static qboolean Lag_InCrowd( const lagPlayerSummary_t *p )
{
	return !p->web && Lag_Judgeable( p ) && p->usualMid >= 0;
}

static void Lag_Crowd( const lagPlayerSummary_t *players, const lagVerdict_t *v, int count, lagCrowd_t *c )
{
	int i, j;

	memset( c, 0, sizeof( *c ) );
	for ( i = 0; i < count; i++ ) {
		qboolean first = qtrue, firstAffected = qtrue;
		if ( !Lag_InCrowd( &players[i] ) ) {
			continue;
		}
		c->judged++;
		if ( v[i].sev >= LAG_SEV_UNUSUAL ) {
			c->affected++;
		}
		// count each country once, and once more among the affected
		for ( j = 0; j < i; j++ ) {
			if ( !Lag_InCrowd( &players[j] ) || strcmp( players[j].countryKey, players[i].countryKey ) ) {
				continue;
			}
			first = qfalse;
			if ( v[j].sev >= LAG_SEV_UNUSUAL ) {
				firstAffected = qfalse;
			}
		}
		if ( first ) {
			c->countries++;
		}
		if ( firstAffected && v[i].sev >= LAG_SEV_UNUSUAL ) {
			c->countriesAffected++;
		}
	}
	c->everyone = ( c->judged >= LAG_SERVER_MIN_PLAYERS && c->affected * 100 >= LAG_SERVER_AFFECTED_PCT * c->judged
				&& ( c->countriesAffected >= LAG_SERVER_MIN_COUNTRIES || c->countriesAffected == c->countries ) )
				? qtrue : qfalse;
}

// others from the same country: affected ones, and fine ones whose ping can be judged
static void Lag_Peers( const lagPlayerSummary_t *self, const lagPlayerSummary_t *players, const lagVerdict_t *v,
					   int count, int *affected, int *fine, int *aboveSum, int *aboveCount )
{
	int j;

	*affected = *fine = *aboveSum = *aboveCount = 0;
	if ( !self->countryKey[0] ) {
		return;
	}
	for ( j = 0; j < count; j++ ) {
		const lagPlayerSummary_t *o = &players[j];
		if ( o == self || o->web || !Lag_Judgeable( o ) || strcmp( o->countryKey, self->countryKey ) ) {
			continue;
		}
		if ( v[j].sev >= LAG_SEV_UNUSUAL ) {
			( *affected )++;
			if ( o->usualMid >= 0 && o->pingMedian > o->usualMid ) {
				*aboveSum += o->pingMedian - o->usualMid;
				( *aboveCount )++;
			}
		} else if ( o->usualMid >= 0 ) {
			( *fine )++;
		}
	}
}

void Lag_AssessAll( const lagPlayerSummary_t *players, int count, const lagServerSummary_t *server,
					lagVerdict_t *out )
{
	int i, affected, fine, sum, n;
	lagCrowd_t crowd;
	const qboolean serverSlow = server->latePct >= LAG_SERVER_LATE_PCT ? qtrue : qfalse;

	for ( i = 0; i < count; i++ ) {
		out[i].sev = Lag_Severity( &players[i] );
		out[i].cause = LAG_CAUSE_NONE;
	}
	Lag_Crowd( players, out, count, &crowd );

	// a single long server frame is reported on its own line and never decides a verdict
	for ( i = 0; i < count; i++ ) {
		if ( server->migratedAgoSec >= 0 && server->migratedAgoSec < LAG_MIGRATED_SEC ) {
			out[i].cause = LAG_CAUSE_MIGRATED;
			continue;
		}
		if ( !Lag_Judgeable( &players[i] ) ) {
			out[i].cause = LAG_CAUSE_UNKNOWN;
			continue;
		}
		if ( out[i].sev < LAG_SEV_UNUSUAL ) {
			continue;
		}
		if ( serverSlow && Lag_StallsOrUnsteady( &players[i] ) ) {
			out[i].cause = LAG_CAUSE_SERVER_SLOW;
			continue;
		}
		if ( crowd.everyone ) {
			out[i].cause = LAG_CAUSE_SERVER;
			continue;
		}
		Lag_Peers( &players[i], players, out, count, &affected, &fine, &sum, &n );
		if ( affected > 0 && affected * 100 >= LAG_GROUP_AFFECTED_PCT * ( affected + fine ) ) {
			out[i].cause = LAG_CAUSE_ROUTE;
		} else if ( !affected && fine >= LAG_CONNECTION_MIN_FINE ) {
			out[i].cause = LAG_CAUSE_YOU;
		} else {
			out[i].cause = LAG_CAUSE_YOU_OR_ROUTE;
		}
	}
}

int Lag_CounterDelta( int prev, int now, int prevReset, int nowReset )
{
	if ( prevReset != nowReset || now < prev ) {
		return 0;
	}
	return now - prev;
}

float Lag_FoldValue( float usual, int sessions, float session )
{
	if ( sessions <= 0 ) {
		return session;
	}
	if ( sessions < LAG_BASELINE_EVEN_SESSIONS ) {
		return ( usual * sessions + session ) / ( sessions + 1 );
	}
	return usual * LAG_BASELINE_KEEP + session * ( 1.0f - LAG_BASELINE_KEEP );
}

qboolean Lag_SessionLearnable( int sessionMedian, int usualMid )
{
	return usualMid < 0 || sessionMedian < usualMid + LAG_UNUSUAL_PING_ABOVE;
}

// appends text, never past outSize-1; returns the new length
static int Lag_Cat( char *out, int outSize, int len, const char *s )
{
	while ( *s && len < outSize - 1 ) {
		out[len++] = *s++;
	}
	out[len] = '\0';
	return len;
}

static const char *Lag_SevColor( lagSeverity_t sev )
{
	switch ( sev ) {
	case LAG_SEV_UNUSUAL:	return "^3";
	case LAG_SEV_BAD:		return "^8";
	case LAG_SEV_SEVERE:	return "^1";
	default:				return "^2";
	}
}

// ms as whole seconds and tenths, rounded
static void Lag_Tenths( int ms, int *whole, int *tenth )
{
	int t = ( ms + 50 ) / 100;
	*whole = t / 10;
	*tenth = t % 10;
}

static const char *Lag_Seconds( int n )
{
	return n == 1 ? "second" : "seconds";
}

/* the asker's problems as one clause list ("your ping was ..., and ..."); *netCause says whether ping or
   loss is among them */
static int Lag_Detail( char *dst, int size, const lagPlayerSummary_t *p, qboolean *netCause )
{
	char items[4][96];
	int n = 0, len = 0, i, w, t;

	dst[0] = '\0';
	*netCause = qfalse;
	if ( Lag_PingSeverity( p ) >= LAG_SEV_UNUSUAL ) {
		LAG_PRINTF( items[n++], sizeof items[0], "your ping was %d ms instead of your usual %d", p->pingMedian, p->usualMid );
		*netCause = qtrue;
	}
	if ( p->upLossPct >= LAG_UNUSUAL_LOSS_PCT ) {
		LAG_PRINTF( items[n++], sizeof items[0], "%d percent of your packets to the server were lost",
					(int)( p->upLossPct + 0.5f ) );
		*netCause = qtrue;
	}
	if ( p->stallsMs >= LAG_BAD_STALL_MS ) {
		Lag_Tenths( p->stallsMs, &w, &t );
		if ( p->stallCount > 1 ) {
			LAG_PRINTF( items[n++], sizeof items[0], "your connection stalled %d times, for up to %d.%d seconds",
						p->stallCount, w, t );
		} else {
			LAG_PRINTF( items[n++], sizeof items[0], "your connection stalled for %d.%d seconds", w, t );
		}
	}
	if ( p->jitterMs >= LAG_UNUSUAL_JITTER_MS ) {
		LAG_PRINTF( items[n++], sizeof items[0], "your packets arrived unevenly" );
	}
	for ( i = 0; i < n; i++ ) {
		if ( i ) {
			len = Lag_Cat( dst, size, len, i == n - 1 ? ", and " : ", " );
		}
		len = Lag_Cat( dst, size, len, items[i] );
	}
	return len;
}

// country as it reads after "from": "the United States", "the Netherlands", "Belgium"
static void Lag_From( char *out, int size, const char *country )
{
	static const char *the[] = { "Netherlands", "Philippines", "Bahamas", "Maldives", "Gambia", "Seychelles", "Comoros" };
	int n = (int)strlen( country ), i, article = !strncmp( country, "United ", 7 ) || !strncmp( country, "Republic ", 9 )
		|| ( n > 8 && !strcmp( country + n - 8, " Islands" ) ) || ( n > 9 && !strcmp( country + n - 9, " Republic" ) );

	for ( i = 0; i < (int)( sizeof( the ) / sizeof( the[0] ) ); i++ ) {
		if ( !strcmp( country, the[i] ) ) {
			article = 1;
		}
	}
	LAG_PRINTF( out, size, "%s%s", article ? "the " : "", country );
}

int Lag_FormatBullets( const lagPlayerSummary_t *self, const lagVerdict_t *selfVerdict,
					   const lagPlayerSummary_t *players, const lagVerdict_t *verdicts, int count,
					   const lagServerSummary_t *server, char *out, int outSize )
{
	char tmp[400], detail[320], from[48];
	int len = 0, affected, fine, aboveSum, aboveCount, w, t;
	qboolean netCause;
	const lagVerdict_t v = *selfVerdict;
	lagCrowd_t crowd;

	if ( outSize <= 0 ) {
		return 0;
	}
	out[0] = '\0';
	Lag_Crowd( players, verdicts, count, &crowd );
	Lag_Peers( self, players, verdicts, count, &affected, &fine, &aboveSum, &aboveCount );

	Lag_Detail( detail, sizeof detail, self, &netCause );
	Lag_From( from, sizeof from, self->countryKey );

	// line 1: the asker's verdict
	len = Lag_Cat( out, outSize, len, "^7- " );
	len = Lag_Cat( out, outSize, len, Lag_SevColor( v.cause == LAG_CAUSE_NONE ? LAG_SEV_OK : v.sev ) );
	switch ( v.cause ) {
	case LAG_CAUSE_UNKNOWN:
		len = Lag_Cat( out, outSize, len, "There isn't enough data on your connection yet. Try again in a few seconds." );
		break;
	case LAG_CAUSE_MIGRATED:
		LAG_PRINTF( tmp, sizeof tmp, "The server moved to another region %d %s ago. Wait about a minute, then try again.",
					server->migratedAgoSec, Lag_Seconds( server->migratedAgoSec ) );
		len = Lag_Cat( out, outSize, len, tmp );
		break;
	case LAG_CAUSE_YOU:
		len = Lag_Cat( out, outSize, len, "Your own connection seems to be the problem." );
		if ( detail[0] ) {
			LAG_PRINTF( tmp, sizeof tmp, " In the last 30 seconds, %s.", detail );
			len = Lag_Cat( out, outSize, len, tmp );
		}
		LAG_PRINTF( tmp, sizeof tmp, " The %d other players from %s are fine.", fine, from );
		len = Lag_Cat( out, outSize, len, tmp );
		len = Lag_Cat( out, outSize, len, netCause ? " Downloads, streams or Wi-Fi often cause this."
												 : " This is often Wi-Fi or a busy PC." );
		break;
	case LAG_CAUSE_YOU_OR_ROUTE:
		len = Lag_Cat( out, outSize, len, "Either your connection or your routing to the server is the problem." );
		if ( detail[0] ) {
			LAG_PRINTF( tmp, sizeof tmp, " In the last 30 seconds, %s.", detail );
			len = Lag_Cat( out, outSize, len, tmp );
		}
		if ( !self->countryKey[0] ) {
			tmp[0] = '\0';
		} else if ( affected ) {
			LAG_PRINTF( tmp, sizeof tmp, " Of the %d other players from %s, %d %s also lagging.", affected + fine, from,
						affected, affected == 1 ? "is" : "are" );
		} else if ( fine == 1 ) {
			LAG_PRINTF( tmp, sizeof tmp, " Only 1 other player from %s is here to compare with.", from );
		} else {
			LAG_PRINTF( tmp, sizeof tmp, " No one else from %s is here to compare with.", from );
		}
		len = Lag_Cat( out, outSize, len, tmp );
		len = Lag_Cat( out, outSize, len, " If it keeps happening, check your network." );
		break;
	case LAG_CAUSE_ROUTE: {
		char who[96];
		int avg;
		if ( self->usualMid >= 0 && self->pingMedian > self->usualMid ) {
			aboveSum += self->pingMedian - self->usualMid;
			aboveCount++;
		}
		avg = aboveCount ? aboveSum / aboveCount : 0;
		LAG_PRINTF( tmp, sizeof tmp, "The network routing from %s to this server seems to be the problem.", from );
		len = Lag_Cat( out, outSize, len, tmp );
		if ( !fine && affected == 1 ) {
			LAG_PRINTF( who, sizeof who, "both players from %s", from );
		} else if ( !fine ) {
			LAG_PRINTF( who, sizeof who, "all %d players from %s", affected + 1, from );
		} else {
			LAG_PRINTF( who, sizeof who, "%d of the %d players from %s", affected + 1, affected + fine + 1, from );
		}
		if ( avg > 0 ) {
			LAG_PRINTF( tmp, sizeof tmp, " Right now %s have about %d ms more ping than usual.", who, avg );
		} else {
			LAG_PRINTF( tmp, sizeof tmp, " Right now %s are lagging.", who );
		}
		len = Lag_Cat( out, outSize, len, tmp );
		len = Lag_Cat( out, outSize, len, " It isn't your PC or the server, and it usually passes on its own." );
		break;
	}
	case LAG_CAUSE_SERVER:
		LAG_PRINTF( tmp, sizeof tmp, "The server's network seems to be the problem, because %d of %d players are lagging at the same time. Please tell an admin.",
					crowd.affected, crowd.judged );
		len = Lag_Cat( out, outSize, len, tmp );
		break;
	case LAG_CAUSE_SERVER_SLOW:
		len = Lag_Cat( out, outSize, len, "The server itself seems to be the problem, because it is running slow. Please tell an admin." );
		break;
	default:
		len = Lag_Cat( out, outSize, len, "Your connection has looked fine for the last 30 seconds." );
		if ( crowd.everyone ) {
			LAG_PRINTF( tmp, sizeof tmp, " However, %d of %d players are lagging right now.", crowd.affected, crowd.judged );
			len = Lag_Cat( out, outSize, len, tmp );
		}
		break;
	}

	if ( v.cause != LAG_CAUSE_UNKNOWN && v.cause != LAG_CAUSE_MIGRATED && self->stallsMs < LAG_BAD_STALL_MS
			&& self->recentSpikeMs >= LAG_SPIKE_MENTION_MS ) {
		Lag_Tenths( self->recentSpikeMs, &w, &t );
		LAG_PRINTF( tmp, sizeof tmp, " Earlier, %d %s ago, your connection stalled for %d.%d seconds.",
					self->recentSpikeAgoSec, Lag_Seconds( self->recentSpikeAgoSec ), w, t );
		len = Lag_Cat( out, outSize, len, tmp );
	}
	len = Lag_Cat( out, outSize, len, "\n" );

	// line 2: server health
	if ( !server->engineOk ) {
		LAG_PRINTF( tmp, sizeof tmp, "^7- This server's engine is too old to check for packet loss and freezes." );
	} else if ( server->latePct >= LAG_SERVER_LATE_PCT ) {
		LAG_PRINTF( tmp, sizeof tmp, "^7- ^1The server is running slow, with %d percent of its frames late.",
					(int)( server->latePct + 0.5f ) );
	} else if ( server->worstFrameMsec >= LAG_SERVER_FREEZE_MS ) {
		Lag_Tenths( server->worstFrameMsec, &w, &t );
		LAG_PRINTF( tmp, sizeof tmp, "^7- ^3The server froze for %d.%d seconds about %d %s ago, so everyone felt that one.",
					w, t, server->worstFrameAgoSec, Lag_Seconds( server->worstFrameAgoSec ) );
	} else {
		LAG_PRINTF( tmp, sizeof tmp, "^7- ^2The server is running normally." );
	}
	len = Lag_Cat( out, outSize, len, tmp );
	len = Lag_Cat( out, outSize, len, "\n" );

	return len;
}

int Lag_HistMedian( const unsigned short *hist, int bins, int binMs )
{
	int i, total = 0, seen = 0;

	for ( i = 0; i < bins; i++ ) {
		total += hist[i];
	}
	if ( !total ) {
		return -1;
	}
	for ( i = 0; i < bins; i++ ) {
		seen += hist[i];
		if ( seen * 2 >= total ) {
			return i * binMs + binMs / 2;
		}
	}
	return -1;
}

// usual range of a histogram: drop spikes above median + max(40 ms, 4 * MAD), then take the middle
// LAG_USUAL_RANGE_PCT percent. lo is the first ms of its bin and hi the last, so whole ms. qfalse when empty
qboolean Lag_HistRange( const unsigned short *hist, int bins, int binMs, int *lo, int *hi )
{
	int i, d, total = 0, seen, medBin = -1, madBins = 0, cutBin, kept = 0, tail;
	int cutMs;

	for ( i = 0; i < bins; i++ ) {
		total += hist[i];
	}
	if ( !total ) {
		return qfalse;
	}
	for ( i = 0, seen = 0; i < bins; i++ ) {
		seen += hist[i];
		if ( seen * 2 >= total ) {
			medBin = i;
			break;
		}
	}
	// absolute deviation in bins from the median bin: bins at distance d on both sides
	for ( d = 0, seen = 0; d < bins; d++ ) {
		int n = 0;
		if ( medBin + d < bins ) {
			n += hist[medBin + d];
		}
		if ( d > 0 && medBin - d >= 0 ) {
			n += hist[medBin - d];
		}
		seen += n;
		if ( seen * 2 >= total ) {
			madBins = d;
			break;
		}
	}
	cutMs = 4 * madBins * binMs;
	if ( cutMs < LAG_USUAL_TRIM_MIN_MS ) {
		cutMs = LAG_USUAL_TRIM_MIN_MS;
	}
	cutBin = medBin + cutMs / binMs;
	if ( cutBin >= bins ) {
		cutBin = bins - 1;
	}
	for ( i = 0; i <= cutBin; i++ ) {
		kept += hist[i];
	}
	tail = ( 100 - LAG_USUAL_RANGE_PCT ) / 2;
	*lo = *hi = -1;
	for ( i = 0, seen = 0; i <= cutBin; i++ ) {
		seen += hist[i];
		if ( *lo < 0 && hist[i] && seen * 100 >= kept * tail ) {
			*lo = i * binMs;
		}
		if ( seen * 100 >= kept * ( 100 - tail ) ) {
			*hi = ( i + 1 ) * binMs - 1;
			break;
		}
	}
	if ( *lo < 0 || *hi < *lo ) {
		return qfalse;
	}
	return qtrue;
}
