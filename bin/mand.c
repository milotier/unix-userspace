#include <stdio.h>
#include <math.h>

int
main(void)
{
	double cx, cy, zx, zy, tmp;
	int i;

	for (cy = 1.5; cy >= -1.5; cy -= 0.01) {
		for (cx = -3; cx <= 1; cx += 0.005) {
			zx = zy = 0;
			for (i = 0; i < 100 && zx < 10e200 && zy < 10e200; i++) {
				tmp = zx*zx - zy*zy + cx;
				zy = 2*zx*zy + cy;
				zx = tmp;
			}

			if (i == 100)
				printf("\x1b[40m \x1b[m");
			else if (i >= 30)
				printf("\x1b[41m \x1b[m");
			else if (i >= 20)
				printf("\x1b[44m \x1b[m");
			else if (i >= 10)
				printf("\x1b[46m \x1b[m");
			else
				printf("\x1b[43m \x1b[m");
			//printf("%f,%f: %f %f\n", cx, cy, zx, zy);
		}
		putchar('\n');
	}

	return 0;
}
