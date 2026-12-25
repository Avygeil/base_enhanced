#include <math.h>

#include "g_ctfpos.h"

#define NUM_REGIONS		5
#define NUM_FEATURES	15

// fitted on recorded pugs: bias, region shares, then log1p of the counts per 20 minutes in ctfPosSample_t order
static const float weights[3][NUM_FEATURES + 1] = {
	{ 3.71738f, 6.24729f, 5.76773f, -0.38696f, -25.08014f, -8.03028f, -0.36977f, -0.30402f, 0.15035f, 0.03724f, -0.54792f, 0.41162f, 0.07985f, -0.21046f, -0.05565f, -0.47371f }, // base
	{ -7.85376f, -0.74059f, 5.09769f, 0.20848f, 10.02156f, -0.71823f, 1.21028f, -0.66983f, -0.75412f, -0.87643f, 1.33376f, -0.30464f, 0.09097f, -0.41394f, -0.43228f, 1.02826f }, // chase
	{ 4.13638f, -5.50670f, -10.86542f, 0.17847f, 15.05858f, 8.74851f, -0.84051f, 0.97385f, 0.60377f, 0.83919f, -0.78584f, -0.10698f, -0.17082f, 0.62440f, 0.48793f, -0.55455f }, // offense
};

static int ScoreSample(const ctfPosSample_t *s, double logProb[3]) {
	const int counts[NUM_FEATURES - NUM_REGIONS] = {
		s->fcDamage, s->flagHoldSeconds, s->takes, s->defends, s->rets,
		s->energizedAlly, s->clearDamage, s->captures, s->assists, s->fcKills
	};
	double features[NUM_FEATURES], best, sum = 0;
	int i, p, regionTotal = 0;

	for (i = 0; i < NUM_REGIONS; i++) {
		features[i] = s->regionPercent[i] / 100.0;
		regionTotal += s->regionPercent[i];
	}
	if (s->durationMs <= 0 || regionTotal <= 0)
		return 0;
	for (i = 0; i < NUM_FEATURES - NUM_REGIONS; i++)
		features[NUM_REGIONS + i] = log(1.0 + (counts[i] > 0 ? counts[i] : 0) * 1200000.0 / s->durationMs);

	for (p = 0; p < 3; p++) {
		logProb[p] = weights[p][0];
		for (i = 0; i < NUM_FEATURES; i++)
			logProb[p] += weights[p][i + 1] * features[i];
	}
	best = logProb[0];
	for (p = 1; p < 3; p++)
		if (logProb[p] > best)
			best = logProb[p];
	for (p = 0; p < 3; p++)
		sum += exp(logProb[p] - best);
	for (p = 0; p < 3; p++)
		logProb[p] -= best + log(sum);
	return 1;
}

int CtfPos_Solve(const ctfPosSample_t samples[4], const int fixedPos[4], int pos[4], float sure[4]) {
	double logProb[4][3], splitScore[4][4], best = 0, total = 0, same[4] = { 0 };
	int base, chase, i, bestBase = -1, bestChase = -1;

	for (i = 0; i < 4; i++)
		if (!ScoreSample(&samples[i], logProb[i]))
			return 0;

#define SPLIT_POS(i, base, chase) ((i) == (base) ? 1 : (i) == (chase) ? 2 : 3)
#define FOR_EACH_SPLIT for (base = 0; base < 4; base++) for (chase = 0; chase < 4; chase++) if (base != chase)
	FOR_EACH_SPLIT {
		int allowed = 1;
		splitScore[base][chase] = 0;
		for (i = 0; i < 4; i++) {
			const int p = SPLIT_POS(i, base, chase);
			if (fixedPos[i] && fixedPos[i] != p)
				allowed = 0;
			splitScore[base][chase] += logProb[i][p - 1];
		}
		if (!allowed) {
			splitScore[base][chase] = -HUGE_VAL;
			continue;
		}
		if (bestBase == -1 || splitScore[base][chase] > best) {
			best = splitScore[base][chase];
			bestBase = base;
			bestChase = chase;
		}
	}
	if (bestBase == -1)
		return 0;

	FOR_EACH_SPLIT {
		const double prob = exp(splitScore[base][chase] - best);
		total += prob;
		for (i = 0; i < 4; i++)
			if (SPLIT_POS(i, base, chase) == SPLIT_POS(i, bestBase, bestChase))
				same[i] += prob;
	}
	for (i = 0; i < 4; i++) {
		pos[i] = SPLIT_POS(i, bestBase, bestChase);
		sure[i] = (float)(same[i] / total);
	}
	return 1;
}
