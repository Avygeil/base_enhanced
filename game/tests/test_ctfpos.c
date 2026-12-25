// host driver for g_ctfpos: reads four samples (16 ints each) and four fixed positions per case
#include <stdio.h>

#include "g_ctfpos.h"

int main(void) {
	ctfPosSample_t s[4];
	int fixed[4], pos[4], i;
	float sure[4];

	for (;;) {
		for (i = 0; i < 4; i++)
			if (scanf("%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d", &s[i].durationMs, &s[i].regionPercent[0],
				&s[i].regionPercent[1], &s[i].regionPercent[2], &s[i].regionPercent[3], &s[i].regionPercent[4],
				&s[i].fcDamage, &s[i].flagHoldSeconds, &s[i].takes, &s[i].defends, &s[i].rets, &s[i].energizedAlly,
				&s[i].clearDamage, &s[i].captures, &s[i].assists, &s[i].fcKills) != 16)
				return 0;
		if (scanf("%d %d %d %d", &fixed[0], &fixed[1], &fixed[2], &fixed[3]) != 4)
			return 1;
		if (!CtfPos_Solve(s, fixed, pos, sure))
			printf("0 0 0 0 0 0 0 0\n");
		else
			printf("%d %d %d %d %.4f %.4f %.4f %.4f\n", pos[0], pos[1], pos[2], pos[3], sure[0], sure[1], sure[2], sure[3]);
	}
}
