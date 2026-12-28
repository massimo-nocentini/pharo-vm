/* ptychild.c -- the programs that ptytest.c starts, where a shell would not
 * do.  Compiled without a sanitizer: its runtime handles signals and opens
 * files. */

#ifdef __linux__
# define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#ifdef __linux__
# include <sys/ptrace.h>
#endif
#include <termios.h>
#include <unistd.h>

static int
raw(int signals)
{
	struct termios t;

	if (tcgetattr(0, &t) != 0) {
		return -1;
	}
	t.c_iflag &= ~(tcflag_t)(ICRNL | IXON | ISTRIP | INLCR | IGNCR);
	t.c_oflag &= ~(tcflag_t)OPOST;
	t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | (signals ? 0 : ISIG));
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	return tcsetattr(0, TCSANOW, &t);
}

static void
say(const char *s)
{
	if (write(1, s, strlen(s)) < 0) {
		exit(100);
	}
}

/* What a program finds: the arguments are the directory, the size, and the
 * value of a variable */
static int
inspect(char **argv)
{
	char text[200], cwd[1000];
	struct sigaction action;
	struct winsize size = { 0 };
	struct termios modes;
	sigset_t blocked;
	int i, bad = 0, columns = atoi(argv[1]), rows = atoi(argv[2]);

#define EXPECT(c) do { if (!(c)) { snprintf(text, sizeof text, "no: %s\r\n", #c); say(text); bad = 1; } } while (0)
	for (i = 1; i < NSIG; i++) {
		if (sigaction(i, NULL, &action) == 0 && action.sa_handler != SIG_DFL) {
			snprintf(text, sizeof text, "signal %d is not default\r\n", i);
			say(text);
			bad = 1;
		}
	}
	sigprocmask(SIG_BLOCK, NULL, &blocked);
	for (i = 1; i < NSIG; i++) {
		EXPECT(sigismember(&blocked, i) != 1);
	}
	for (i = 3; i < 1024; i++) {
		if (fcntl(i, F_GETFD) != -1) {
			snprintf(text, sizeof text, "descriptor %d is open\r\n", i);
			say(text);
			bad = 1;
		}
	}
	EXPECT(isatty(0) && isatty(1) && isatty(2));
	EXPECT((fcntl(0, F_GETFL) & O_ACCMODE) == O_RDWR && (fcntl(0, F_GETFL) & O_NONBLOCK) == 0);
	EXPECT(getsid(0) == getpid() && getpgrp() == getpid());
	EXPECT(tcgetpgrp(0) == getpid());
	EXPECT(open("/dev/tty", O_RDWR) != -1);
	EXPECT(getcwd(cwd, sizeof cwd) != NULL && strcmp(cwd, argv[0]) == 0);
	EXPECT(ioctl(0, TIOCGWINSZ, &size) == 0 && size.ws_col == columns && size.ws_row == rows);
	EXPECT(size.ws_xpixel == 65535 && size.ws_ypixel == rows * 16);
	EXPECT(tcgetattr(0, &modes) == 0 && (modes.c_iflag & IUTF8) != 0);
	EXPECT(getenv("FOO") != NULL && strcmp(getenv("FOO"), argv[3]) == 0);
	EXPECT(getenv("HOME") == NULL);
	say(bad ? "inspected: bad" : "inspected: good");
	return bad;
}

/* Reads n bytes of a pattern late, asks for the cursor in between, and then
 * takes the reply: it must come after the pattern, not inside it */
static int
late(long n)
{
	static unsigned char buffer[1 << 16];
	char text[100];
	long at = 0, wrong = 0;
	size_t replied = 0;

	raw(0);
	say("go");
	usleep(300000);
	while (at < n || replied < 6) {
		ssize_t k = read(0, buffer, at == 0 ? 1000 : sizeof buffer), i;

		if (k <= 0) {
			break;
		}
		if (at == 0) {
			say("\033[H\033[6n");
		}
		for (i = 0; i < k; i++, at++) {
			if (at < n) {
				wrong += buffer[i] != at % 251;
			} else {
				wrong += replied >= 6 || buffer[i] != (unsigned char)"\033[1;1R"[replied];
				replied++;
			}
		}
	}
	snprintf(text, sizeof text, "read %ld, wrong %ld", at, wrong);
	say(text);
	return 0;
}

/* Reads n bytes and writes them in hexadecimal */
static int
hex(int n)
{
	unsigned char c;
	char text[4];

	raw(0);
	say("go ");
	while (n-- > 0 && read(0, &c, 1) == 1) {
		snprintf(text, sizeof text, "%02x", c);
		say(text);
	}
	return 0;
}

/* Closes its terminal, and opens it again after a while */
static int
again(void)
{
	int fd;

	say("one ");
	close(0);
	close(1);
	close(2);
	usleep(300000);
	fd = open("/dev/tty", O_RDWR);
	if (fd != 0 || dup(0) != 1) {
		return 1;
	}
	say("two");
	usleep(200000);
	return 6;
}

