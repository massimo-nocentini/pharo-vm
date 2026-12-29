/* pollhost.h -- a stand-in for the VM's aio and its semaphores, for
 * ptytest.c and gluetest.c: the same rules (docs/PluginServices.md), over
 * poll(2).  What aio would only log is a mistake here, which is counted and
 * printed: to arm or disable a descriptor that is not enabled, to enable one
 * twice, to close one before it is disabled. */

#ifndef GV_POLLHOST_H
#define GV_POLLHOST_H

typedef void (*PollHandler)(int fd, void *data);

enum { POLLHOST_READ = 1, POLLHOST_WRITE = 2 };

void pollhost_enable(int fd, void *data);
void pollhost_arm(int fd, PollHandler handler, int directions);
void pollhost_disable(int fd);

/* After a fork on macOS, where a kqueue is not inherited: nothing is enabled */
void pollhost_forget(void);

/* Waits at most ms for an armed descriptor and calls the handlers of those
 * that are ready: answers how many it called */
int pollhost_run(int ms);

/* Calls the handlers of all that are armed, ready or not */
void pollhost_pretend(void);

/* How many descriptors are enabled, and how many mistakes there were */
int pollhost_enabled(void);
int pollhost_mistakes(void);

#define POLLHOST_SEMAPHORES 100000

void pollhost_signal(long semaphore);
/* The signals of a semaphore since it was asked last */
int pollhost_signals(long semaphore);
/* Runs until there is one, or ms are over: answers whether there was */
int pollhost_wait(long semaphore, int ms);

#endif /* GV_POLLHOST_H */
