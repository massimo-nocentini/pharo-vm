/* gvSpawn.c -- how the GhosttyPlugin's engine starts a program on a new
 * pseudo-terminal, and the few calls that differ between Linux and macOS.
 *
 * On Linux posix_spawn and not fork: it does not copy the page tables of the VM (0.6 ms
 * against 68 with a heap of 3 GB) nor run handlers of pthread_atfork, and it
 * answers the errno of the exec.  (On macOS a fork cannot be spared, see
 * spawnOn.)  It returns when the program runs, so opening
 * the directory or the program can block, without a bound, on a file system
 * that does not answer.  So can gvSetSize, and the close of the master, when
 * a program has asked its terminal for something (its size, or bytes) into
 * memory that is a page of a file there.  Nothing else here waits.
 */

#ifdef __linux__
# define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#ifdef __linux__
# include <spawn.h>
# include <sys/syscall.h>
#else
# include <libproc.h>
# include <sys/event.h>
#endif

#include "gvEngine.h"

#define NAME_SIZE 128

GV_API int
gvSetSize(int fd, int columns, int rows, int pixelWidth, int pixelHeight)
{
	struct winsize size = {
		.ws_row = (unsigned short)rows, .ws_col = (unsigned short)columns,
		.ws_xpixel = (unsigned short)(pixelWidth > UINT16_MAX ? UINT16_MAX : pixelWidth),
		.ws_ypixel = (unsigned short)(pixelHeight > UINT16_MAX ? UINT16_MAX : pixelHeight)
	};

	return ioctl(fd, TIOCSWINSZ, &size) == 0 ? 0 : -errno;
}

GV_API void
gvForgetTraffic(int master)
{
	tcflush(master, TCIOFLUSH);
#ifdef TIOCGPTPEER
	{	/* On Linux that spares the 4 KB of input which the slave has
		 * taken, and only the slave forgets them.  (They stay when it
		 * cannot be opened: before Linux 4.13, or when a program has
		 * asked to be the only one that opens it.) */
		const int slave = ioctl(master, TIOCGPTPEER, O_RDWR | O_NOCTTY | O_CLOEXEC);

		if (slave != -1) {
			tcflush(slave, TCIFLUSH);
			close(slave);
		}
	}
#endif
}

/* The master, and the slave's name; or -1 with errno */
static int
openMaster(char *name)
{
#ifdef __APPLE__
	const int master = posix_openpt(O_RDWR | O_NOCTTY);	/* (it takes no other flag) */
	const char *slave;
#else
	const int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
#endif
	int code;

	if (master == -1) {
		return -1;
	}
	if (fcntl(master, F_SETFD, FD_CLOEXEC) == 0 && fcntl(master, F_SETFL, O_RDWR | O_NONBLOCK) == 0
	    && grantpt(master) == 0 && unlockpt(master) == 0) {
#ifdef __APPLE__
		slave = ptsname(master);
		errno = slave == NULL ? ENOTTY : ERANGE;
		if (slave != NULL && strlen(slave) < NAME_SIZE) {
			strcpy(name, slave);
			return master;
		}
#else
		if ((errno = ptsname_r(master, name, NAME_SIZE)) == 0) {
			return master;
		}
#endif
	}
	code = errno;
	close(master);
	errno = code;
	return -1;
}

/* The slave with its size, taking UTF-8 (so that the kernel erases whole
 * characters); or -1 with errno.  On macOS the master answers ENOTTY to both
 * before the slave was opened, and forgets them when it is closed again: so
 * the caller keeps it open until the program has it. */
static int
openSlave(const char *name, const gvProgram *program)
{
	const int slave = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
	struct termios modes;
	int code;

	if (slave == -1) {
		return -1;
	}
	code = -gvSetSize(slave, program->columns, program->rows, program->pixelWidth, program->pixelHeight);
#ifdef IUTF8
	if (code == 0 && tcgetattr(slave, &modes) == 0) {
		modes.c_iflag |= IUTF8;
		tcsetattr(slave, TCSANOW, &modes);
	}
#endif
	if (code != 0) {
		close(slave);
		errno = code;
		return -1;
	}
	return slave;
}

static char *
copyString(const uint8_t *bytes, size_t size)
{
	char *copy = malloc(size + 1);

	if (copy != NULL) {
		memcpy(copy, bytes, size);
		copy[size] = 0;
	}
	return copy;
}

