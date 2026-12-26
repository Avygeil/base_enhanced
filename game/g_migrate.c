/*
===========================================================================
Base Enhanced Live Server Migration State Hook (v3)
Invoked by patched OpenJK engine via ConsoleCommand:
  be_migrate_save <filename>
  be_migrate_presession
  be_migrate_load <filename>
===========================================================================
*/

#include "g_local.h"

extern teamgame_t teamgame;
extern void Team_SetFlagStatus( int team, flagStatus_t status );
extern void RespawnItem( gentity_t *ent );
extern void G_ReadSessionData( qboolean restart, qboolean resetAccounts );
extern void SpectatorClientEndFrame( gentity_t *ent );
extern gentity_t *G_TestEntityPosition( gentity_t *ent );
extern void ReturnToPos1( gentity_t *ent );
extern void Reached_BinaryMover( gentity_t *ent );
extern void Use_BinaryMover_Go( gentity_t *ent );
extern void Think_BeginMoving( gentity_t *ent );
extern void func_usable_think( gentity_t *self );
extern void func_wait_return_solid( gentity_t *self );
extern qboolean IsRacerOrSpectator( gentity_t *ent );
extern void G_UpdateCvars( void );

qboolean g_inMigrateImport = qfalse;

static qboolean g_migrateClientPending[MAX_CLIENTS];
static qboolean g_migrateAnyArrived = qtrue;
static int g_migrateFreezeDeadline = 0;
static int g_migrateLiftGraceUntil[MAX_CLIENTS];

#define BE_MIGRATE_MAGIC          0x474D4542u /* "BEMG" */
#define BE_MIGRATE_VERSION        5u
#define BE_MIGRATE_MAX_ITEMS      128
#define BE_MIGRATE_MAX_DROPPED    16
#define BE_MIGRATE_MAX_MOVERS     256
#define BE_MIGRATE_MAX_STATS      64
#define BE_MIGRATE_MAX_DISCONN    16
#define BE_MIGRATE_MAX_TICKPL     32
#define BE_MIGRATE_MAX_CAPTURES   50
#define BE_MIGRATE_MAX_MODLIST    32
#define BE_MIGRATE_FREEZE_MS      6000
#define BE_MOVER_LOCKED           16

typedef enum {
	BE_THINK_NONE = 0,
	BE_THINK_RETURN_TO_POS1,
	BE_THINK_USE_BINARY_MOVER_GO,
	BE_THINK_BEGIN_MOVING,
	BE_THINK_FUNC_USABLE,
	BE_THINK_WAIT_RETURN_SOLID
} beMoverThinkId_t;

typedef struct beMigrateMover_s {
	int				entNum;
	char			classname[32];
	moverState_t	moverState;
	int				spawnflags;
	int				flags;
	vec3_t			pos1;
	vec3_t			pos2;
	trajectory_t	sPos;
	trajectory_t	sApos;
	int				sTime;
	int				sFrame;
	int				sLoopSound;
	qboolean		sLoopIsSoundset;
	int				tickMoverAnchor;
	int				nextthink;
	int				thinkId;
	int				activatorEntNum;
	int				nextTrainEntNum;
} beMigrateMover_t;

typedef struct beMigrateFlag_s {
	int				status;			/* FLAG_ATBASE / FLAG_TAKEN / FLAG_DROPPED */
	vec3_t			droppedOrigin;
	vec3_t			droppedAngles;
	trajectory_t	sPos;
	int				remainingReturnMs;
} beMigrateFlag_t;

typedef struct beMigrateItem_s {
	char			classname[64];
	vec3_t			origin;
	int				remainingRespawnMs;
} beMigrateItem_t;

typedef struct beMigrateDroppedPowerup_s {
	int				powerupTag;
	int				count;
	vec3_t			origin;
	vec3_t			angles;
	trajectory_t	sPos;
	int				remainingThinkMs;
} beMigrateDroppedPowerup_t;

typedef struct beMigrateStats_s {
	stats_t			data;			/* POD fields only; node & sub-lists zeroed on save/load */
} beMigrateStats_t;

typedef struct beMigrateTickPlayer_s {
	unsigned int	numTicks;
	int				sessionId;
	int				accountId;
	char			name[MAX_NAME_LENGTH];
	int				clientNum;
	qboolean		printed;
} beMigrateTickPlayer_t;

typedef struct beMigrateCapture_s {
	int				time;			/* match-relative (level.time - level.startTime) */
	int				capturingTeam;
} beMigrateCapture_t;

typedef struct beMigrateBarred_s {
	int				accountId;
	barReason_t		reason;
} beMigrateBarred_t;

typedef struct beMigrateDisconnected_s {
	disconnectedPlayerData_t	data;
	int							onLiftEntNum;
	int							bumpedByEntNum;
} beMigrateDisconnected_t;

typedef struct beMigrateClient_s {
	int					valid;
	int					slot;
	int					isDead;
	int					entHealth;
	vec3_t				viewangles;
	vec3_t				sAngles;
	usercmd_t			cmd;
	clientSession_t		sess;

	/* Pause viewlock, LOS & unpause restoration */
	qboolean			lockPauseAngles;
	vec3_t				pauseAngles;
	vec3_t				pauseViewAngles;
	qboolean			hasLOS[MAX_CLIENTS];
	int					buttonsPressedAtPauseStart;
	int					onLiftDuringPauseEntNum;

	/* Entity combat/world state */
	int					pain_debounce_time;
	int					watertype;
	int					waterlevel;

	/* clientPersistant_t state */
	int					maxHealth;
	int					enterTime;
	playerTeamState_t	teamState;
	qboolean			ready;
	int					readyTime;
	qboolean			teamInfo;
	qboolean			initialSpawn;
	int					voteCount;
	int					teamVoteCount;
	int					protsince;
	int					ragesince;
	float				fastcapTopSpeed;
	float				fastcapDisplacement;
	int					fastcapDisplacementMs;
	int					flagTakeTime;
	int					flagDebounceTime;
	int					checkpointDebounceTime;
	qboolean			hasDoneSomething;
	int					lastInputLevelTime;
	int					lastMoveLevelTime;
	int					lastSpawnTime;
	int					lastForcedToSkTime;
	vec3_t				lastKilledByEnemyLocation;
	int					lastKilledByEnemyTime;
	qboolean			killedAlliedFlagCarrier;
	qboolean			hasDied;
	qboolean			diedInPit;
	vec3_t				lastDeathLocation;
	int					weaponLastDiedWith;
	int					lastAiredOtherClientTime[MAX_CLIENTS];
	int					lastAiredOtherClientMeansOfDeath[MAX_CLIENTS];
	barReason_t			barredFromPugSelection;
	qboolean			permaBarredDeclaredPickable;
	qboolean			warnedLS;
	qboolean			fakeFallFadeToBlack;
	qboolean			confirmedReadingDidConfirm;
	int					confirmedReadingTries;

	/* gclient_t timers & gameplay state */
	int					invulnerableTimer;
	int					airOutTime;
	int					respawnTime;
	int					saberKnockedTime;
	int					homingLockTime;
	int					homingLockTarget;
	int					forcePowerSoundDebounce;
	int					drainDebuffTime;
	int					noLightningTime;
	int					grippedAnAbsorberTime;
	int					rageRecoveryActiveUntil;			/* relative to level.startTime */
	int					forcePowerActiveUntil[NUM_FORCE_POWERS]; /* relative to level.startTime */
	int					fakeForceAlignment;
	int					disarmed;
	int					forcingDisarmedNoAttack;
	int					bumpedByEntNum;
	qboolean			noclip;
	qboolean			readyToExit;
	unsigned int		mGameFlags;
	int					switchTeamTime;
	int					switchDuelTeamTime;
	int					switchClassTime;
	int					lastCallvoteTime;
	int					lastJoinedTime;
	int					lastKillTime;
	int					lastkilled_client;
	int					lasthurt_client;
	int					lasthurt_mod;
	int					dangerTime;
	int					timeResidual;
	qboolean			jetPackOn;
	int					jetPackTime;
	int					jetPackToggleTime;
	int					jetPackDebRecharge;
	int					jetPackDebReduce;
	int					cloakToggleTime;
	int					cloakDebRecharge;
	int					cloakDebReduce;
	qboolean			usedWeapon;
	qboolean			jumpedOrCrouched;
	qboolean			usedForwardOrBackward;
	qboolean			runInvalid;
	int					lightningTickTime;
	int					drainTickTime;
	double				lightningDmgResidual;
	int					tickDeadline[TICK_CLIENT_SLOTS];

	/* Full playerState_t */
	playerState_t		ps;

	/* Index into beMigrateState_t.statsList (-1 if none) */
	int					statsListIdx;
} beMigrateClient_t;

typedef struct beMigrateState_s {
	unsigned int		magic;
	unsigned int		version;
	int					levelTime;
	int					startTime;
	int					matchInfoStart;		/* unix time in CS_MATCHINFO */
	int					warmupTime;
	qboolean			overtime;
	qboolean			wasRestarted;
	int					teamScores[TEAM_NUM_TEAMS];
	int					redFlagStealTime;
	int					blueFlagStealTime;
	int					redTeamRunFlaghold;
	int					blueTeamRunFlaghold;
	qboolean			allReady;
	qboolean			autoStartPending;
	qboolean			forceEndMatchInDraw;
	qboolean			boonExists;
	qboolean			racerCollision;
	int					statBlock;
	int					lockedPlayersPerTeam;
	int					g_lastIntermissionStartTimeSettingAtRoundStart;
	int					g_lastTeamGenTimeSettingAtRoundStart;
	int					shouldAnnounceBreak;
	qboolean			shouldClearRemindPositionsAtEnd;

	/* Pause state */
	int					pauseState;
	int					pauseTime;
	char				pauseReason[128];
	int					pauseChoice;
	qboolean			pauseClientValid;
	int					pauseClientNum;
	int					pauseClientAccountId;

	/* Live PUG roster, AFK & team-tick state */
	qboolean			initialChecked;
	qboolean			initialConditionsMatch;
	int					initialBlueCount;
	int					initialRedCount;
	rosterData			initialBlueRoster[16];
	rosterData			initialRedRoster[16];
	qboolean			checkedForAFKs;
	qboolean			someoneWasAFK;
	unsigned int		numRedPlayerTicks;
	unsigned int		numBluePlayerTicks;
	unsigned int		numTeamTicks;
	int					lastPlayerTickAddedTime;
	double				lastRelativeStrength[4];
	qboolean			incrementStreak[TEAM_NUM_TEAMS];
	int					numRedTickPlayers;
	beMigrateTickPlayer_t	redTickPlayers[BE_MIGRATE_MAX_TICKPL];
	int					numBlueTickPlayers;
	beMigrateTickPlayer_t	blueTickPlayers[BE_MIGRATE_MAX_TICKPL];
	int					numCaptures;
	beMigrateCapture_t	captures[BE_MIGRATE_MAX_CAPTURES];
	int					numBarredPlayers;
	beMigrateBarred_t	barredPlayers[BE_MIGRATE_MAX_MODLIST];
	int					numForcedPickable;
	beMigrateBarred_t	forcedPickable[BE_MIGRATE_MAX_MODLIST];
	int					numMutedPlayers;
	int					mutedAccountIds[BE_MIGRATE_MAX_MODLIST];

#ifdef NEWMOD_SUPPORT
	/* Encrypted specinfo continuity across migration */
	streamKey_t			specInfoKey;
	qboolean			specInfoKeyValid;
	int					specInfoSeq;
#endif

	/* Intermission & persistent centerprint */
	int					intermissionQueued;
	int					intermissiontime;
	int					exitTime;
	qboolean			readyToExit;
	char				gcpCmd[MAX_STRING_CHARS];
	char				gcpCmdUnique[MAX_CLIENTS][MAX_STRING_CHARS];
	int					gcpSendUntilTime;
	int					gcpLastSentTime;
	qboolean			gcpPrioritized;

	/* In-flight votes (if migrated via rcon during an active vote) */
	char				voteString[MAX_STRING_CHARS];
	char				voteDisplayString[MAX_STRING_CHARS];
	int					voteTime;
	int					voteStartTime;
	int					voteExecuteTime;
	int					voteYes;
	int					voteNo;
	int					lastVotingClient;
	qboolean			voteAutoPassOnExpiration;
	char				teamVoteString[2][MAX_STRING_CHARS];
	int					teamVoteTime[2];
	int					teamVoteYes[2];
	int					teamVoteNo[2];

	/* Teamgame, flags, dropped powerups, respawn timers, movers */
	teamgame_t			teamgame;
	beMigrateFlag_t		redFlag;
	beMigrateFlag_t		blueFlag;
	int					numDroppedPowerups;
	beMigrateDroppedPowerup_t droppedPowerups[BE_MIGRATE_MAX_DROPPED];
	int					numHiddenItems;
	beMigrateItem_t		hiddenItems[BE_MIGRATE_MAX_ITEMS];
	int					numMovers;
	beMigrateMover_t	movers[BE_MIGRATE_MAX_MOVERS];

	/* Pause-disconnect restore list */
	int					numDisconnectedPlayers;
	beMigrateDisconnected_t disconnectedPlayers[BE_MIGRATE_MAX_DISCONN];

	/* Complete match stats lists (active + archived blocks) */
	int					numStats;
	beMigrateStats_t	statsList[BE_MIGRATE_MAX_STATS];
	int					numSavedStats;
	beMigrateStats_t	savedStatsList[BE_MIGRATE_MAX_STATS];
	int					redFcKillerStatsIdx;
	int					blueFcKillerStatsIdx;

	/* Connected human clients */
	beMigrateClient_t	clients[MAX_CLIENTS];
} beMigrateState_t;

