/*
 * I am a new implementation of AIO using kqueue for OSX
 *
 * This version is supposed to work correctly with pipes and also
 * it is supposed to be faster and cheaper.
 *
 * Sometimes... I think it is too good to be true...
 *
 */

#include "pharovm/debug.h"
#include "pharovm/semaphores/platformSemaphore.h"
#include "aio.h"
#include "memoryFence.h"
#include "aio.h"

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/event.h>
#include <sys/time.h>
#include <errno.h>

#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>


#ifndef NULL
# define NULL	0
#endif

#ifndef true
# define true	1
#endif

#ifndef false
# define false	0
#endif


#define INCOMING_EVENTS_SIZE	50

/*
 * EVFILT_EXCEPT (out-of-band / exceptional-condition readiness) is a macOS
 * kqueue extension. FreeBSD's kqueue has no equivalent filter; there OOB data
 * is surfaced through EVFILT_READ. When the filter is unavailable we compile
 * the exception path out so this same kqueue implementation builds on every
 * kqueue-based platform (macOS and FreeBSD).
 */
#ifdef EVFILT_EXCEPT
# define AIO_HAS_EVFILT_EXCEPT 1
#else
# define AIO_HAS_EVFILT_EXCEPT 0
#endif

/*
 * This is the struct that I am keeping for the registered FD
 */
typedef struct _AioOSXDescriptor {

	sqInt fd;
	void* clientData;
	aioHandler readHandlerFn;
	aioHandler writeHandlerFn;
	struct _AioOSXDescriptor* next;

} AioOSXDescriptor;

/*
 * I have to keep a list of the registered FDs as the operations are divided in two functions
 * I only need to use the aioHandle, but I need information from the aioEnable
 */
AioOSXDescriptor* descriptorList = NULL;

/*
 * A handler may disable its own descriptor, or another one, while aio_handle_events
 * dispatches, and a later event of
 * the same batch can still name that descriptor in its udata: kqueue reports the read
 * and the write readiness of a descriptor as two events. So during a dispatch a
 * removed descriptor is not freed: it is parked in this list, with fd -1 and no
 * handlers, and freed once the outermost dispatch is over.
 */
static AioOSXDescriptor* retiredDescriptors = NULL;
static int dispatchDepth = 0;

/*
 * I can access the elements in the list
 */
AioOSXDescriptor* AioOSXDescriptor_find(sqInt fd);
void AioOSXDescriptor_remove(sqInt fd);
static void AioOSXDescriptor_freeRetired();

/*
 * This is kqueue used in the poll of the events.
 */
int kqueueDescriptor;

/*
 * These functions are used to notify the heartbeat if we are entering and leaving a long pause.
 * Maybe the heartbeat want to stop if we are in a long pause.
 */
void heartbeat_poll_enter(long microSeconds);
void heartbeat_poll_exit(long microSeconds);

static int aio_handle_events(long microSecondsTimeout);

/*
 * This is important, the AIO poll should only do a long pause if there is no pending signals for semaphores.
 * Check ExternalSemaphores to understand this function.
 */
int isPendingSemaphores();

/*
 * aioInterruptPoll sets pendingInterruption and the VM thread clears it.
 * aioInterruptPoll is reached from signal handlers (through signalSemaphoreWithIndex),
 * so no lock guards this flag: the handler could interrupt the very thread holding it.
 * It is only accessed through atomic operations instead.
 */
static int pendingInterruption = 0;
volatile int isPooling = 0;

#define INTERRUPT_EVENT_ID 0

/*
 * I initialize the AIO infrastructure
 */