/* The strings of a block, which each end with a 0, as argv wants them */
static char **
stringsOf(const uint8_t *block, size_t size)
{
	size_t n = 0, i;
	char **strings, *p = (char *)(uintptr_t)block;

	for (i = 0; i < size; i++) {
		n += block[i] == 0;
	}
	if ((strings = malloc((n + 1) * sizeof *strings)) == NULL) {
		return NULL;
	}
	for (i = 0; i < n; i++) {
		strings[i] = p;
		p += strlen(p) + 1;
	}
	strings[n] = NULL;
	return strings;
}

#ifdef __APPLE__
/* In the child of a fork, so only calls that are allowed there: becomes the
 * program, with the slave as its terminal and nothing else of ours.  Answers
 * an errno, if it answers. */
static int
become(int slave, int directory, const char *path, char **arguments, char **environment, struct proc_fdinfo *files, int size)
{
	const struct sigaction standard = { .sa_handler = SIG_DFL };
	sigset_t none;
	int i, n;

	/* as login_tty; the directory first: it may be one of 0 to 2 */
	if (setsid() == -1 || ioctl(slave, TIOCSCTTY, 0) == -1 || fchdir(directory) == -1
	    || dup2(slave, 0) == -1 || dup2(slave, 1) == -1 || dup2(slave, 2) == -1) {
		return errno;
	}
	n = size == 0 ? 0 : proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, files, size);
	if (n > 0 && n < size) {
		for (i = 0; i < n / (int)sizeof *files; i++) {
			fcntl(files[i].proc_fd, F_SETFD, FD_CLOEXEC);
		}
	} else {	/* (they are not known, or not all) */
		for (i = 3, n = getdtablesize(); i < n; i++) {
			fcntl(i, F_SETFD, FD_CLOEXEC);
		}
	}
	for (i = 0; i < 3; i++) {
		fcntl(i, F_SETFD, 0);
	}
	for (i = 1; i < NSIG; i++) {
		sigaction(i, &standard, NULL);
	}
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	execve(path, arguments, environment);
	return errno;
}

/* 0 or an errno; *noMemory when it is ours that there is none.
 *
 * A fork: on macOS a terminal that posix_spawn opens for a child does not
 * become its controlling one, although the child leads a new session, and then
 * Ctrl-C, a new size and a hangup reach nobody.  The errno of the child comes
 * back through a pipe that the exec closes. */
static int
spawnOn(int slave, int directory, const char *path, char **arguments, char **environment, int *pid, int *noMemory)
{
	struct proc_fdinfo *files;
	int report[2], end, code = 0, size;
	sigset_t all, old;
	ssize_t n;
	pid_t child;

	/* room for the descriptors, and for some that other threads open now */
	size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, NULL, 0);
	size = (size > 0 ? size : 0) + 64 * (int)sizeof *files;
	*noMemory = (files = malloc((size_t)size)) == NULL;
	if (*noMemory) {
		return ENOMEM;
	}
	if (pipe(report) == -1) {
		code = errno;
		free(files);
		return code;
	}
	/* (not one of 0 to 2, which become the terminal) */
	end = fcntl(report[1], F_DUPFD_CLOEXEC, 3);
	code = errno;
	close(report[1]);
	if (end == -1) {
		close(report[0]);
		free(files);
		return code;
	}
	fcntl(report[0], F_SETFD, FD_CLOEXEC);
	/* no handler of the VM runs in the child */
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);
	child = fork();
	if (child == 0) {
		code = become(slave, directory, path, arguments, environment, files, size);
		while (write(end, &code, sizeof code) == -1 && errno == EINTR) {
		}
		_exit(127);
	}
	code = child == -1 ? errno : 0;
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	close(end);
	if (child != -1) {
		do {
			n = read(report[0], &code, sizeof code);
		} while (n == -1 && errno == EINTR);
		if (n != (ssize_t)sizeof code) {
			code = 0;	/* the program runs */
			*pid = (int)child;
		} else {
			while (waitpid(child, NULL, 0) == -1 && errno == EINTR) {
			}
		}
	}
	close(report[0]);
	free(files);
	return code;
}
#else
/* 0 or an errno; *noMemory when the lists of posix_spawn had none */
static int
spawnOn(const char *slave, int directory, const char *path, char **arguments, char **environment, int *pid, int *noMemory)
{
	posix_spawnattr_t attributes;
	posix_spawn_file_actions_t actions;
	sigset_t all, none;
	const short flags = POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
	pid_t child = 0;
	int code;

	*noMemory = 1;
	if ((code = posix_spawnattr_init(&attributes)) != 0) {
		return code;
	}
	if ((code = posix_spawn_file_actions_init(&actions)) != 0) {
		posix_spawnattr_destroy(&attributes);
		return code;
	}
	sigfillset(&all);
	sigemptyset(&none);
	/* the leader of a new session: the terminal that it opens first, by its
	 * name, becomes the controlling one.  The directory before that: it may
	 * be one of 0 to 2 */
	if ((code = posix_spawnattr_setflags(&attributes, flags)) == 0
	    && (code = posix_spawnattr_setsigdefault(&attributes, &all)) == 0
	    && (code = posix_spawnattr_setsigmask(&attributes, &none)) == 0
	    && (code = posix_spawn_file_actions_addfchdir_np(&actions, directory)) == 0
	    && (code = posix_spawn_file_actions_addopen(&actions, 0, slave, O_RDWR, 0)) == 0
	    && (code = posix_spawn_file_actions_adddup2(&actions, 0, 1)) == 0
	    && (code = posix_spawn_file_actions_adddup2(&actions, 0, 2)) == 0
	    && (code = posix_spawn_file_actions_addclosefrom_np(&actions, 3)) == 0) {
		*noMemory = 0;
		code = posix_spawn(&child, path, &actions, &attributes, arguments, environment);
	}
	posix_spawn_file_actions_destroy(&actions);
	posix_spawnattr_destroy(&attributes);
	*pid = (int)child;
	return code;
}
#endif