static int BE_EncodeMoverThink( void (*think)(gentity_t *) ) {
	if ( think == ReturnToPos1 ) return BE_THINK_RETURN_TO_POS1;
	if ( think == Use_BinaryMover_Go ) return BE_THINK_USE_BINARY_MOVER_GO;
	if ( think == Think_BeginMoving ) return BE_THINK_BEGIN_MOVING;
	if ( think == func_usable_think ) return BE_THINK_FUNC_USABLE;
	if ( think == func_wait_return_solid ) return BE_THINK_WAIT_RETURN_SOLID;
	return BE_THINK_NONE;
}

static void (*BE_DecodeMoverThink( int thinkId ))(gentity_t *) {
	switch ( thinkId ) {
	case BE_THINK_RETURN_TO_POS1:      return ReturnToPos1;
	case BE_THINK_USE_BINARY_MOVER_GO: return Use_BinaryMover_Go;
	case BE_THINK_BEGIN_MOVING:        return Think_BeginMoving;
	case BE_THINK_FUNC_USABLE:         return func_usable_think;
	case BE_THINK_WAIT_RETURN_SOLID:   return func_wait_return_solid;
	default:                           return NULL;
	}
}

void BE_MigrateOnClientDisconnect( int clientNum ) {
	if ( clientNum >= 0 && clientNum < MAX_CLIENTS ) {
		g_migrateClientPending[clientNum] = qfalse;
		g_migrateLiftGraceUntil[clientNum] = 0;
	}
}

void BE_MigrateOnClientThink( gentity_t *ent ) {
	int clientNum;
	gclient_t *cl;

	if ( !ent || !ent->client ) {
		return;
	}
	clientNum = ent - g_entities;
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	cl = ent->client;

	if ( g_migrateClientPending[clientNum] ) {
		int cmdTime = cl->pers.cmd.serverTime;
		g_migrateClientPending[clientNum] = qfalse;
		g_migrateAnyArrived = qtrue;

		/* Clamp first post-cutover Pmove step to a single 50ms tick instead of Pmove's
		   1000ms catch-up cap (which otherwise simulates 1s of gravity/movement in one frame). */
		if ( cmdTime > level.time + 200 ) {
			cmdTime = level.time + 200;
		}
		if ( cmdTime < level.time - 1000 ) {
			cmdTime = level.time - 1000;
		}
		if ( cmdTime > cl->ps.commandTime + 50 ) {
			cl->ps.commandTime = cmdTime - 50;
		}
		if ( cl->pers.onLiftDuringPause && level.pause.state == PAUSE_NONE ) {
			g_migrateLiftGraceUntil[clientNum] = level.time + 1500;
		}
	}
}

void BE_MigrateFrame( void ) {
	int i;
	qboolean anyPending = qfalse;

	for ( i = 0; i < level.maxclients && i < MAX_CLIENTS; i++ ) {
		gentity_t *ent = &g_entities[i];
		gclient_t *cl = &level.clients[i];

		if ( g_migrateClientPending[i] ) {
			if ( !ent->inuse || cl->pers.connected != CON_CONNECTED || level.time >= g_migrateFreezeDeadline ) {
				g_migrateClientPending[i] = qfalse;
			} else {
				/* Prevent spurious EF_CONNECTION / auto-pause-999 during Anycast cutover blackout */
				cl->lastRealCmdTime = level.time;
				cl->isLagging = qfalse;
				cl->ps.eFlags &= ~EF_CONNECTION;
				anyPending = qtrue;
			}
		}

		if ( g_migrateLiftGraceUntil[i] && level.time >= g_migrateLiftGraceUntil[i] ) {
			g_migrateLiftGraceUntil[i] = 0;
			if ( level.pause.state == PAUSE_NONE && ent->inuse && cl->pers.connected == CON_CONNECTED ) {
				cl->pers.onLiftDuringPause = NULL;
			}
		}
	}

	if ( !anyPending && level.time >= g_migrateFreezeDeadline ) {
		g_migrateAnyArrived = qtrue;
	}
}

qboolean BE_ShouldFreezeMover( gentity_t *ent ) {
	int i;
	gentity_t *part;

	if ( !ent || g_migrateFreezeDeadline <= 0 || level.time >= g_migrateFreezeDeadline ) {
		return qfalse;
	}

	/* During the global cutover blackout before ANY migrated client has reached the new region,
	   hold all movers frozen at their exact restored positions/timers. */
	if ( !g_migrateAnyArrived ) {
		return qtrue;
	}

	/* Staggered-arrival protection: if any still-pending alive client is standing on or near
	   this mover (or its teamchain), keep this mover frozen until their first packet arrives. */
	for ( i = 0; i < level.maxclients && i < MAX_CLIENTS; i++ ) {
		gentity_t *pent = &g_entities[i];
		gclient_t *pcl = &level.clients[i];

		if ( !g_migrateClientPending[i] || !pent->inuse || pcl->pers.connected != CON_CONNECTED ) {
			continue;
		}
		if ( pcl->sess.sessionTeam == TEAM_SPECTATOR || pent->health <= 0 ) {
			continue;
		}

		for ( part = ent; part; part = part->teamchain ) {
			if ( pcl->ps.groundEntityNum == part->s.number ) {
				return qtrue;
			}
			if ( pent->r.absmax[0] >= part->r.absmin[0] - 32.0f &&
				 pent->r.absmin[0] <= part->r.absmax[0] + 32.0f &&
				 pent->r.absmax[1] >= part->r.absmin[1] - 32.0f &&
				 pent->r.absmin[1] <= part->r.absmax[1] + 32.0f &&
				 pent->r.absmax[2] >= part->r.absmin[2] - 64.0f &&
				 pent->r.absmin[2] <= part->r.absmax[2] + 64.0f ) {
				return qtrue;
			}
		}
	}

	return qfalse;
}

static int BE_ShiftTime( int t, int dt ) {
	int res;
	if ( t <= 0 || t >= INT_MAX - 10000000 ) {
		return t;
	}
	res = t + dt;
	return res > 0 ? res : 1;
}

static float BE_ShiftFloatTime( float t, int dt ) {
	float res;
	if ( t <= 0.0f ) {
		return t;
	}
	res = t + (float)dt;
	return res > 0.0f ? res : 1.0f;
}

static int BE_EntPtrToNum( const gentity_t *ent ) {
	if ( ent && ent >= g_entities && ent < &g_entities[MAX_GENTITIES] ) {
		return (int)(ent - g_entities);
	}
	return -1;
}

static void BE_ShiftPlayerStateTimers( playerState_t *ps, int dt ) {
	int p;

	for ( p = 0; p < MAX_POWERUPS; p++ ) {
		ps->powerups[p] = BE_ShiftTime( ps->powerups[p], dt );
	}
	for ( p = 0; p < NUM_FORCE_POWERS; p++ ) {
		ps->fd.forcePowerDebounce[p] = BE_ShiftTime( ps->fd.forcePowerDebounce[p], dt );
		ps->fd.forcePowerDuration[p] = BE_ShiftTime( ps->fd.forcePowerDuration[p], dt );
	}
	ps->fd.forcePowerRegenDebounceTime = BE_ShiftTime( ps->fd.forcePowerRegenDebounceTime, dt );
	ps->fd.forceJumpAddTime = BE_ShiftTime( ps->fd.forceJumpAddTime, dt );
	ps->fd.forceGripDamageDebounceTime = BE_ShiftTime( ps->fd.forceGripDamageDebounceTime, dt );
	ps->fd.forceGripBeingGripped = BE_ShiftFloatTime( ps->fd.forceGripBeingGripped, dt );
	ps->fd.forceGripUseTime = BE_ShiftTime( ps->fd.forceGripUseTime, dt );
	ps->fd.forceGripSoundTime = BE_ShiftFloatTime( ps->fd.forceGripSoundTime, dt );
	ps->fd.forceGripStarted = BE_ShiftFloatTime( ps->fd.forceGripStarted, dt );
	ps->fd.forceHealTime = BE_ShiftTime( ps->fd.forceHealTime, dt );
	ps->fd.forceRageRecoveryTime = BE_ShiftTime( ps->fd.forceRageRecoveryTime, dt );
	ps->fd.forceDrainTime = BE_ShiftFloatTime( ps->fd.forceDrainTime, dt );
	ps->fd.privateDuelTime = BE_ShiftTime( ps->fd.privateDuelTime, dt );
	ps->forceHandExtendTime = BE_ShiftTime( ps->forceHandExtendTime, dt );
	ps->forceAllowDeactivateTime = BE_ShiftTime( ps->forceAllowDeactivateTime, dt );
	ps->forceRageDrainTime = BE_ShiftTime( ps->forceRageDrainTime, dt );
	ps->forceGripMoveInterval = BE_ShiftTime( ps->forceGripMoveInterval, dt );
	ps->otherKillerTime = BE_ShiftTime( ps->otherKillerTime, dt );
	ps->otherKillerDebounceTime = BE_ShiftTime( ps->otherKillerDebounceTime, dt );
	ps->electrifyTime = BE_ShiftTime( ps->electrifyTime, dt );
	ps->saberIdleWound = BE_ShiftTime( ps->saberIdleWound, dt );
	ps->saberAttackWound = BE_ShiftTime( ps->saberAttackWound, dt );
	ps->saberBlockTime = BE_ShiftTime( ps->saberBlockTime, dt );
	ps->saberThrowDelay = BE_ShiftTime( ps->saberThrowDelay, dt );
	ps->saberDidThrowTime = BE_ShiftTime( ps->saberDidThrowTime, dt );
	ps->saberDamageDebounceTime = BE_ShiftTime( ps->saberDamageDebounceTime, dt );
	ps->saberHitWallSoundDebounceTime = BE_ShiftTime( ps->saberHitWallSoundDebounceTime, dt );
	ps->weaponChargeTime = BE_ShiftTime( ps->weaponChargeTime, dt );
	ps->weaponChargeSubtractTime = BE_ShiftTime( ps->weaponChargeSubtractTime, dt );
	ps->rocketLastValidTime = BE_ShiftFloatTime( ps->rocketLastValidTime, dt );
	ps->rocketLockTime = BE_ShiftFloatTime( ps->rocketLockTime, dt );
	ps->rocketTargetTime = BE_ShiftFloatTime( ps->rocketTargetTime, dt );
	ps->holocronCantTouchTime = BE_ShiftFloatTime( ps->holocronCantTouchTime, dt );
	ps->groundTime = BE_ShiftTime( ps->groundTime, dt );
	ps->lastOnGround = BE_ShiftTime( ps->lastOnGround, dt );
	ps->footstepTime = BE_ShiftTime( ps->footstepTime, dt );
	ps->otherSoundTime = BE_ShiftTime( ps->otherSoundTime, dt );
	ps->painTime = BE_ShiftTime( ps->painTime, dt );
	ps->slopeRecalcTime = BE_ShiftTime( ps->slopeRecalcTime, dt );
	ps->zoomTime = BE_ShiftTime( ps->zoomTime, dt );
	ps->zoomLockTime = BE_ShiftTime( ps->zoomLockTime, dt );
	ps->fallingToDeath = BE_ShiftTime( ps->fallingToDeath, dt );
	ps->useDelay = BE_ShiftTime( ps->useDelay, dt );
	ps->duelTime = BE_ShiftTime( ps->duelTime, dt );
	ps->hackingTime = BE_ShiftTime( ps->hackingTime, dt );
	ps->hyperSpaceTime = BE_ShiftTime( ps->hyperSpaceTime, dt );
	ps->vehTurnaroundTime = BE_ShiftTime( ps->vehTurnaroundTime, dt );
}

