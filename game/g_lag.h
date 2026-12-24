// lag assessment: thresholds, summaries and verdicts (pure, host-testable)
#ifndef G_LAG_H
#define G_LAG_H

#ifdef LAG_HOST_TEST
typedef int qboolean;
#define qfalse 0
#define qtrue 1
#endif

// ping severity: ms above the middle of the player's usual ping, and above the top of its range
#define LAG_UNUSUAL_PING_ABOVE		12
#define LAG_UNUSUAL_PING_TOP		3
#define LAG_BAD_PING_ABOVE			40
#define LAG_BAD_PING_TOP			20
#define LAG_SEVERE_PING_ABOVE		100
#define LAG_UNUSUAL_JITTER_MS		15
#define LAG_UNUSUAL_LOSS_PCT		2
#define LAG_BAD_LOSS_PCT			5
#define LAG_SEVERE_LOSS_PCT			10
#define LAG_BAD_STALL_MS			1000
#define LAG_SEVERE_STALL_MS			3000

// verdict thresholds
#define LAG_MIN_SAMPLES				10		// seconds of data before judging a player
#define LAG_HOLD_SEC				120		// yellow by ping, and every scoreboard color, also needs the median over this long past the line
#define LAG_JOIN_GRACE_SEC			10		// stalls and upload loss in the first seconds of a session are not counted
#define LAG_MIGRATED_SEC			60		// verdict is "moved" for this long after a region move
#define LAG_SERVER_FREEZE_MS		250		// one frame this long is reported, never a verdict
#define LAG_SERVER_LATE_PCT			2		// share of frames that ran late (took 1.5x the ideal time)
#define LAG_SERVER_AFFECTED_PCT		75		// share of players with a usual ping affected that blames the server
#define LAG_SERVER_MIN_PLAYERS		3
#define LAG_SERVER_MIN_COUNTRIES	3		// or every country present
#define LAG_GROUP_AFFECTED_PCT		50		// share of country peers affected that blames the route
#define LAG_CONNECTION_MIN_FINE		2		// fine country peers needed to blame the player's own connection

// history and baselines
#define LAG_RING_SEC				300		// per-second history kept per client
#define LAG_WINDOW_SEC				30		// seconds the verdict judges
#define LAG_HIST_BIN_MS				2		// session ping histogram resolution
#define LAG_HIST_BINS				500		// covers 0..998 ms
#define LAG_HEALTHY_LOSS_PCT		5		// a healthy second loses less than this
#define LAG_BASELINE_MIN_HEALTHY	60		// healthy seconds before a session updates baselines
#define LAG_BASELINE_EVEN_SESSIONS	5		// the first sessions are averaged evenly
#define LAG_BASELINE_KEEP			0.8f	// later: usual = usual * keep + session * (1 - keep)
#define LAG_USUAL_RANGE_PCT			90	// middle share of healthy seconds shown as the usual range
#define LAG_USUAL_TRIM_MIN_MS		40	// spikes above median + max(this, 4 * MAD) are dropped first
#define LAG_LOCATION_MIN_SESSIONS	2
#define LAG_SELF_USUAL_SEC			180		// with no stored usual, the session's own earlier minutes after this

// wording thresholds
#define LAG_SPIKE_MENTION_MS		500

typedef enum { LAG_SEV_OK, LAG_SEV_UNUSUAL, LAG_SEV_BAD, LAG_SEV_SEVERE } lagSeverity_t;
typedef enum { LAG_CAUSE_NONE, LAG_CAUSE_UNKNOWN, LAG_CAUSE_YOU, LAG_CAUSE_ROUTE, LAG_CAUSE_YOU_OR_ROUTE,
               LAG_CAUSE_SERVER, LAG_CAUSE_SERVER_SLOW, LAG_CAUSE_MIGRATED } lagCause_t;

typedef struct {
	int		samples;				// seconds of data in the window
	int		pingMedian;				// last 30 s, -1 under LAG_MIN_SAMPLES
	int		pingMedianHold;			// last LAG_HOLD_SEC, -1 until that much data
	int		usualMid, usualLo, usualHi;	// usual ping median and range in ms, -1 = no baseline
	float	jitterMs, upLossPct;
	int		stallsMs;				// longest packet gap in window
	int		stallCount;				// seconds in window with a gap of LAG_BAD_STALL_MS or more
	int		recentSpikeAgoSec, recentSpikeMs;	// biggest stall in last 5 min outside window, 0 = none
	char	countryKey[32];			// english country name, "" = unknown
	int		web;					// excluded from group/server judgments
} lagPlayerSummary_t;

typedef struct {
	int		engineOk;				// loss and frame stats available
	float	aboveIdealPct;			// informational: counts frames 1 ms over integer 1000/sv_fps, so never a trigger
	int		worstFrameMsec;
	int		worstFrameAgoSec;
	int		samples;
	int		migratedAgoSec;			// -1 none
	float	latePct;				// share of frames that missed a tick
} lagServerSummary_t;

typedef struct {
	lagSeverity_t	sev;
	lagCause_t		cause;
} lagVerdict_t;

// median of a histogram in bins of binMs (bin center), -1 when empty
int				Lag_HistMedian( const unsigned short *hist, int bins, int binMs );
// usual range in whole ms after trimming spikes; qfalse when empty
qboolean		Lag_HistRange( const unsigned short *hist, int bins, int binMs, int *lo, int *hi );
// new baseline after a session: even average over the first sessions, then a moving one
float			Lag_FoldValue( float usual, int sessions, float session );
// whether a session should be learned: not itself unusual against the usual (usualMid -1 = none yet)
qboolean		Lag_SessionLearnable( int sessionMedian, int usualMid );
lagSeverity_t	Lag_PingSeverity( const lagPlayerSummary_t *p );
lagSeverity_t	Lag_Severity( const lagPlayerSummary_t *p );
lagSeverity_t	Lag_BoardSeverity( const lagPlayerSummary_t *p );
void			Lag_AssessAll( const lagPlayerSummary_t *players, int count, const lagServerSummary_t *server,
					lagVerdict_t *out );
int				Lag_CounterDelta( int prev, int now, int prevReset, int nowReset );
int				Lag_FormatBullets( const lagPlayerSummary_t *self, const lagVerdict_t *selfVerdict,
					const lagPlayerSummary_t *players, const lagVerdict_t *verdicts, int count,
					const lagServerSummary_t *server, char *out, int outSize );

#endif