static int
failure(int stage, int code)
{
	return -(stage << 16 | (code & 0xFFFF));
}

GV_API int
gvSpawn(const gvProgram *program, int *master, int *pid)
{
	char name[NAME_SIZE];
	char *path = copyString(program->path, program->pathSize);
	char *directory = copyString(program->directory, program->directorySize);
	char **arguments = stringsOf(program->arguments, program->argumentsSize);
	char **environment = stringsOf(program->environment, program->environmentSize);
	int slave = -1, start = -1, answer = 0, code, noMemory;

	*master = -1;
	if (path == NULL || directory == NULL || arguments == NULL || environment == NULL) {
		answer = GV_E_NOMEM;
	} else if ((*master = openMaster(name)) == -1 || (slave = openSlave(name, program)) == -1) {
		answer = failure(GV_STAGE_PTY, errno);
	} else {
		/* here, and not in the child: else a missing directory looks as a missing program */
		do {
			start = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		} while (start == -1 && errno == EINTR);
		if (start == -1) {
			answer = failure(GV_STAGE_DIRECTORY, errno);
		} else if ((code = spawnOn(
#ifdef __APPLE__
		    slave,
#else
		    name,
#endif
		    start, path, arguments, environment, pid, &noMemory)) != 0) {
			answer = noMemory ? GV_E_NOMEM : failure(GV_STAGE_PROGRAM, code);
		}
	}
	if (start != -1) {
		close(start);
	}
	if (slave != -1) {
		close(slave);
	}
	if (answer != 0 && *master != -1) {
		close(*master);
		*master = -1;
	}
	free(environment);
	free(arguments);
	free(directory);
	free(path);
	return answer;
}


/*** The end of a child, and signals ***/

#ifdef __linux__
/* (older headers do not name them; the numbers are the same on every CPU) */
# ifndef SYS_pidfd_open
#  define SYS_pidfd_open 434
# endif
# ifndef SYS_pidfd_send_signal
#  define SYS_pidfd_send_signal 424
# endif
#endif

GV_API int
gvExitDescriptor(int pid)
{
	/* (for the tests of the way without one, and for a system that has it broken) */
	if (getenv("PHARO_GHOSTTY_NO_PIDFD") != NULL) {
		return -1;
	}
#ifdef __linux__
	return (int)syscall(SYS_pidfd_open, pid, 0);	/* (close-on-exec by itself; Linux 5.3) */
#else
	{
		const int queue = kqueue();
		struct kevent event;

		if (queue == -1) {
			return -1;
		}
		EV_SET(&event, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
		if (fcntl(queue, F_SETFD, FD_CLOEXEC) == -1 || kevent(queue, &event, 1, NULL, 0, NULL) == -1) {
			close(queue);
			return -1;
		}
		return queue;
	}
#endif
}

GV_API int
gvSendSignal(int pid, int exitDescriptor, int number)
{
#ifdef __linux__
	if (exitDescriptor != -1) {
		return syscall(SYS_pidfd_send_signal, exitDescriptor, number, NULL, 0) == 0 ? 0 : -errno;
	}
#else
	(void)exitDescriptor;
#endif
	return kill((pid_t)pid, number) == 0 ? 0 : -errno;
}