static volatile sig_atomic_t resized;

static void
onResize(int signal)
{
	(void)signal;
	resized = 1;
}

static int
winch(void)
{
	struct winsize size = { 0 };
	struct sigaction action = { .sa_handler = onResize };
	char text[100];

	sigaction(SIGWINCH, &action, NULL);
	say("go ");
	while (!resized) {
		usleep(1000);
	}
	ioctl(0, TIOCGWINSZ, &size);
	snprintf(text, sizeof text, "%d %d %d %d", size.ws_col, size.ws_row, size.ws_xpixel, size.ws_ypixel);
	say(text);
	return 4;
}

/* Does not end when its terminal does */
static int
stubborn(void)
{
	signal(SIGHUP, SIG_IGN);
	signal(SIGTERM, SIG_IGN);
	say("go");
	for (;;) {
		pause();
	}
	return 0;	/* (gcc wants it) */
}

#ifdef __linux__
/* Asks to be traced by its parent, as programs do that want no debugger: each
 * signal stops it then, until the parent lets it go on */
static int
traced(void)
{
	say("go");
	ptrace(PTRACE_TRACEME, 0, NULL, NULL);
	raise(SIGUSR1);
	return 7;
}
#endif

/* Writes one of the patterns below for ever, pieces of piece bytes at a time */
static int
flood(const char *pattern, size_t size, size_t piece)
{
	static char buffer[1 << 16];
	size_t n = 0, at, k;

	while (n + size <= sizeof buffer) {
		memcpy(buffer + n, pattern, size);
		n += size;
	}
	for (at = 0;; at = at + k >= n ? 0 : at + k) {
		ssize_t written;

		k = piece < n - at ? piece : n - at;
		written = write(1, buffer + at, k);
		if (written < 0) {
			return 1;
		}
		k = (size_t)written;
	}
}

/* A letter with n accents, for ever */
static int
accents(size_t n)
{
	char *pattern = malloc(1 + 2 * n);
	size_t i;

	pattern[0] = 'e';
	for (i = 0; i < n; i++) {
		memcpy(pattern + 1 + 2 * i, "\xcc\x81", 2);
	}
	return flood(pattern, 1 + 2 * n, 1 << 16);
}

/* A screen full of clusters, and line feeds between margins, which copy it */
static int
lines(int columns, int rows)
{
	size_t n = 0, size = (size_t)columns * (size_t)rows * 3 + (size_t)rows + 200;
	char *screen = malloc(size);
	int i;

	n += (size_t)sprintf(screen, "\033[?69l\033[H");
	for (i = 0; i < columns * rows; i++) {
		memcpy(screen + n, "e\xcc\x81", 3);
		n += 3;
	}
	n += (size_t)sprintf(screen + n, "\033[?69h\033[2;%ds\033[%d;2H", columns, rows);
	memset(screen + n, '\n', (size_t)rows);
	n += (size_t)rows;
	for (i = 0;;) {
		ssize_t written = write(1, screen + i, n - (size_t)i);

		if (written < 0) {
			return 1;
		}
		i += (int)written;
		if ((size_t)i == n) {
			i = 0;
		}
	}
}

int
main(int argc, char **argv)
{
	const char *what = argc > 1 ? argv[1] : "";

	if (strcmp(what, "inspect") == 0 && argc == 6) {
		return inspect(argv + 2);
	} else if (strcmp(what, "late") == 0) {
		return late(atol(argv[2]));
	} else if (strcmp(what, "hex") == 0) {
		return hex(atoi(argv[2]));
	} else if (strcmp(what, "again") == 0) {
		return again();
	} else if (strcmp(what, "winch") == 0) {
		return winch();
	} else if (strcmp(what, "stubborn") == 0) {
		return stubborn();
#ifdef __linux__
	} else if (strcmp(what, "traced") == 0) {
		return traced();
#endif
	} else if (strcmp(what, "accents") == 0) {
		return accents((size_t)atol(argv[2]));
	} else if (strcmp(what, "lines") == 0) {
		return lines(atoi(argv[2]), atoi(argv[3]));
#define FLOOD(name, pattern, piece) } else if (strcmp(what, name) == 0) { return flood(pattern, sizeof pattern - 1, piece)
	FLOOD("colours", "\033[41m\033[2J\033[H\033[42mx\033[K", 1 << 16);
	FLOOD("two", "\033[41m\033[2J\033[H\033[42mx\033[K", 2);
	FLOOD("repeat", "a\033[65535b", 1 << 16);
	FLOOD("reset", "\033c", 1 << 16);
	FLOOD("columns", "\033[?40h\033[?3h\033[?3l", 1 << 16);
	FLOOD("queries", "\033[6n\033[c", 1 << 16);
	FLOOD("family", "\033[?2027h\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa8\xe2\x80\x8d", 1 << 16);
	} else if (strcmp(what, "rawqueries") == 0) {
		raw(1);
		return flood("\033[6n\033[c", 7, 1 << 16);
	}
	return 99;
}