static void BE_ClearStatsSubLists( list_t *list ) {
	iterator_t iter;
	ListIterate( list, &iter, qfalse );
	while ( IteratorHasNext( &iter ) ) {
		stats_t *s = (stats_t *)IteratorNext( &iter );
		ListClear( &s->damageGivenList );
		ListClear( &s->damageTakenList );
		ListClear( &s->teammatePositioningList );
	}
	ListClear( list );
}

static void BE_CaptureFlag( int team, const char *classname, beMigrateFlag_t *out ) {
	gentity_t *ent = NULL;
	memset( out, 0, sizeof( *out ) );
	out->status = (team == TEAM_RED) ? teamgame.redStatus : teamgame.blueStatus;

	if ( out->status == FLAG_DROPPED ) {
		while ( (ent = G_Find( ent, FOFS( classname ), classname )) != NULL ) {
			if ( ent->flags & FL_DROPPED_ITEM ) {
				VectorCopy( ent->r.currentOrigin, out->droppedOrigin );
				VectorCopy( ent->s.apos.trBase, out->droppedAngles );
				out->sPos = ent->s.pos;
				out->remainingReturnMs = ent->nextthink - level.time;
				if ( out->remainingReturnMs < 1000 ) {
					out->remainingReturnMs = 1000;
				}
				break;
			}
		}
	}
}

static void BE_HideBaseFlag( const char *classname ) {
	gentity_t *ent = NULL;
	while ( (ent = G_Find( ent, FOFS( classname ), classname )) != NULL ) {
		if ( !(ent->flags & FL_DROPPED_ITEM) ) {
			ent->r.svFlags |= SVF_NOCLIENT;
			ent->s.eFlags |= EF_NODRAW;
			trap_UnlinkEntity( ent );
		}
	}
}

static void BE_RestoreFlag( int team, const char *classname, int powerupTag, const beMigrateFlag_t *in, int dt ) {
	if ( g_gametype.integer != GT_CTF && g_gametype.integer != GT_CTY ) {
		return;
	}

	if ( in->status == FLAG_ATBASE ) {
		Team_SetFlagStatus( team, FLAG_ATBASE );
		return;
	}

	if ( in->status == FLAG_TAKEN ) {
		BE_HideBaseFlag( classname );
		Team_SetFlagStatus( team, FLAG_TAKEN );
		return;
	}

	if ( in->status == FLAG_DROPPED ) {
		gitem_t *item = BG_FindItemForPowerup( powerupTag );
		BE_HideBaseFlag( classname );
		if ( item ) {
			vec3_t origin, vel;
			gentity_t *dropped;
			VectorCopy( in->droppedOrigin, origin );
			VectorClear( vel );
			dropped = LaunchItem( item, origin, vel );
			if ( dropped ) {
				dropped->flags |= FL_DROPPED_ITEM;
				VectorCopy( in->droppedAngles, dropped->s.apos.trBase );
				dropped->s.pos = in->sPos;
				if ( dropped->s.pos.trType != TR_STATIONARY ) {
					dropped->s.pos.trTime = BE_ShiftTime( dropped->s.pos.trTime, dt );
				}
				VectorCopy( in->droppedOrigin, dropped->r.currentOrigin );
				dropped->nextthink = level.time + (in->remainingReturnMs > 1000 ? in->remainingReturnMs : 1000);
				dropped->think = Team_DroppedFlagThink;
				trap_LinkEntity( dropped );
			}
		}
		Team_SetFlagStatus( team, FLAG_DROPPED );
	}
}

