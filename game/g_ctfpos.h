#ifndef G_CTFPOS_H
#define G_CTFPOS_H

/*
works out who played base, chase and offense on a 4v4 ctf team from the stats of a whole pug.
pure functions of their arguments. positions are ctfPosition_t values: 1 base, 2 chase, 3 offense
*/

typedef struct {
	int		durationMs;
	int		regionPercent[5];	// ctfRegion_t order
	int		fcDamage;
	int		flagHoldSeconds;
	int		takes;
	int		defends;
	int		rets;
	int		energizedAlly;
	int		clearDamage;
	int		captures;
	int		assists;
	int		fcKills;
} ctfPosSample_t;

/*
picks the most likely base/chase/offense/offense split for four teammates. nonzero entries of fixedPos are kept.
sure[i] is the probability of pos[i]. returns 0 if fixedPos allows no split or a sample is empty
*/
int CtfPos_Solve(const ctfPosSample_t samples[4], const int fixedPos[4], int pos[4], float sure[4]);

#endif