EXPORT(void)
aioInit(void){

	struct kevent userEvent;

	if((kqueueDescriptor = kqueue()) < 0) {
		logErrorFromErrno("kqueue");
	}

	EV_SET(&userEvent, INTERRUPT_EVENT_ID, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
	kevent(kqueueDescriptor, &userEvent, 1, NULL, 0, NULL);
}

/*
 * I process the events calling the handlers
 * if there is one.
 *
 * I return if messages has been processed.
 * Also I clean up the pipe if there are notifications.
 */

static int
aio_handle_events(long microSecondsTimeout){

	struct kevent incomingEvents[INCOMING_EVENTS_SIZE];
	int keventReturn;

	struct timespec timeout;

	//I notify the heartbeat of a pause
	heartbeat_poll_enter(microSecondsTimeout);

	sqLowLevelMFence();
	isPooling = 1;
	/*
	 * The store of isPooling must be visible before the re-check below loads the flags:
	 * this fence and the one in aioInterruptPoll make a Dekker pair with the signaller
	 * (it sets checkSignalRequests, fences, then reads isPooling). Without it the store
	 * can wait in the store buffer (x86 and arm64 both allow that) and both sides read 0.
	 */
	sqLowLevelMFence();

	/*
	 * Do not wait when an interruption or a semaphore signal came after aioPoll looked:
	 * its signaller may have seen isPooling still 0, and then it did not trigger the event.
	 */
	if(__atomic_load_n(&pendingInterruption, __ATOMIC_SEQ_CST) || isPendingSemaphores()){
		microSecondsTimeout = 0;
	}

	timeout.tv_nsec = (microSecondsTimeout % 1000000) * 1000;
	timeout.tv_sec = microSecondsTimeout / 1000000;
	keventReturn = kevent(kqueueDescriptor, NULL, 0, incomingEvents, INCOMING_EVENTS_SIZE, &timeout);

	sqLowLevelMFence();
	isPooling = 0;

	__atomic_store_n(&pendingInterruption, 0, __ATOMIC_SEQ_CST);

	//I notify the heartbeat of the end of the pause
	heartbeat_poll_exit(microSecondsTimeout);

	if(keventReturn == -1){
		if(errno != EINTR){
			logErrorFromErrno("kevent");
		}
		return 0;
	}

	if(keventReturn == 0){
		return 0;
	}

	dispatchDepth++;

	for(int index = 0; index < keventReturn; index++){
		//First I check if the event is an error in the registration
		if((incomingEvents[index].flags & EV_ERROR) && (incomingEvents[index].flags & EV_ADD)){
			int previousErrno = errno;

			logError("Error registering FD: %d", (int) incomingEvents[index].ident);
			errno = incomingEvents[index].data;
			logErrorFromErrno("Registering event");
			errno = previousErrno;
		}else{
			//If the event is not of the signal pipe I process them
			if(incomingEvents[index].filter != EVFILT_USER){
				
				//If not is a regular registered FD
				AioOSXDescriptor *descriptor = (AioOSXDescriptor*)incomingEvents[index].udata;

				// A handler disabled it earlier in this batch
				if(descriptor == NULL || descriptor->fd == -1){
					continue;
				}
				
#if AIO_HAS_EVFILT_EXCEPT
				logTrace("Event %d %hd %hd %hd %hd", incomingEvents[index].ident, incomingEvents[index].filter, EVFILT_EXCEPT, EVFILT_READ, EVFILT_WRITE );
#else
				logTrace("Event %d %hd %hd %hd", incomingEvents[index].ident, incomingEvents[index].filter, EVFILT_READ, EVFILT_WRITE );
#endif
				
				// Check if we have an exception
				/*
					OUT OF BAND data comes as an error. 
					We ignore it
				*/
				
				
#if AIO_HAS_EVFILT_EXCEPT
				if(incomingEvents[index].filter == EVFILT_EXCEPT 
					&& ((incomingEvents[index].flags & EV_ERROR) == EV_ERROR)
					&& ((incomingEvents[index].flags & NOTE_OOB) != NOTE_OOB)){
					logTrace("Event Flags: %x Data: %d %s %x %x %x", incomingEvents[index].flags,  incomingEvents[index].data, strerror(incomingEvents[index].flags),EV_EOF, EV_ERROR, NOTE_OOB);

					if(descriptor->readHandlerFn){
						descriptor->readHandlerFn(incomingEvents[index].ident, descriptor->clientData, AIO_R | AIO_X);
					}else{
						if(descriptor->writeHandlerFn)
							descriptor->writeHandlerFn(incomingEvents[index].ident, descriptor->clientData, AIO_W | AIO_X);
					}
				}else
#endif
				/*
				 * When AIO_HAS_EVFILT_EXCEPT is 0 (e.g. FreeBSD) the EVFILT_EXCEPT
				 * branch above is compiled out and this becomes a plain scoped
				 * compound block, not an empty "{}": it still contains the
				 * EVFILT_READ/EVFILT_WRITE dispatch below and always executes.
				 */
				{
					if(incomingEvents[index].filter == EVFILT_READ){
						if(descriptor->readHandlerFn)
							descriptor->readHandlerFn(incomingEvents[index].ident, descriptor->clientData, AIO_R);
					}

					if(incomingEvents[index].filter == EVFILT_WRITE){
						if(descriptor->writeHandlerFn)
							descriptor->writeHandlerFn(incomingEvents[index].ident, descriptor->clientData, AIO_W);
					}
					
				}

			}
		}
	}

	if(--dispatchDepth == 0){
		AioOSXDescriptor_freeRetired();
	}

	return 1;
}

/*
 * I only register the changes. The events that are ready stay in the kqueue for the next
 * poll (EV_RECEIPT): a handler may arm its descriptor again, and with the event ready
 * already, collecting it here would call that handler again inside itself, without end.
 */
static void
aio_change_events(struct kevent* changes, int numberOfChanges){

	struct kevent receipts[3];
	struct timespec noWait = {0, 0};
	int previousErrno = errno;
	int answered;

	for(int index = 0; index < numberOfChanges; index++){
		changes[index].flags |= EV_RECEIPT;
	}

	do {
		answered = kevent(kqueueDescriptor, changes, numberOfChanges, receipts, numberOfChanges, &noWait);
	} while(answered == -1 && errno == EINTR);

	if(answered == -1){
		logErrorFromErrno("kevent");
	}

	for(int index = 0; index < answered; index++){
		//To delete an event that is not there, or was delivered, is no error
		if((receipts[index].flags & EV_ERROR) && receipts[index].data != 0 && (changes[index].flags & EV_ADD)){
			logError("Error registering FD: %d", (int) receipts[index].ident);
			errno = receipts[index].data;
			logErrorFromErrno("Registering event");
		}
	}
	errno = previousErrno;
}

/*
 * There is no implementation of the shutdown.
 */
EXPORT(void)
aioFini(void){

}

/*
 * This is the entry point to the aioPoll
 * The parameter is the maximum time the poll will stop.
 * The pause can be smaller if there are pending interruptions or pending signals to semaphores
 * from external semaphores.
 * Also if there is IO operations it will return ASAP.
 */
EXPORT(long)
aioPoll(long microSeconds){

	long timeout;

	/* This consumes the pending interruption, if any, before looking at the semaphores */
	if(__atomic_exchange_n(&pendingInterruption, 0, __ATOMIC_SEQ_CST) || isPendingSemaphores()){
		timeout = 0;
	}else{
		timeout = microSeconds;
	}

	return aio_handle_events(timeout);
}

/*
 * Deliver the events that are ready now; called from the event check, while Smalltalk
 * processes run. The kqueue is persistent, so this is one kevent(2), however many
 * descriptors there are.
 */
void
aioPollReady(void){
	if(descriptorList != NULL)
		aioPoll(0);
}

/*
 * With this is is possible to interrupt a long AIO poll.
 * The external semaphores uses this function to interrupt the poll loop.
 * It is called from signal handlers too, so it takes no lock: kevent(2) and the
 * atomic store are async-signal-safe.
 */
EXPORT(void)
aioInterruptPoll(){
	struct kevent userEvent;
	int savedErrno = errno;	/* the interrupted code may be about to read it */

	sqLowLevelMFence();
	if(isPooling){
		EV_SET(&userEvent, INTERRUPT_EVENT_ID, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
		kevent(kqueueDescriptor, &userEvent, 1, NULL, 0, NULL);
	}

	__atomic_store_n(&pendingInterruption, 1, __ATOMIC_SEQ_CST);
	errno = savedErrno;
}

/*
 * I am part of the API of AIO
 * I enable the FD to use AIO.
 * The possible flags are here: AIO_EXT if the FD is external (and we should not change its properties).
 * This function should be call to each FD to use.
 */
EXPORT(void)
aioEnable(sqInt fd, void *clientData, int flags){
	AioOSXDescriptor * descriptor;

	descriptor = AioOSXDescriptor_find(fd);

	if(descriptor == NULL){
		descriptor = malloc(sizeof(AioOSXDescriptor));
		descriptor->next = descriptorList;
		descriptorList = descriptor;
	}

	/*
	 * Without handlers, also when fd is known already: they may be those of an earlier
	 * owner of the same number, which closed it without aioDisable
	 */
	descriptor->readHandlerFn = NULL;
	descriptor->writeHandlerFn = NULL;
	descriptor->fd = fd;
	descriptor->clientData = clientData;

	if ((flags & AIO_EXT) != AIO_EXT) {
		/*
		 * enable non-blocking asynchronous i/o and delivery of SIGIO
		 * to the active process
		 */
		int	arg;

		if (fcntl(fd, F_SETOWN, getpid()) < 0)
			logErrorFromErrno("fcntl(F_SETOWN, getpid())");
		if ((arg = fcntl(fd, F_GETFL, 0)) < 0)
			logErrorFromErrno("fcntl(F_GETFL)");
		if (fcntl(fd, F_SETFL, arg | O_NONBLOCK | O_ASYNC) < 0)
			logErrorFromErrno("fcntl(F_SETFL, O_ASYNC)");
	}
}

/*
 * This function is part of the API
 * This is used to suspend the receive of events.
 * The mask parameter says which handlers to suspend, it can be any combinatio of
 *
 * - AIO_R
 * - AIO_W
 */
EXPORT(void)
aioSuspend(sqInt fd, int mask){
	int cant = 0;
	int nextIndex = 0;

	struct kevent newEvents[3];

	AioOSXDescriptor *descriptor = AioOSXDescriptor_find(fd);

	if(descriptor == NULL){
		logWarn("Suspending a FD that is not present: %d - IGNORING", fd);
		return;
	}

#if AIO_HAS_EVFILT_EXCEPT
	if((mask & AIO_X) == AIO_X){
		EV_SET(&newEvents[nextIndex], fd, EVFILT_EXCEPT, EV_DELETE, 0, 0, descriptor);
		nextIndex++;
		cant++;
	}
#endif

	if((mask & AIO_R) == AIO_R){
		descriptor->readHandlerFn = NULL;

		EV_SET(&newEvents[nextIndex], fd, EVFILT_READ, EV_DELETE, 0, 0, descriptor);

		nextIndex++;
		cant++;
	}

	if((mask & AIO_W) == AIO_W){
		descriptor->writeHandlerFn = NULL;

		EV_SET(&newEvents[nextIndex], fd, EVFILT_WRITE, EV_DELETE, 0, 0, descriptor);

		nextIndex++;
		cant++;
	}
	
	aio_change_events(newEvents, cant);
}

/*
 * I disable all the events of a given FD and I forget about it!
 */
EXPORT(void)
aioDisable(sqInt fd){
	aioSuspend(fd, AIO_RWX);
	AioOSXDescriptor_remove(fd);
}

/*
 * This function is part of the API
 * This is used to enable the receive of events.
 * The mask parameter says which handlers to receive with this handle, it can be any combination of:
 *
 * - AIO_R
 * - AIO_W
 *
 * Once the event arrives and the handle is notified, it will be disabled.
 * If the same event is desired again, it should be re-register.
 * An event that the mask does not name keeps its handler and stays registered as it was.
 */

EXPORT(void)
aioHandle(sqInt fd, aioHandler handlerFn, int mask){
	struct kevent newEvents[3];

	AioOSXDescriptor *descriptor = AioOSXDescriptor_find(fd);

	if(descriptor == NULL){
		logWarn("Enabling a FD that is not present: %d - IGNORING", fd);
		return;
	}

	int hasRead = (mask & AIO_R) == AIO_R;
	int hasWrite = (mask & AIO_W) == AIO_W;
	int nextIndex = 0;

#if AIO_HAS_EVFILT_EXCEPT
	if((mask & AIO_X) == AIO_X){
		EV_SET(&newEvents[nextIndex], fd, EVFILT_EXCEPT, EV_ADD | EV_ONESHOT, 0, 0, descriptor);
		nextIndex++;
	}
#endif

	if(hasRead){
		descriptor->readHandlerFn = handlerFn;
		EV_SET(&newEvents[nextIndex], fd, EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, descriptor);
		nextIndex++;
	}

	if(hasWrite){
		descriptor->writeHandlerFn = handlerFn;
		EV_SET(&newEvents[nextIndex], fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, descriptor);
		nextIndex++;
	}

	aio_change_events(newEvents, nextIndex);
}

AioOSXDescriptor* AioOSXDescriptor_find(sqInt fd){
	AioOSXDescriptor* found;

	found = descriptorList;
	while(found != NULL){
		if(found->fd == fd)
			return found;
		found = found->next;
	}

	return NULL;
}

void AioOSXDescriptor_remove(sqInt fd){
	AioOSXDescriptor* found;
	AioOSXDescriptor* prev = NULL;

	found = descriptorList;

	while(found != NULL){

		if(found->fd == fd){
			if(descriptorList == found){
				descriptorList = found->next;
			}else{
				prev->next = found->next;
			}

			if(dispatchDepth == 0){
				free(found);
			}else{
				// See retiredDescriptors
				found->fd = -1;
				found->readHandlerFn = NULL;
				found->writeHandlerFn = NULL;
				found->next = retiredDescriptors;
				retiredDescriptors = found;
			}
			return;
		}
		prev = found;
		found = found->next;
	}

}

static void AioOSXDescriptor_freeRetired(){
	AioOSXDescriptor* current;

	while(retiredDescriptors != NULL){
		current = retiredDescriptors;
		retiredDescriptors = current->next;
		free(current);
	}
}