void Svcmd_MigrateSave_f( void ) {
	static beMigrateState_t st;
	char filename[MAX_QPATH];
	fileHandle_t f;
	int i;
	iterator_t iter;
	stats_t *savedStatsPtrs[BE_MIGRATE_MAX_STATS];

	if ( trap_Argc() >= 2 ) {
		trap_Argv( 1, filename, sizeof( filename ) );
	} else {
		Q_strncpyz( filename, "migrate_game.bin", sizeof( filename ) );
	}

	/* Also write Base Enhanced's session.dat so ClientConnect on target gets teams immediately */
	G_WriteSessionData();

	memset( &st, 0, sizeof( st ) );
	memset( savedStatsPtrs, 0, sizeof( savedStatsPtrs ) );
	st.magic = BE_MIGRATE_MAGIC;
	st.version = BE_MIGRATE_VERSION;
	st.levelTime = level.time;
	st.startTime = level.startTime;
	st.matchInfoStart = G_MatchInfoStart();
	st.warmupTime = level.warmupTime;
	st.overtime = level.overtime;
	st.wasRestarted = level.wasRestarted;
	memcpy( st.teamScores, level.teamScores, sizeof( st.teamScores ) );
	st.redFlagStealTime = level.redFlagStealTime;
	st.blueFlagStealTime = level.blueFlagStealTime;
	st.redTeamRunFlaghold = level.redTeamRunFlaghold;
	st.blueTeamRunFlaghold = level.blueTeamRunFlaghold;
	st.allReady = level.allReady;
	st.autoStartPending = level.autoStartPending;
	st.forceEndMatchInDraw = level.forceEndMatchInDraw;
	st.boonExists = level.boonExists;
	st.racerCollision = level.racerCollision;
	st.statBlock = level.statBlock;
	st.lockedPlayersPerTeam = level.lockedPlayersPerTeam;
	st.g_lastIntermissionStartTimeSettingAtRoundStart = level.g_lastIntermissionStartTimeSettingAtRoundStart;
	st.g_lastTeamGenTimeSettingAtRoundStart = level.g_lastTeamGenTimeSettingAtRoundStart;
	st.shouldAnnounceBreak = level.shouldAnnounceBreak;
	st.shouldClearRemindPositionsAtEnd = level.shouldClearRemindPositionsAtEnd;

	/* Pause state */
	st.pauseState = level.pause.state;
	st.pauseTime = level.pause.time;
	Q_strncpyz( st.pauseReason, level.pause.reason, sizeof( st.pauseReason ) );
	st.pauseChoice = level.pause.pauserChoice;
	st.pauseClientValid = level.pause.pauserClient.valid;
	st.pauseClientNum = level.pause.pauserClient.clientNum;
	st.pauseClientAccountId = level.pause.pauserClient.accountId;

	/* Live PUG roster, AFK & tick tracking */
	st.initialChecked = level.initialChecked;
	st.initialConditionsMatch = level.initialConditionsMatch;
	st.initialBlueCount = level.initialBlueCount;
	st.initialRedCount = level.initialRedCount;
	memcpy( st.initialBlueRoster, level.initialBlueRoster, sizeof( st.initialBlueRoster ) );
	memcpy( st.initialRedRoster, level.initialRedRoster, sizeof( st.initialRedRoster ) );
	st.checkedForAFKs = level.checkedForAFKs;
	st.someoneWasAFK = level.someoneWasAFK;
	st.numRedPlayerTicks = level.numRedPlayerTicks;
	st.numBluePlayerTicks = level.numBluePlayerTicks;
	st.numTeamTicks = level.numTeamTicks;
	st.lastPlayerTickAddedTime = level.lastPlayerTickAddedTime;
	memcpy( st.lastRelativeStrength, level.lastRelativeStrength, sizeof( st.lastRelativeStrength ) );
	memcpy( st.incrementStreak, level.incrementStreak, sizeof( st.incrementStreak ) );

	st.numRedTickPlayers = 0;
	ListIterate( &level.redPlayerTickList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numRedTickPlayers < BE_MIGRATE_MAX_TICKPL ) {
		const tickPlayer_t *tp = (const tickPlayer_t *)IteratorNext( &iter );
		beMigrateTickPlayer_t *out = &st.redTickPlayers[st.numRedTickPlayers++];
		out->numTicks = tp->numTicks;
		out->sessionId = tp->sessionId;
		out->accountId = tp->accountId;
		Q_strncpyz( out->name, tp->name, sizeof( out->name ) );
		out->clientNum = tp->clientNum;
		out->printed = tp->printed;
	}

	st.numBlueTickPlayers = 0;
	ListIterate( &level.bluePlayerTickList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numBlueTickPlayers < BE_MIGRATE_MAX_TICKPL ) {
		const tickPlayer_t *tp = (const tickPlayer_t *)IteratorNext( &iter );
		beMigrateTickPlayer_t *out = &st.blueTickPlayers[st.numBlueTickPlayers++];
		out->numTicks = tp->numTicks;
		out->sessionId = tp->sessionId;
		out->accountId = tp->accountId;
		Q_strncpyz( out->name, tp->name, sizeof( out->name ) );
		out->clientNum = tp->clientNum;
		out->printed = tp->printed;
	}

	st.numCaptures = 0;
	ListIterate( &level.captureList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numCaptures < BE_MIGRATE_MAX_CAPTURES ) {
		const capture_t *cap = (const capture_t *)IteratorNext( &iter );
		beMigrateCapture_t *out = &st.captures[st.numCaptures++];
		out->time = cap->time;
		out->capturingTeam = cap->capturingTeam;
	}

	st.numBarredPlayers = 0;
	ListIterate( &level.barredPlayersList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numBarredPlayers < BE_MIGRATE_MAX_MODLIST ) {
		const barredOrForcedPickablePlayer_t *bp = (const barredOrForcedPickablePlayer_t *)IteratorNext( &iter );
		beMigrateBarred_t *out = &st.barredPlayers[st.numBarredPlayers++];
		out->accountId = bp->accountId;
		out->reason = bp->reason;
	}

	st.numForcedPickable = 0;
	ListIterate( &level.forcedPickablePermabarredPlayersList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numForcedPickable < BE_MIGRATE_MAX_MODLIST ) {
		const barredOrForcedPickablePlayer_t *bp = (const barredOrForcedPickablePlayer_t *)IteratorNext( &iter );
		beMigrateBarred_t *out = &st.forcedPickable[st.numForcedPickable++];
		out->accountId = bp->accountId;
		out->reason = bp->reason;
	}

	st.numMutedPlayers = 0;
	ListIterate( &level.mutedPlayersList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numMutedPlayers < BE_MIGRATE_MAX_MODLIST ) {
		const mutedPlayer_t *mp = (const mutedPlayer_t *)IteratorNext( &iter );
		st.mutedAccountIds[st.numMutedPlayers++] = mp->accountId;
	}

#ifdef NEWMOD_SUPPORT
	G_SpecBatch_Flush();
	st.specInfoKey = level.specInfoKey;
	st.specInfoKeyValid = level.specInfoKeyValid;
	st.specInfoSeq = G_SpecBatch_GetSeq();
#endif

	/* Intermission & globalCenterPrint */
	st.intermissionQueued = level.intermissionQueued;
	st.intermissiontime = level.intermissiontime;
	st.exitTime = level.exitTime;
	st.readyToExit = level.readyToExit;
	Q_strncpyz( st.gcpCmd, level.globalCenterPrint.cmd, sizeof( st.gcpCmd ) );
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		Q_strncpyz( st.gcpCmdUnique[i], level.globalCenterPrint.cmdUnique[i], sizeof( st.gcpCmdUnique[i] ) );
	}
	st.gcpSendUntilTime = level.globalCenterPrint.sendUntilTime;
	st.gcpLastSentTime = level.globalCenterPrint.lastSentTime;
	st.gcpPrioritized = level.globalCenterPrint.prioritized;

	/* In-flight votes (skip region/migrate vote that triggered this migration) */
	if ( (level.voteTime > 0 || level.voteExecuteTime > 0) &&
		Q_stricmpn( level.voteString, "migrate ", 8 ) != 0 &&
		!level.multiVoting ) {
		Q_strncpyz( st.voteString, level.voteString, sizeof( st.voteString ) );
		Q_strncpyz( st.voteDisplayString, level.voteDisplayString, sizeof( st.voteDisplayString ) );
		st.voteTime = level.voteTime;
		st.voteStartTime = level.voteStartTime;
		st.voteExecuteTime = level.voteExecuteTime;
		st.voteYes = level.voteYes;
		st.voteNo = level.voteNo;
		st.lastVotingClient = level.lastVotingClient;
		st.voteAutoPassOnExpiration = level.voteAutoPassOnExpiration;
	}
	for ( i = 0; i < 2; i++ ) {
		if ( level.teamVoteTime[i] > 0 ) {
			Q_strncpyz( st.teamVoteString[i], level.teamVoteString[i], sizeof( st.teamVoteString[i] ) );
			st.teamVoteTime[i] = level.teamVoteTime[i];
			st.teamVoteYes[i] = level.teamVoteYes[i];
			st.teamVoteNo[i] = level.teamVoteNo[i];
		}
	}

	st.teamgame = teamgame;

	if ( g_gametype.integer == GT_CTF || g_gametype.integer == GT_CTY ) {
		BE_CaptureFlag( TEAM_RED, "team_CTF_redflag", &st.redFlag );
		BE_CaptureFlag( TEAM_BLUE, "team_CTF_blueflag", &st.blueFlag );
	}

	/* Save dropped powerups (e.g. Force Boon dropped on death/disconnect) and hidden map item timers */
	st.numDroppedPowerups = 0;
	st.numHiddenItems = 0;
	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->item || !ent->classname ) {
			continue;
		}
		if ( ent->flags & FL_DROPPED_ITEM ) {
			if ( ent->item->giType == IT_POWERUP && !ent->takenHoldTime && st.numDroppedPowerups < BE_MIGRATE_MAX_DROPPED ) {
				beMigrateDroppedPowerup_t *dp = &st.droppedPowerups[st.numDroppedPowerups++];
				dp->powerupTag = ent->item->giTag;
				dp->count = ent->count;
				VectorCopy( ent->r.currentOrigin, dp->origin );
				VectorCopy( ent->s.apos.trBase, dp->angles );
				dp->sPos = ent->s.pos;
				dp->remainingThinkMs = ent->nextthink > level.time ? (ent->nextthink - level.time) : 1000;
			}
			continue;
		}
		if ( ent->item->giType == IT_TEAM ) {
			continue;
		}
		if ( ( (ent->r.svFlags & SVF_NOCLIENT) || ent->takenHoldTime ) && ent->nextthink > level.time && st.numHiddenItems < BE_MIGRATE_MAX_ITEMS ) {
			beMigrateItem_t *it = &st.hiddenItems[st.numHiddenItems++];
			Q_strncpyz( it->classname, ent->classname, sizeof( it->classname ) );
			VectorCopy( ent->s.origin, it->origin );
			it->remainingRespawnMs = ent->nextthink - level.time;
		}
	}

	/* Save all active ET_MOVER entities (elevators, doors, buttons, trains, bobbing/rotating) */
	st.numMovers = 0;
	for ( i = MAX_CLIENTS; i < level.num_entities && st.numMovers < BE_MIGRATE_MAX_MOVERS; i++ ) {
		gentity_t *ent = &g_entities[i];
		beMigrateMover_t *mv;
		if ( !ent->inuse || ent->s.eType != ET_MOVER || !ent->classname ) {
			continue;
		}
		mv = &st.movers[st.numMovers++];
		mv->entNum = i;
		Q_strncpyz( mv->classname, ent->classname, sizeof( mv->classname ) );
		mv->moverState = ent->moverState;
		mv->spawnflags = ent->spawnflags;
		mv->flags = ent->flags;
		VectorCopy( ent->pos1, mv->pos1 );
		VectorCopy( ent->pos2, mv->pos2 );
		mv->sPos = ent->s.pos;
		mv->sApos = ent->s.apos;
		mv->sTime = ent->s.time;
		mv->sFrame = ent->s.frame;
		mv->sLoopSound = ent->s.loopSound;
		mv->sLoopIsSoundset = ent->s.loopIsSoundset;
		mv->tickMoverAnchor = ent->tickMoverAnchor;
		mv->nextthink = ent->nextthink;
		mv->thinkId = BE_EncodeMoverThink( ent->think );
		mv->activatorEntNum = BE_EntPtrToNum( ent->activator );
		mv->nextTrainEntNum = BE_EntPtrToNum( ent->nextTrain );
	}

	/* Save disconnected players awaiting pause-reconnect restoration */
	st.numDisconnectedPlayers = 0;
	ListIterate( &level.disconnectedPlayerList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numDisconnectedPlayers < BE_MIGRATE_MAX_DISCONN ) {
		const disconnectedPlayerData_t *dp = (const disconnectedPlayerData_t *)IteratorNext( &iter );
		beMigrateDisconnected_t *out = &st.disconnectedPlayers[st.numDisconnectedPlayers++];
		out->data = *dp;
		memset( &out->data.node, 0, sizeof( out->data.node ) );
		out->onLiftEntNum = BE_EntPtrToNum( dp->onLiftDuringPause );
		out->bumpedByEntNum = BE_EntPtrToNum( dp->bumpedByEnt );
		out->data.onLiftDuringPause = NULL;
		out->data.bumpedByEnt = NULL;
	}

	/* Save complete match statsList and savedStatsList (all non-pointer fields) */
	st.numStats = 0;
	st.redFcKillerStatsIdx = -1;
	st.blueFcKillerStatsIdx = -1;
	ListIterate( &level.statsList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numStats < BE_MIGRATE_MAX_STATS ) {
		stats_t *src = (stats_t *)IteratorNext( &iter );
		int idx = st.numStats++;
		beMigrateStats_t *out = &st.statsList[idx];
		savedStatsPtrs[idx] = src;
		out->data = *src;
		memset( &out->data.node, 0, sizeof( out->data.node ) );
		memset( &out->data.damageGivenList, 0, sizeof( out->data.damageGivenList ) );
		memset( &out->data.damageTakenList, 0, sizeof( out->data.damageTakenList ) );
		memset( &out->data.teammatePositioningList, 0, sizeof( out->data.teammatePositioningList ) );
		if ( src == level.redPlayerWhoKilledBlueCarrierOfRedFlag ) {
			st.redFcKillerStatsIdx = idx;
		}
		if ( src == level.bluePlayerWhoKilledRedCarrierOfBlueFlag ) {
			st.blueFcKillerStatsIdx = idx;
		}
	}

	st.numSavedStats = 0;
	ListIterate( &level.savedStatsList, &iter, qfalse );
	while ( IteratorHasNext( &iter ) && st.numSavedStats < BE_MIGRATE_MAX_STATS ) {
		stats_t *src = (stats_t *)IteratorNext( &iter );
		beMigrateStats_t *out = &st.savedStatsList[st.numSavedStats++];
		out->data = *src;
		memset( &out->data.node, 0, sizeof( out->data.node ) );
		memset( &out->data.damageGivenList, 0, sizeof( out->data.damageGivenList ) );
		memset( &out->data.damageTakenList, 0, sizeof( out->data.damageTakenList ) );
		memset( &out->data.teammatePositioningList, 0, sizeof( out->data.teammatePositioningList ) );
	}

	/* Save all connected human clients */
	for ( i = 0; i < level.maxclients && i < MAX_CLIENTS; i++ ) {
		gentity_t *ent = &g_entities[i];
		gclient_t *cl = &level.clients[i];
		beMigrateClient_t *mc = &st.clients[i];
		int sidx;

		if ( cl->pers.connected != CON_CONNECTED ) {
			continue;
		}
		if ( ent->r.svFlags & SVF_BOT ) {
			continue;
		}

		mc->valid = 1;
		mc->slot = i;
		mc->isDead = (ent->health <= 0 || cl->ps.pm_type == PM_DEAD) ? 1 : 0;
		mc->entHealth = ent->health;
		VectorCopy( cl->ps.viewangles, mc->viewangles );
		VectorCopy( ent->s.angles, mc->sAngles );
		mc->cmd = cl->pers.cmd;
		mc->sess = cl->sess;

		/* Pause viewlock, LOS & unpause restoration */
		mc->lockPauseAngles = ent->lockPauseAngles;
		VectorCopy( ent->pauseAngles, mc->pauseAngles );
		VectorCopy( ent->pauseViewAngles, mc->pauseViewAngles );
		memcpy( mc->hasLOS, ent->hasLOS, sizeof( mc->hasLOS ) );
		mc->buttonsPressedAtPauseStart = cl->pers.buttonsPressedAtPauseStart;
		mc->onLiftDuringPauseEntNum = BE_EntPtrToNum( cl->pers.onLiftDuringPause );

		/* Entity combat/world state */
		mc->pain_debounce_time = ent->pain_debounce_time;
		mc->watertype = ent->watertype;
		mc->waterlevel = ent->waterlevel;

		/* clientPersistant_t state */
		mc->maxHealth = cl->pers.maxHealth;
		mc->enterTime = cl->pers.enterTime;
		mc->teamState = cl->pers.teamState;
		mc->ready = cl->pers.ready;
		mc->readyTime = cl->pers.readyTime;
		mc->teamInfo = cl->pers.teamInfo;
		mc->initialSpawn = cl->pers.initialSpawn;
		mc->voteCount = cl->pers.voteCount;
		mc->teamVoteCount = cl->pers.teamVoteCount;
		mc->protsince = cl->pers.protsince;
		mc->ragesince = cl->pers.ragesince;
		mc->fastcapTopSpeed = cl->pers.fastcapTopSpeed;
		mc->fastcapDisplacement = cl->pers.fastcapDisplacement;
		mc->fastcapDisplacementMs = cl->pers.fastcapDisplacementMs;
		mc->flagTakeTime = cl->pers.flagTakeTime;
		mc->flagDebounceTime = cl->pers.flagDebounceTime;
		mc->checkpointDebounceTime = cl->pers.checkpointDebounceTime;
		mc->hasDoneSomething = cl->pers.hasDoneSomething;
		mc->lastInputLevelTime = cl->pers.lastInputLevelTime;
		mc->lastMoveLevelTime = cl->pers.lastMoveLevelTime;
		mc->lastSpawnTime = cl->pers.lastSpawnTime;
		mc->lastForcedToSkTime = cl->pers.lastForcedToSkTime;
		VectorCopy( cl->pers.lastKilledByEnemyLocation, mc->lastKilledByEnemyLocation );
		mc->lastKilledByEnemyTime = cl->pers.lastKilledByEnemyTime;
		mc->killedAlliedFlagCarrier = cl->pers.killedAlliedFlagCarrier;
		mc->hasDied = cl->pers.hasDied;
		mc->diedInPit = cl->pers.diedInPit;
		VectorCopy( cl->pers.lastDeathLocation, mc->lastDeathLocation );
		mc->weaponLastDiedWith = cl->pers.weaponLastDiedWith;
		memcpy( mc->lastAiredOtherClientTime, cl->pers.lastAiredOtherClientTime, sizeof( mc->lastAiredOtherClientTime ) );
		memcpy( mc->lastAiredOtherClientMeansOfDeath, cl->pers.lastAiredOtherClientMeansOfDeath, sizeof( mc->lastAiredOtherClientMeansOfDeath ) );
		mc->barredFromPugSelection = cl->pers.barredFromPugSelection;
		mc->permaBarredDeclaredPickable = cl->pers.permaBarredDeclaredPickable;
		mc->warnedLS = cl->pers.warnedLS;
		mc->fakeFallFadeToBlack = cl->pers.fakeFallFadeToBlack;
		mc->confirmedReadingDidConfirm = cl->pers.confirmedReading.didConfirm;
		mc->confirmedReadingTries = cl->pers.confirmedReading.tries;

		/* gclient_t timers & gameplay state */
		mc->invulnerableTimer = cl->invulnerableTimer;
		mc->airOutTime = cl->airOutTime;
		mc->respawnTime = cl->respawnTime;
		mc->saberKnockedTime = cl->saberKnockedTime;
		mc->homingLockTime = cl->homingLockTime;
		mc->homingLockTarget = cl->homingLockTarget;
		mc->forcePowerSoundDebounce = cl->forcePowerSoundDebounce;
		mc->drainDebuffTime = cl->drainDebuffTime;
		mc->noLightningTime = cl->noLightningTime;
		mc->grippedAnAbsorberTime = cl->grippedAnAbsorberTime;
		mc->rageRecoveryActiveUntil = cl->rageRecoveryActiveUntil;
		memcpy( mc->forcePowerActiveUntil, cl->forcePowerActiveUntil, sizeof( mc->forcePowerActiveUntil ) );
		mc->fakeForceAlignment = (int)cl->fakeForceAlignment;
		mc->disarmed = cl->disarmed;
		mc->forcingDisarmedNoAttack = cl->forcingDisarmedNoAttack;
		mc->bumpedByEntNum = BE_EntPtrToNum( cl->bumpedByEnt );
		mc->noclip = cl->noclip;
		mc->readyToExit = cl->readyToExit;
		mc->mGameFlags = cl->mGameFlags;
		mc->switchTeamTime = cl->switchTeamTime;
		mc->switchDuelTeamTime = cl->switchDuelTeamTime;
		mc->switchClassTime = cl->switchClassTime;
		mc->lastCallvoteTime = cl->lastCallvoteTime;
		mc->lastJoinedTime = cl->lastJoinedTime;
		mc->lastKillTime = cl->lastKillTime;
		mc->lastkilled_client = cl->lastkilled_client;
		mc->lasthurt_client = cl->lasthurt_client;
		mc->lasthurt_mod = cl->lasthurt_mod;
		mc->dangerTime = cl->dangerTime;
		mc->timeResidual = cl->timeResidual;
		mc->jetPackOn = cl->jetPackOn;
		mc->jetPackTime = cl->jetPackTime;
		mc->jetPackToggleTime = cl->jetPackToggleTime;
		mc->jetPackDebRecharge = cl->jetPackDebRecharge;
		mc->jetPackDebReduce = cl->jetPackDebReduce;
		mc->cloakToggleTime = cl->cloakToggleTime;
		mc->cloakDebRecharge = cl->cloakDebRecharge;
		mc->cloakDebReduce = cl->cloakDebReduce;
		mc->usedWeapon = cl->usedWeapon;
		mc->jumpedOrCrouched = cl->jumpedOrCrouched;
		mc->usedForwardOrBackward = cl->usedForwardOrBackward;
		mc->runInvalid = cl->runInvalid;
		mc->lightningTickTime = cl->lightningTickTime;
		mc->drainTickTime = cl->drainTickTime;
		mc->lightningDmgResidual = cl->lightningDmgResidual;
		memcpy( mc->tickDeadline, cl->tickDeadline, sizeof( mc->tickDeadline ) );

		mc->ps = cl->ps;

		mc->statsListIdx = -1;
		if ( cl->stats ) {
			for ( sidx = 0; sidx < st.numStats; sidx++ ) {
				if ( savedStatsPtrs[sidx] == cl->stats ) {
					mc->statsListIdx = sidx;
					break;
				}
			}
		}
	}

	trap_FS_FOpenFile( filename, &f, FS_WRITE );
	if ( !f ) {
		G_Printf( "be_migrate_save: failed to open %s\n", filename );
		return;
	}
	trap_FS_Write( &st, sizeof( st ), f );
	trap_FS_FCloseFile( f );

	G_Printf( "be_migrate_save: wrote %d bytes to %s (level.time=%d, live=%d, pause=%d, scores=%d-%d, movers=%d, stats=%d)\n",
		(int)sizeof( st ), filename, level.time, level.wasRestarted ? 1 : 0, level.pause.state,
		level.teamScores[TEAM_RED], level.teamScores[TEAM_BLUE], st.numMovers, st.numStats );
}

