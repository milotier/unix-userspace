#include <stdio.h>
#include <termios.h>
#include <unistd.h>
#include "../util.h"

#define MAP_WIDTH 80
#define MAP_HEIGHT 21
struct level {
	char tiles[MAP_WIDTH][MAP_HEIGHT];
};

#define MAX_CREATURES 1000

struct creature {
	char x, y, z;
};

#define NUM_LEVELS 10
struct game {
	struct level levels[NUM_LEVELS];
	struct creature creatures[MAX_CREATURES];
};

void gen_map(unsigned int seed, struct level levels[NUM_LEVELS]) {
}

void draw_game(struct game *game) {
}

int main(int argc, char **argv) {
	static struct termios prev_termios;

	argv0 = argv[0];

	if (tcgetattr(0, &prev_termios) < 0)
		eprintf("failed to get terminal attributes:");
	struct termios new_termios = prev_termios;
	new_termios.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
	new_termios.c_oflag &= ~OPOST;
	new_termios.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
	new_termios.c_cflag &= ~(CSIZE | PARENB);
	new_termios.c_cflag |= CS8;
	new_termios.c_cc[VMIN] = 1;
	if (tcsetattr(0, TCSANOW, &new_termios) < 0)
		wprintf("failed to set terminal attributes:");

	if (tcsetattr(0, TCSANOW, &prev_termios) < 0)
		wprintf("failed to reset terminal attributes:");
}