void Svcmd_MigratePreSession_f( void ) {
	g_inMigrateImport = qtrue;
	G_ReadSessionData( qtrue, qtrue );
	level.newSession = qfalse;
	G_Printf( "be_migrate_presession: loaded session.dat\n" );
}

// false: the state could not be read and nothing was restored
qboolean Svcmd_MigrateLoad_f( void ) {
	static beMigrateState_t st;
	char filename[MAX_QPATH];
	fileHandle_t f;
	int fileSize, dt, i, j;
	stats_t *restoredStatsPtrs[BE_MIGRATE_MAX_STATS];

	if ( trap_Argc() >= 2 ) {
		trap_Argv( 1, filename, sizeof( filename ) );
	} else {
		Q_strncpyz( filename, "migrate_game.bin", sizeof( filename ) );
	}

	fileSize = trap_FS_FOpenFile( filename, &f, FS_READ );
	if ( !f || fileSize != (int)sizeof( st ) ) {
		if ( f ) trap_FS_FCloseFile( f );
		g_inMigrateImport = qfalse;
		G_Printf( "be_migrate_load: cannot read %s (size=%d, expected=%d)\n",
			filename, fileSize, (int)sizeof( st ) );
		return qfalse;
	}
	trap_FS_Read( &st, sizeof( st ), f );
	trap_FS_FCloseFile( f );

	if ( st.magic != BE_MIGRATE_MAGIC || st.version != BE_MIGRATE_VERSION ) {
		g_inMigrateImport = qfalse;
		G_Printf( "be_migrate_load: bad magic/version in %s\n", filename );
		return qfalse;
	}

	dt = level.time - st.levelTime;
	memset( restoredStatsPtrs, 0, sizeof( restoredStatsPtrs ) );

	/* Refresh vmCvar_t mirrors for runtime cvars imported by engine while broadcasts are suppressed */
	G_UpdateCvars();

	/* Restore match clock, live-match state, scores, and pause state */
	level.startTime = BE_ShiftTime( st.startTime, dt );
	level.warmupTime = BE_ShiftTime( st.warmupTime, dt );
	level.overtime = st.overtime;
	level.wasRestarted = st.wasRestarted;
	memcpy( level.teamScores, st.teamScores, sizeof( level.teamScores ) );
	level.redFlagStealTime = BE_ShiftTime( st.redFlagStealTime, dt );
	level.blueFlagStealTime = BE_ShiftTime( st.blueFlagStealTime, dt );
	level.redTeamRunFlaghold = st.redTeamRunFlaghold;
	level.blueTeamRunFlaghold = st.blueTeamRunFlaghold;
	level.allReady = st.allReady;
	level.autoStartPending = st.autoStartPending;
	level.forceEndMatchInDraw = st.forceEndMatchInDraw;
	level.boonExists = st.boonExists;
	level.racerCollision = st.racerCollision;
	level.statBlock = st.statBlock;
	level.lockedPlayersPerTeam = st.lockedPlayersPerTeam;
	level.g_lastIntermissionStartTimeSettingAtRoundStart = st.g_lastIntermissionStartTimeSettingAtRoundStart;
	level.g_lastTeamGenTimeSettingAtRoundStart = st.g_lastTeamGenTimeSettingAtRoundStart;
	level.shouldAnnounceBreak = st.shouldAnnounceBreak;
	level.shouldClearRemindPositionsAtEnd = st.shouldClearRemindPositionsAtEnd;

	/* Pause state */
	level.pause.state = st.pauseState;
	level.pause.time = BE_ShiftTime( st.pauseTime, dt );
	Q_strncpyz( level.pause.reason, st.pauseReason, sizeof( level.pause.reason ) );
	level.pause.pauserChoice = st.pauseChoice;
	level.pause.pauserClient.valid = st.pauseClientValid;
	level.pause.pauserClient.clientNum = st.pauseClientNum;
	level.pause.pauserClient.accountId = st.pauseClientAccountId;

	/* Live PUG roster, AFK & tick tracking */
	level.initialChecked = st.initialChecked;
	level.initialConditionsMatch = st.initialConditionsMatch;
	level.initialBlueCount = st.initialBlueCount;
	level.initialRedCount = st.initialRedCount;
	memcpy( level.initialBlueRoster, st.initialBlueRoster, sizeof( level.initialBlueRoster ) );
	memcpy( level.initialRedRoster, st.initialRedRoster, sizeof( level.initialRedRoster ) );
	level.checkedForAFKs = st.checkedForAFKs;
	level.someoneWasAFK = st.someoneWasAFK;
	level.numRedPlayerTicks = st.numRedPlayerTicks;
	level.numBluePlayerTicks = st.numBluePlayerTicks;
	level.numTeamTicks = st.numTeamTicks;
	level.lastPlayerTickAddedTime = BE_ShiftTime( st.lastPlayerTickAddedTime, dt );
	memcpy( level.lastRelativeStrength, st.lastRelativeStrength, sizeof( level.lastRelativeStrength ) );
	memcpy( level.incrementStreak, st.incrementStreak, sizeof( level.incrementStreak ) );

	ListClear( &level.redPlayerTickList );
	for ( i = 0; i < st.numRedTickPlayers && i < BE_MIGRATE_MAX_TICKPL; i++ ) {
		const beMigrateTickPlayer_t *in = &st.redTickPlayers[i];
		tickPlayer_t *tp = (tickPlayer_t *)ListAdd( &level.redPlayerTickList, sizeof( tickPlayer_t ) );
		if ( tp ) {
			tp->numTicks = in->numTicks;
			tp->sessionId = in->sessionId;
			tp->accountId = in->accountId;
			Q_strncpyz( tp->name, in->name, sizeof( tp->name ) );
			tp->clientNum = in->clientNum;
			tp->printed = in->printed;
		}
	}

	ListClear( &level.bluePlayerTickList );
	for ( i = 0; i < st.numBlueTickPlayers && i < BE_MIGRATE_MAX_TICKPL; i++ ) {
		const beMigrateTickPlayer_t *in = &st.blueTickPlayers[i];
		tickPlayer_t *tp = (tickPlayer_t *)ListAdd( &level.bluePlayerTickList, sizeof( tickPlayer_t ) );
		if ( tp ) {
			tp->numTicks = in->numTicks;
			tp->sessionId = in->sessionId;
			tp->accountId = in->accountId;
			Q_strncpyz( tp->name, in->name, sizeof( tp->name ) );
			tp->clientNum = in->clientNum;
			tp->printed = in->printed;
		}
	}

	ListClear( &level.captureList );
	for ( i = 0; i < st.numCaptures && i < BE_MIGRATE_MAX_CAPTURES; i++ ) {
		capture_t *cap = (capture_t *)ListAdd( &level.captureList, sizeof( capture_t ) );
		if ( cap ) {
			cap->time = st.captures[i].time;
			cap->capturingTeam = st.captures[i].capturingTeam;
		}
	}

	ListClear( &level.barredPlayersList );
	for ( i = 0; i < st.numBarredPlayers && i < BE_MIGRATE_MAX_MODLIST; i++ ) {
		barredOrForcedPickablePlayer_t *bp = (barredOrForcedPickablePlayer_t *)ListAdd( &level.barredPlayersList, sizeof( barredOrForcedPickablePlayer_t ) );
		if ( bp ) {
			bp->accountId = st.barredPlayers[i].accountId;
			bp->reason = st.barredPlayers[i].reason;
		}
	}

	ListClear( &level.forcedPickablePermabarredPlayersList );
	for ( i = 0; i < st.numForcedPickable && i < BE_MIGRATE_MAX_MODLIST; i++ ) {
		barredOrForcedPickablePlayer_t *bp = (barredOrForcedPickablePlayer_t *)ListAdd( &level.forcedPickablePermabarredPlayersList, sizeof( barredOrForcedPickablePlayer_t ) );
		if ( bp ) {
			bp->accountId = st.forcedPickable[i].accountId;
			bp->reason = st.forcedPickable[i].reason;
		}
	}

	ListClear( &level.mutedPlayersList );
	for ( i = 0; i < st.numMutedPlayers && i < BE_MIGRATE_MAX_MODLIST; i++ ) {
		mutedPlayer_t *mp = (mutedPlayer_t *)ListAdd( &level.mutedPlayersList, sizeof( mutedPlayer_t ) );
		if ( mp ) {
			mp->accountId = st.mutedAccountIds[i];
		}
	}

#ifdef NEWMOD_SUPPORT
	level.specInfoKey = st.specInfoKey;
	level.specInfoKeyValid = st.specInfoKeyValid;
	level.specInfoSeq = st.specInfoSeq;
	G_SpecBatch_SetSeq( st.specInfoSeq );
#endif

	/* Global centerprint & intermission */
	level.intermissionQueued = BE_ShiftTime( st.intermissionQueued, dt );
	level.intermissiontime = BE_ShiftTime( st.intermissiontime, dt );
	level.exitTime = BE_ShiftTime( st.exitTime, dt );
	level.readyToExit = st.readyToExit;
	Q_strncpyz( level.globalCenterPrint.cmd, st.gcpCmd, sizeof( level.globalCenterPrint.cmd ) );
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		Q_strncpyz( level.globalCenterPrint.cmdUnique[i], st.gcpCmdUnique[i], sizeof( level.globalCenterPrint.cmdUnique[i] ) );
	}
	level.globalCenterPrint.sendUntilTime = BE_ShiftTime( st.gcpSendUntilTime, dt );
	level.globalCenterPrint.lastSentTime = BE_ShiftTime( st.gcpLastSentTime, dt );
	level.globalCenterPrint.prioritized = st.gcpPrioritized;

	/* Restore in-flight votes */
	if ( st.voteTime > 0 || st.voteExecuteTime > 0 ) {
		Q_strncpyz( level.voteString, st.voteString, sizeof( level.voteString ) );
		Q_strncpyz( level.voteDisplayString, st.voteDisplayString, sizeof( level.voteDisplayString ) );
		level.voteTime = BE_ShiftTime( st.voteTime, dt );
		level.voteStartTime = BE_ShiftTime( st.voteStartTime, dt );
		level.voteExecuteTime = BE_ShiftTime( st.voteExecuteTime, dt );
		level.voteYes = st.voteYes;
		level.voteNo = st.voteNo;
		level.lastVotingClient = st.lastVotingClient;
		level.voteAutoPassOnExpiration = st.voteAutoPassOnExpiration;
	}
	for ( i = 0; i < 2; i++ ) {
		if ( st.teamVoteTime[i] > 0 ) {
			Q_strncpyz( level.teamVoteString[i], st.teamVoteString[i], sizeof( level.teamVoteString[i] ) );
			level.teamVoteTime[i] = BE_ShiftTime( st.teamVoteTime[i], dt );
			level.teamVoteYes[i] = st.teamVoteYes[i];
			level.teamVoteNo[i] = st.teamVoteNo[i];
		}
	}

	teamgame.last_flag_capture = st.teamgame.last_flag_capture > 0 ? st.teamgame.last_flag_capture + dt : 0;
	teamgame.last_capture_team = st.teamgame.last_capture_team;
	teamgame.redTakenTime = BE_ShiftTime( st.teamgame.redTakenTime, dt );
	teamgame.blueTakenTime = BE_ShiftTime( st.teamgame.blueTakenTime, dt );

	/* Restore ET_MOVER entities (lifts, doors, risers, buttons, trains) BEFORE restoring
	   players so riders land directly on top of movers at their exact restored heights. */
	{
		int restoredMovers = 0;
		for ( i = 0; i < st.numMovers && i < BE_MIGRATE_MAX_MOVERS; i++ ) {
			const beMigrateMover_t *mv = &st.movers[i];
			gentity_t *ent;
			if ( mv->entNum < MAX_CLIENTS || mv->entNum >= level.num_entities ) {
				continue;
			}
			ent = &g_entities[mv->entNum];
			if ( !ent->inuse || ent->s.eType != ET_MOVER || !ent->classname ||
				strcmp( ent->classname, mv->classname ) != 0 ) {
				continue;
			}

			ent->moverState = mv->moverState;
			ent->spawnflags = (ent->spawnflags & ~BE_MOVER_LOCKED) | (mv->spawnflags & BE_MOVER_LOCKED);
			ent->flags = (ent->flags & ~FL_INACTIVE) | (mv->flags & FL_INACTIVE);
			VectorCopy( mv->pos1, ent->pos1 );
			VectorCopy( mv->pos2, ent->pos2 );
			ent->s.pos = mv->sPos;
			ent->s.apos = mv->sApos;
			if ( ent->s.pos.trType != TR_STATIONARY ) {
				ent->s.pos.trTime += dt;
			}
			if ( ent->s.apos.trType != TR_STATIONARY ) {
				ent->s.apos.trTime += dt;
			}
			ent->s.time = BE_ShiftTime( mv->sTime, dt );
			ent->s.frame = mv->sFrame;
			ent->s.loopSound = mv->sLoopSound;
			ent->s.loopIsSoundset = mv->sLoopIsSoundset;
			ent->tickMoverAnchor = BE_ShiftTime( mv->tickMoverAnchor, dt );
			if ( mv->nextthink == -1 ) {
				ent->nextthink = -1;
			} else {
				ent->nextthink = BE_ShiftTime( mv->nextthink, dt );
			}
			ent->think = BE_DecodeMoverThink( mv->thinkId );
			if ( mv->activatorEntNum >= 0 && mv->activatorEntNum < level.num_entities &&
				g_entities[mv->activatorEntNum].inuse ) {
				ent->activator = &g_entities[mv->activatorEntNum];
			}
			if ( mv->nextTrainEntNum >= 0 && mv->nextTrainEntNum < level.num_entities &&
				g_entities[mv->nextTrainEntNum].inuse ) {
				ent->nextTrain = &g_entities[mv->nextTrainEntNum];
			}

			BG_EvaluateTrajectory( &ent->s.pos, level.time, ent->r.currentOrigin );
			BG_EvaluateTrajectory( &ent->s.apos, level.time, ent->r.currentAngles );
			trap_LinkEntity( ent );

			if ( ent->reached == Reached_BinaryMover && (ent->teammaster == ent || !ent->teammaster) ) {
				trap_AdjustAreaPortalState( ent, (ent->moverState != MOVER_POS1) ? qtrue : qfalse );
			}
			restoredMovers++;
		}
		G_Printf( "be_migrate_load: restored %d/%d movers\n", restoredMovers, st.numMovers );
	}

	/* Restore complete match statsList and savedStatsList before linking clients */
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		level.clients[i].stats = NULL;
	}
	level.redPlayerWhoKilledBlueCarrierOfRedFlag = NULL;
	level.bluePlayerWhoKilledRedCarrierOfBlueFlag = NULL;
	BE_ClearStatsSubLists( &level.statsList );
	BE_ClearStatsSubLists( &level.savedStatsList );

	for ( i = 0; i < st.numStats && i < BE_MIGRATE_MAX_STATS; i++ ) {
		stats_t *dst = (stats_t *)ListAdd( &level.statsList, sizeof( stats_t ) );
		if ( dst ) {
			node_t savedNode = dst->node;
			*dst = st.statsList[i].data;
			dst->node = savedNode;
			memset( &dst->damageGivenList, 0, sizeof( dst->damageGivenList ) );
			memset( &dst->damageTakenList, 0, sizeof( dst->damageTakenList ) );
			memset( &dst->teammatePositioningList, 0, sizeof( dst->teammatePositioningList ) );
			dst->lastTickIngameTime = BE_ShiftTime( dst->lastTickIngameTime, dt );
			restoredStatsPtrs[i] = dst;
		}
	}
	if ( st.redFcKillerStatsIdx >= 0 && st.redFcKillerStatsIdx < st.numStats ) {
		level.redPlayerWhoKilledBlueCarrierOfRedFlag = restoredStatsPtrs[st.redFcKillerStatsIdx];
	}
	if ( st.blueFcKillerStatsIdx >= 0 && st.blueFcKillerStatsIdx < st.numStats ) {
		level.bluePlayerWhoKilledRedCarrierOfBlueFlag = restoredStatsPtrs[st.blueFcKillerStatsIdx];
	}

	for ( i = 0; i < st.numSavedStats && i < BE_MIGRATE_MAX_STATS; i++ ) {
		stats_t *dst = (stats_t *)ListAdd( &level.savedStatsList, sizeof( stats_t ) );
		if ( dst ) {
			node_t savedNode = dst->node;
			*dst = st.savedStatsList[i].data;
			dst->node = savedNode;
			memset( &dst->damageGivenList, 0, sizeof( dst->damageGivenList ) );
			memset( &dst->damageTakenList, 0, sizeof( dst->damageTakenList ) );
			memset( &dst->teammatePositioningList, 0, sizeof( dst->teammatePositioningList ) );
			dst->lastTickIngameTime = BE_ShiftTime( dst->lastTickIngameTime, dt );
		}
	}

	/* Restore pause-disconnected players list (so 999/disconnected players still restore on reconnect) */
	ListClear( &level.disconnectedPlayerList );
	for ( i = 0; i < st.numDisconnectedPlayers && i < BE_MIGRATE_MAX_DISCONN; i++ ) {
		const beMigrateDisconnected_t *in = &st.disconnectedPlayers[i];
		disconnectedPlayerData_t *dp = (disconnectedPlayerData_t *)ListAdd( &level.disconnectedPlayerList, sizeof( disconnectedPlayerData_t ) );
		if ( dp ) {
			node_t savedNode = dp->node;
			*dp = in->data;
			dp->node = savedNode;
			dp->onLiftDuringPause = (in->onLiftEntNum >= MAX_CLIENTS && in->onLiftEntNum < level.num_entities && g_entities[in->onLiftEntNum].inuse)
				? &g_entities[in->onLiftEntNum] : NULL;
			dp->bumpedByEnt = (in->bumpedByEntNum >= 0 && in->bumpedByEntNum < MAX_CLIENTS && g_entities[in->bumpedByEntNum].inuse)
				? &g_entities[in->bumpedByEntNum] : NULL;
			BE_ShiftPlayerStateTimers( &dp->ps, dt );
			dp->homingLockTime = BE_ShiftTime( dp->homingLockTime, dt );
			dp->saberKnockedTime = BE_ShiftTime( dp->saberKnockedTime, dt );
			dp->invulnerableTimer = BE_ShiftTime( dp->invulnerableTimer, dt );
			dp->airOutTime = BE_ShiftTime( dp->airOutTime, dt );
			for ( j = 0; j < MAX_CLIENTS; j++ ) {
				dp->lastAiredOtherClientTime[j] = BE_ShiftTime( dp->lastAiredOtherClientTime[j], dt );
			}
			dp->protsince = BE_ShiftTime( dp->protsince, dt );
			dp->pain_debounce_time = BE_ShiftTime( dp->pain_debounce_time, dt );
			dp->enterTime = BE_ShiftTime( dp->enterTime, dt );
			dp->lastreturnedflag = BE_ShiftTime( dp->lastreturnedflag, dt );
			dp->lasthurtcarrier = BE_ShiftTime( dp->lasthurtcarrier, dt );
			dp->lastfraggedcarrier = BE_ShiftTime( dp->lastfraggedcarrier, dt );
			dp->flagsinceStartTime = BE_ShiftTime( dp->flagsinceStartTime, dt );
			dp->grippedAnAbsorberTime = BE_ShiftTime( dp->grippedAnAbsorberTime, dt );
			dp->forcePowerSoundDebounce = BE_ShiftTime( dp->forcePowerSoundDebounce, dt );
			dp->drainDebuffTime = BE_ShiftTime( dp->drainDebuffTime, dt );
			dp->noLightningTime = BE_ShiftTime( dp->noLightningTime, dt );
			dp->respawnTime = BE_ShiftTime( dp->respawnTime, dt );
		}
	}

	memset( g_migrateClientPending, 0, sizeof( g_migrateClientPending ) );
	memset( g_migrateLiftGraceUntil, 0, sizeof( g_migrateLiftGraceUntil ) );
	g_migrateAnyArrived = qtrue;
	g_migrateFreezeDeadline = 0;

	/* Restore connected human clients */
	for ( i = 0; i < level.maxclients && i < MAX_CLIENTS; i++ ) {
		const beMigrateClient_t *mc = &st.clients[i];
		gentity_t *ent = &g_entities[i];
		gclient_t *cl = &level.clients[i];

		if ( !mc->valid || cl->pers.connected != CON_CONNECTED ) {
			continue;
		}

		/* Preserve freshly linked DB cache indices & pointers allocated on target */
		{
			int savedSessionCache = cl->sess.sessionCacheNum;
			int savedAccountCache = cl->sess.accountCacheNum;
			cl->sess = mc->sess;
			cl->sess.sessionCacheNum = savedSessionCache;
			cl->sess.accountCacheNum = savedAccountCache;
			/* Shift level.time-based session timers (inactivityTime & nameChangeTime use Unix epoch) */
			cl->sess.spectatorTime = BE_ShiftTime( cl->sess.spectatorTime, dt );
			cl->sess.updateUITime = BE_ShiftTime( cl->sess.updateUITime, dt );
		}

		/* Restore clientPersistant_t state */
		cl->pers.maxHealth = mc->maxHealth;
		cl->pers.enterTime = BE_ShiftTime( mc->enterTime, dt );
		cl->pers.teamState = mc->teamState;
		cl->pers.teamState.lasthurtcarrier = BE_ShiftTime( cl->pers.teamState.lasthurtcarrier, dt );
		cl->pers.teamState.lastreturnedflag = BE_ShiftTime( cl->pers.teamState.lastreturnedflag, dt );
		cl->pers.teamState.lastfraggedcarrier = BE_ShiftTime( cl->pers.teamState.lastfraggedcarrier, dt );
		if ( cl->pers.teamState.flagsince.startTime > 0 ) {
			cl->pers.teamState.flagsince.startTime += dt;
		}
		cl->pers.ready = mc->ready;
		cl->pers.readyTime = BE_ShiftTime( mc->readyTime, dt );
		cl->pers.teamInfo = mc->teamInfo;
		cl->pers.initialSpawn = mc->initialSpawn;
		cl->pers.voteCount = mc->voteCount;
		cl->pers.teamVoteCount = mc->teamVoteCount;
		cl->pers.protsince = BE_ShiftTime( mc->protsince, dt );
		cl->pers.ragesince = BE_ShiftTime( mc->ragesince, dt );
		cl->pers.fastcapTopSpeed = mc->fastcapTopSpeed;
		cl->pers.fastcapDisplacement = mc->fastcapDisplacement;
		cl->pers.fastcapDisplacementMs = mc->fastcapDisplacementMs;
		cl->pers.flagTakeTime = BE_ShiftTime( mc->flagTakeTime, dt );
		cl->pers.flagDebounceTime = BE_ShiftTime( mc->flagDebounceTime, dt );
		cl->pers.checkpointDebounceTime = BE_ShiftTime( mc->checkpointDebounceTime, dt );
		cl->pers.hasDoneSomething = mc->hasDoneSomething;
		cl->pers.lastInputLevelTime = BE_ShiftTime( mc->lastInputLevelTime, dt );
		cl->pers.lastMoveLevelTime = BE_ShiftTime( mc->lastMoveLevelTime, dt );
		cl->pers.lastSpawnTime = BE_ShiftTime( mc->lastSpawnTime, dt );
		cl->pers.lastForcedToSkTime = BE_ShiftTime( mc->lastForcedToSkTime, dt );
		VectorCopy( mc->lastKilledByEnemyLocation, cl->pers.lastKilledByEnemyLocation );
		cl->pers.lastKilledByEnemyTime = BE_ShiftTime( mc->lastKilledByEnemyTime, dt );
		cl->pers.killedAlliedFlagCarrier = mc->killedAlliedFlagCarrier;
		cl->pers.hasDied = mc->hasDied;
		cl->pers.diedInPit = mc->diedInPit;
		VectorCopy( mc->lastDeathLocation, cl->pers.lastDeathLocation );
		cl->pers.weaponLastDiedWith = mc->weaponLastDiedWith;
		for ( j = 0; j < MAX_CLIENTS; j++ ) {
			cl->pers.lastAiredOtherClientTime[j] = BE_ShiftTime( mc->lastAiredOtherClientTime[j], dt );
			cl->pers.lastAiredOtherClientMeansOfDeath[j] = mc->lastAiredOtherClientMeansOfDeath[j];
		}
		cl->pers.barredFromPugSelection = mc->barredFromPugSelection;
		cl->pers.permaBarredDeclaredPickable = mc->permaBarredDeclaredPickable;
		cl->pers.warnedLS = mc->warnedLS;
		cl->pers.fakeFallFadeToBlack = mc->fakeFallFadeToBlack;
		cl->pers.confirmedReading.didConfirm = mc->confirmedReadingDidConfirm;
		cl->pers.confirmedReading.tries = mc->confirmedReadingTries;
		cl->pers.buttonsPressedAtPauseStart = mc->buttonsPressedAtPauseStart;
		cl->pers.onLiftDuringPause = (mc->onLiftDuringPauseEntNum >= MAX_CLIENTS &&
			mc->onLiftDuringPauseEntNum < level.num_entities &&
			g_entities[mc->onLiftDuringPauseEntNum].inuse)
			? &g_entities[mc->onLiftDuringPauseEntNum] : NULL;

		cl->pers.cmd = mc->cmd;
		cl->teamTalk = ( mc->cmd.buttons & BUTTONS_TEAMTALK ) == BUTTONS_TEAMTALK ? qtrue : qfalse; // goes with the restored EF_TALK
		cl->lastRealCmdTime = level.time;
		cl->isLagging = qfalse;

		/* Restore gclient_t timers & gameplay state */
		cl->invulnerableTimer = BE_ShiftTime( mc->invulnerableTimer, dt );
		cl->airOutTime = BE_ShiftTime( mc->airOutTime, dt );
		cl->respawnTime = BE_ShiftTime( mc->respawnTime, dt );
		cl->saberKnockedTime = BE_ShiftTime( mc->saberKnockedTime, dt );
		cl->homingLockTime = BE_ShiftTime( mc->homingLockTime, dt );
		cl->homingLockTarget = (mc->homingLockTarget >= 0 && mc->homingLockTarget < MAX_CLIENTS && st.clients[mc->homingLockTarget].valid)
			? mc->homingLockTarget : ENTITYNUM_NONE;
		cl->forcePowerSoundDebounce = BE_ShiftTime( mc->forcePowerSoundDebounce, dt );
		cl->drainDebuffTime = BE_ShiftTime( mc->drainDebuffTime, dt );
		cl->noLightningTime = BE_ShiftTime( mc->noLightningTime, dt );
		cl->grippedAnAbsorberTime = BE_ShiftTime( mc->grippedAnAbsorberTime, dt );
		/* Relative to level.startTime (invariant across dt shift) */
		cl->rageRecoveryActiveUntil = mc->rageRecoveryActiveUntil;
		memcpy( cl->forcePowerActiveUntil, mc->forcePowerActiveUntil, sizeof( cl->forcePowerActiveUntil ) );
		cl->fakeForceAlignment = mc->fakeForceAlignment;
		cl->disarmed = mc->disarmed;
		cl->forcingDisarmedNoAttack = mc->forcingDisarmedNoAttack;
		cl->bumpedByEnt = (mc->bumpedByEntNum >= 0 && mc->bumpedByEntNum < MAX_CLIENTS && st.clients[mc->bumpedByEntNum].valid)
			? &g_entities[mc->bumpedByEntNum] : NULL;
		cl->goombaStomperPending = NULL;
		cl->goombaStomper = NULL;
		cl->sleptBy = NULL;
		cl->sleptDown = qfalse;
		cl->noclip = mc->noclip;
		cl->readyToExit = mc->readyToExit;
		cl->mGameFlags = mc->mGameFlags;
		cl->switchTeamTime = BE_ShiftTime( mc->switchTeamTime, dt );
		cl->switchDuelTeamTime = BE_ShiftTime( mc->switchDuelTeamTime, dt );
		cl->switchClassTime = BE_ShiftTime( mc->switchClassTime, dt );
		cl->lastCallvoteTime = BE_ShiftTime( mc->lastCallvoteTime, dt );
		cl->lastJoinedTime = BE_ShiftTime( mc->lastJoinedTime, dt );
		cl->lastKillTime = BE_ShiftTime( mc->lastKillTime, dt );
		cl->lastkilled_client = mc->lastkilled_client;
		cl->lasthurt_client = mc->lasthurt_client;
		cl->lasthurt_mod = mc->lasthurt_mod;
		cl->dangerTime = BE_ShiftTime( mc->dangerTime, dt );
		cl->timeResidual = BE_ShiftTime( mc->timeResidual, dt );
		cl->jetPackOn = mc->jetPackOn;
		cl->jetPackTime = BE_ShiftTime( mc->jetPackTime, dt );
		cl->jetPackToggleTime = BE_ShiftTime( mc->jetPackToggleTime, dt );
		cl->jetPackDebRecharge = BE_ShiftTime( mc->jetPackDebRecharge, dt );
		cl->jetPackDebReduce = BE_ShiftTime( mc->jetPackDebReduce, dt );
		cl->cloakToggleTime = BE_ShiftTime( mc->cloakToggleTime, dt );
		cl->cloakDebRecharge = BE_ShiftTime( mc->cloakDebRecharge, dt );
		cl->cloakDebReduce = BE_ShiftTime( mc->cloakDebReduce, dt );
		cl->usedWeapon = mc->usedWeapon;
		cl->jumpedOrCrouched = mc->jumpedOrCrouched;
		cl->usedForwardOrBackward = mc->usedForwardOrBackward;
		cl->runInvalid = mc->runInvalid;
		cl->lightningTickTime = BE_ShiftTime( mc->lightningTickTime, dt );
		cl->drainTickTime = BE_ShiftTime( mc->drainTickTime, dt );
		cl->lightningDmgResidual = mc->lightningDmgResidual;
		for ( j = 0; j < TICK_CLIENT_SLOTS; j++ ) {
			cl->tickDeadline[j] = BE_ShiftTime( mc->tickDeadline[j], dt );
		}

		/* Pause angle lock & LOS matrix on entity */
		ent->lockPauseAngles = mc->lockPauseAngles;
		VectorCopy( mc->pauseAngles, ent->pauseAngles );
		VectorCopy( mc->pauseViewAngles, ent->pauseViewAngles );
		memset( ent->hasLOS, 0, sizeof( ent->hasLOS ) );
		memcpy( ent->hasLOS, mc->hasLOS, sizeof( mc->hasLOS ) );
		ent->pain_debounce_time = BE_ShiftTime( mc->pain_debounce_time, dt );
		ent->watertype = mc->watertype;
		ent->waterlevel = mc->waterlevel;

		/* Ensure migrated human clients (especially NewMod clients whose auth != INVALID
		   causes ClientBegin to skip G_InitClientSession) have a valid session/account
		   before linking stats or running ClientUserinfoChanged. */
		if ( !cl->session
#ifdef NEWMOD_SUPPORT
			&& ( cl->sess.auth == INVALID || cl->sess.auth == AUTHENTICATED || mc->statsListIdx >= 0 )
#endif
		) {
			G_InitClientSession( cl );
			G_InitClientAccount( cl );
			G_InitClientRaceRecordsCache( cl );
			G_InitClientAimRecordsCache( cl );
		}

		if ( mc->statsListIdx >= 0 && mc->statsListIdx < st.numStats && restoredStatsPtrs[mc->statsListIdx] ) {
			cl->stats = restoredStatsPtrs[mc->statsListIdx];
			cl->stats->clientNum = i;
			if ( cl->session ) {
				cl->stats->sessionId = cl->session->id;
				cl->stats->accountId = cl->session->accountId;
			}
		} else if ( cl->session ) {
			InitClientStats( cl );
		}

#ifdef NEWMOD_SUPPORT
		if ( cl->sess.auth == CLANNOUNCE ) {
			cl->sess.clAnnounceSendTime = trap_Milliseconds();
		}
#endif

		ClientUserinfoChanged( i );

		if ( mc->sess.sessionTeam == TEAM_SPECTATOR ) {
			/* Spectators must NEVER be linked into the world (ClientSpawn intentionally
			   leaves them unlinked; linking a SPECTATOR_FOLLOW client while pm_type==PM_NORMAL
			   and r.contents==CONTENTS_BODY turns them into a visible solid ET_PLAYER clone
			   standing inside the player they are spectating!). */
			if ( mc->sess.spectatorState != SPECTATOR_FOLLOW ) {
				memcpy( cl->ps.persistant, mc->ps.persistant, sizeof( cl->ps.persistant ) );
			}
			cl->ps.persistant[PERS_TEAM] = TEAM_SPECTATOR;
			cl->ps.clientNum = i;
			cl->ps.pm_type = PM_SPECTATOR;
			cl->ps.eFlags &= ~EF_CONNECTION;
			VectorCopy( mc->ps.origin, cl->ps.origin );
			VectorCopy( mc->ps.origin, ent->r.currentOrigin );
			VectorCopy( mc->ps.origin, ent->s.pos.trBase );
			SetClientViewAngle( ent, (float *)mc->viewangles );
			cl->ps.commandTime = level.time;
			cl->ps.eFlags ^= EF_TELEPORT_BIT;
			ent->r.contents = 0;
			ent->takedamage = qfalse;
			BG_PlayerStateToEntityState( &cl->ps, &ent->s, qtrue );
			ent->s.number = i;
			trap_UnlinkEntity( ent );
			continue;
		}

		if ( mc->isDead && level.pause.state == PAUSE_NONE ) {
			/* Player was dead during unpaused cutover: preserve scores/persistant and let them spawn cleanly */
			memcpy( cl->ps.persistant, mc->ps.persistant, sizeof( cl->ps.persistant ) );
			cl->ps.persistant[PERS_SPAWN_COUNT] = mc->ps.persistant[PERS_SPAWN_COUNT] + 1;
			cl->ps.persistant[PERS_TEAM] = cl->sess.sessionTeam;
			cl->ps.eFlags &= ~EF_CONNECTION;
			continue;
		}

		/* Alive player (or dead player frozen during pause): restore exact live state */
		{
			int freshClientNum = cl->ps.clientNum;
			int freshSaberEntNum = cl->ps.saberEntityNum;
			int freshSaberStored = cl->saberStoredIndex;
			int oldTeleportBit = cl->ps.eFlags & EF_TELEPORT_BIT;
			qboolean someoneGrippingMe = qfalse;

			cl->ps = mc->ps;
			cl->ps.clientNum = freshClientNum;
			if ( mc->ps.saberEntityNum > 0 ) {
				cl->ps.saberEntityNum = freshSaberEntNum;
			} else {
				cl->ps.saberEntityNum = 0;
			}
			cl->saberStoredIndex = freshSaberStored;

			/* Clear transient non-client entity locks, thrown sabers, vehicles, and stale events */
			cl->ps.saberInFlight = qfalse;
			cl->ps.saberEntityState = 0;
			cl->ps.saberLockEnemy = ENTITYNUM_NONE;
			cl->ps.saberLockTime = 0;
			cl->ps.saberLockFrame = 0;
			cl->ps.m_iVehicleNum = 0;
			cl->ps.emplacedIndex = 0;
			cl->ps.externalEvent = 0;
			cl->ps.externalEventParm = 0;
			cl->ps.externalEventTime = 0;
			memset( cl->ps.fd.killSoundEntIndex, 0, sizeof( cl->ps.fd.killSoundEntIndex ) );

			/* Preserve active client-to-client force grip/drain if target slot is a migrated client */
			if ( cl->ps.fd.forceGripEntityNum < 0 || cl->ps.fd.forceGripEntityNum >= MAX_CLIENTS ||
				!st.clients[cl->ps.fd.forceGripEntityNum].valid ) {
				cl->ps.fd.forceGripEntityNum = ENTITYNUM_NONE;
			}
			for ( j = 0; j < MAX_CLIENTS; j++ ) {
				if ( st.clients[j].valid && st.clients[j].ps.fd.forceGripEntityNum == i ) {
					someoneGrippingMe = qtrue;
					break;
				}
			}
			if ( !someoneGrippingMe ) {
				cl->ps.fd.forceGripBeingGripped = 0;
				cl->ps.fd.forceGripCripple = 0;
			}
			if ( cl->ps.fd.forceDrainEntNum < 0 || cl->ps.fd.forceDrainEntNum >= MAX_CLIENTS ||
				!st.clients[cl->ps.fd.forceDrainEntNum].valid ) {
				cl->ps.fd.forceDrainEntNum = ENTITYNUM_NONE;
				cl->ps.fd.forceDrainTime = 0;
			}

			if ( cl->ps.groundEntityNum >= 0 && cl->ps.groundEntityNum < MAX_GENTITIES &&
				!g_entities[cl->ps.groundEntityNum].inuse ) {
				cl->ps.groundEntityNum = ENTITYNUM_NONE;
			}
			cl->ps.commandTime = level.time;

			BE_ShiftPlayerStateTimers( &cl->ps, dt );

			/* Flip teleport bit so cgame snaps cleanly without bogus lerp across cutover */
			cl->ps.eFlags &= ~EF_CONNECTION;
			cl->ps.eFlags &= ~EF_TALKHIDDEN; // set again at the end of the frame if this engine can hide it
			cl->ps.eFlags = (cl->ps.eFlags & ~EF_TELEPORT_BIT) | (oldTeleportBit ^ EF_TELEPORT_BIT);

			if ( mc->isDead ) {
				ent->health = mc->entHealth <= 0 ? mc->entHealth : 0;
				cl->ps.stats[STAT_HEALTH] = ent->health;
				ent->r.contents = CONTENTS_CORPSE;
				ent->takedamage = qfalse;
			} else {
				ent->health = mc->entHealth > 0 ? mc->entHealth : cl->ps.stats[STAT_HEALTH];
				cl->ps.stats[STAT_HEALTH] = ent->health;
				ent->r.contents = CONTENTS_BODY;
				ent->clipmask = MASK_PLAYERSOLID;
				ent->takedamage = qtrue;
				ent->r.svFlags &= ~SVF_NOCLIENT;
			}

			VectorCopy( cl->ps.origin, ent->r.currentOrigin );
			VectorCopy( cl->ps.origin, ent->s.pos.trBase );
			VectorCopy( cl->ps.origin, cl->oldOrigin );

			if ( level.pause.state != PAUSE_NONE && ent->lockPauseAngles && !IsRacerOrSpectator( ent ) ) {
				SetClientViewAngle( ent, ent->pauseViewAngles );
				VectorCopy( ent->pauseAngles, ent->s.angles );
			} else {
				SetClientViewAngle( ent, (float *)mc->viewangles );
				VectorCopy( mc->sAngles, ent->s.angles );
			}

			BG_PlayerStateToEntityState( &cl->ps, &ent->s, qtrue );
			if ( level.pause.state != PAUSE_NONE && ent->lockPauseAngles && !IsRacerOrSpectator( ent ) ) {
				VectorCopy( ent->pauseAngles, ent->s.angles );
			}
			ent->s.number = i;
			trap_LinkEntity( ent );
#ifdef NEWMOD_SUPPORT
			G_SpecBatch_Restored( i );
#endif

			/* If alive player is standing on (or slightly intersecting) a restored mover/lift,
			   nudge clear of any 1u rounding penetration and enable lift-unpause grace. */
			if ( !mc->isDead ) {
				gentity_t *liftEnt = cl->pers.onLiftDuringPause;
				if ( !liftEnt && cl->ps.groundEntityNum >= MAX_CLIENTS && cl->ps.groundEntityNum < level.num_entities &&
					g_entities[cl->ps.groundEntityNum].inuse &&
					g_entities[cl->ps.groundEntityNum].s.eType == ET_MOVER ) {
					liftEnt = &g_entities[cl->ps.groundEntityNum];
				}
				{
					gentity_t *blocker = G_TestEntityPosition( ent );
					if ( blocker && blocker->s.eType == ET_MOVER ) {
						float origZ = cl->ps.origin[2];
						qboolean cleared = qfalse;
						int k;
						if ( !liftEnt ) {
							liftEnt = blocker;
						}
						for ( k = 1; k <= 32; k++ ) {
							cl->ps.origin[2] = origZ + (float)k;
							if ( !G_TestEntityPosition( ent ) ) {
								VectorCopy( cl->ps.origin, ent->r.currentOrigin );
								VectorCopy( cl->ps.origin, ent->s.pos.trBase );
								VectorCopy( cl->ps.origin, cl->oldOrigin );
								BG_PlayerStateToEntityState( &cl->ps, &ent->s, qtrue );
								ent->s.number = i;
								trap_LinkEntity( ent );
								cleared = qtrue;
								break;
							}
						}
						if ( !cleared ) {
							cl->ps.origin[2] = origZ;
						}
					}
				}
				if ( liftEnt ) {
					cl->pers.onLiftDuringPause = liftEnt;
					if ( level.pause.state == PAUSE_NONE ) {
						g_migrateLiftGraceUntil[i] = level.time + BE_MIGRATE_FREEZE_MS + 1500;
					}
				}
			}
		}
	}

	/* Mark migrated human clients pending so movers hold position during Anycast cutover
	   until inbound packets resume (capped at BE_MIGRATE_FREEZE_MS). */
	for ( i = 0; i < level.maxclients && i < MAX_CLIENTS; i++ ) {
		const beMigrateClient_t *mc = &st.clients[i];
		gclient_t *cl = &level.clients[i];
		if ( mc->valid && cl->pers.connected == CON_CONNECTED ) {
			g_migrateClientPending[i] = qtrue;
			g_migrateAnyArrived = qfalse;
			g_migrateFreezeDeadline = level.time + BE_MIGRATE_FREEZE_MS;
		}
	}

	/* Second pass: refresh SPECTATOR_FOLLOW views, keep spectators unlinked,
	   sync race bitmasks, resend force timers, and handle intermission if active. */
	if ( level.intermissiontime > 0 ) {
		FindIntermissionPoint();
	}
	for ( i = 0; i < level.maxclients && i < MAX_CLIENTS; i++ ) {
		const beMigrateClient_t *mc = &st.clients[i];
		gentity_t *ent = &g_entities[i];
		gclient_t *cl = &level.clients[i];

		if ( !mc->valid || cl->pers.connected != CON_CONNECTED ) {
			continue;
		}
		if ( level.intermissiontime > 0 ) {
			MoveClientToIntermission( ent );
			cl->readyToExit = mc->readyToExit;
		} else if ( cl->sess.sessionTeam == TEAM_SPECTATOR ) {
			if ( cl->sess.spectatorState == SPECTATOR_FOLLOW ) {
				SpectatorClientEndFrame( ent );
			}
			ent->r.contents = 0;
			ent->takedamage = qfalse;
			ent->s.eType = ET_INVISIBLE;
			trap_UnlinkEntity( ent );
		} else {
			SendForceTimers( ent, NULL );
		}
		G_UpdateRaceBitMasks( cl );
		G_Printf( "be_migrate_load: slot %d team=%d spec=%d(%d) linked=%d eType=%d pm=%d lockPause=%d pos=(%.0f,%.0f,%.0f)\n",
			i, cl->sess.sessionTeam, cl->sess.spectatorState, cl->sess.spectatorClient,
			ent->r.linked ? 1 : 0, ent->s.eType, cl->ps.pm_type, ent->lockPauseAngles ? 1 : 0,
			cl->ps.origin[0], cl->ps.origin[1], cl->ps.origin[2] );
	}

	/* Restore CTF flag states (taken / dropped / at base) */
	if ( g_gametype.integer == GT_CTF || g_gametype.integer == GT_CTY ) {
		BE_RestoreFlag( TEAM_RED, "team_CTF_redflag", PW_REDFLAG, &st.redFlag, dt );
		BE_RestoreFlag( TEAM_BLUE, "team_CTF_blueflag", PW_BLUEFLAG, &st.blueFlag, dt );
	}

	/* Restore dropped powerups (e.g. Force Boon) */
	for ( i = 0; i < st.numDroppedPowerups && i < BE_MIGRATE_MAX_DROPPED; i++ ) {
		const beMigrateDroppedPowerup_t *dp = &st.droppedPowerups[i];
		gitem_t *item = BG_FindItemForPowerup( dp->powerupTag );
		if ( item ) {
			vec3_t origin, vel;
			gentity_t *dropped;
			VectorCopy( dp->origin, origin );
			VectorClear( vel );
			dropped = LaunchItem( item, origin, vel );
			if ( dropped ) {
				dropped->flags |= FL_DROPPED_ITEM;
				dropped->s.modelindex2 = 1;
				dropped->count = dp->count;
				VectorCopy( dp->angles, dropped->s.apos.trBase );
				dropped->s.pos = dp->sPos;
				if ( dropped->s.pos.trType != TR_STATIONARY ) {
					dropped->s.pos.trTime = BE_ShiftTime( dropped->s.pos.trTime, dt );
				}
				VectorCopy( dp->origin, dropped->r.currentOrigin );
				dropped->nextthink = level.time + (dp->remainingThinkMs > 500 ? dp->remainingThinkMs : 500);
				dropped->think = G_FreeEntity;
				trap_LinkEntity( dropped );
			}
		}
	}

	/* Restore picked-up map item respawn timers */
	for ( i = 0; i < st.numHiddenItems; i++ ) {
		const beMigrateItem_t *it = &st.hiddenItems[i];
		int e;
		for ( e = MAX_CLIENTS; e < level.num_entities; e++ ) {
			gentity_t *ent = &g_entities[e];
			vec3_t diff;
			if ( !ent->inuse || !ent->item || !ent->classname ) {
				continue;
			}
			if ( strcmp( ent->classname, it->classname ) != 0 ) {
				continue;
			}
			VectorSubtract( ent->s.origin, it->origin, diff );
			if ( VectorLengthSquared( diff ) < 16.0f ) {
				ent->r.svFlags |= SVF_NOCLIENT;
				ent->s.eFlags |= EF_NODRAW;
				ent->nextthink = level.time + (it->remainingRespawnMs > 100 ? it->remainingRespawnMs : 100);
				ent->think = RespawnItem;
				trap_UnlinkEntity( ent );
				break;
			}
		}
	}

	/* Sync HUD & vote configstrings */
	trap_SetConfigstring( CS_LEVEL_START_TIME, va( "%i", level.startTime ) );
	G_RestoreMatchInfo( st.matchInfoStart );
	trap_SetConfigstring( CS_WARMUP, level.warmupTime ? va( "%i", level.warmupTime ) : "" );
	trap_SetConfigstring( CS_INTERMISSION, level.intermissiontime > 0 ? "1" : "0" );
	if ( level.voteTime > 0 ) {
		trap_SetConfigstring( CS_VOTE_TIME, va( "%i", level.voteTime ) );
		trap_SetConfigstring( CS_VOTE_STRING, level.voteDisplayString );
		trap_SetConfigstring( CS_VOTE_YES, va( "%i", level.voteYes ) );
		trap_SetConfigstring( CS_VOTE_NO, va( "%i", level.voteNo ) );
	}
	for ( i = 0; i < 2; i++ ) {
		if ( level.teamVoteTime[i] > 0 ) {
			trap_SetConfigstring( CS_TEAMVOTE_TIME + i, va( "%i", level.teamVoteTime[i] ) );
			trap_SetConfigstring( CS_TEAMVOTE_STRING + i, level.teamVoteString[i] );
			trap_SetConfigstring( CS_TEAMVOTE_YES + i, va( "%i", level.teamVoteYes[i] ) );
			trap_SetConfigstring( CS_TEAMVOTE_NO + i, va( "%i", level.teamVoteNo[i] ) );
		}
	}
#ifdef NEWMOD_SUPPORT
	G_UpdateCustomVotesConfigstring();
#endif
	CalculateRanks();

	g_inMigrateImport = qfalse;
	g_lastRegionMigrateTime = level.time;

	G_Printf( "be_migrate_load: restored game state from %s (dt=%dms, live=%d, pause=%d, scores=%d-%d, stats=%d)\n",
		filename, dt, level.wasRestarted ? 1 : 0, level.pause.state,
		level.teamScores[TEAM_RED], level.teamScores[TEAM_BLUE], st.numStats );
	return qtrue;
}
