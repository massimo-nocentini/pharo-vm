"restart.st -- the save and the restart of an image with asynchronous jobs (package AsyncJobs of
vm-plugins-primitives.st, groups Async; the AsyncJobsPlugin of the VM).  Run it twice on a COPY of
an image that has the package, with the same VM:

	pharo --headless copy.image st restart.st     # 1: saves the image and quits
	pharo --headless copy.image st restart.st     # 2: checks the restart, prints the verdict, quits

Run 1: a job runs while the image is saved without quitting (snapshot: true andQuit: false), and
finishes in the same session (not stale); then a 60 s job runs, a process waits for it, and the
image is saved and quits.  Run 2, in the new session: the waiter woke with AsyncJobStale, the job is
stale, AsyncJobs registered a new pool semaphore and started a new dispatcher, a new job runs in
the VM of this session (whose counters start again).  Prints 'AsyncJobs restart ok' and exits 0,
or 'AsyncJobs restart FAILED ...' and exits 1."

| out phase failures check |
out := Stdio stdout.
failures := OrderedCollection new.
check := [ :ok :label | ok ifFalse: [ failures add: label ] ].
phase := Smalltalk globals at: #AsyncJobsRestartPhase ifAbsent: [ 0 ].
AsyncJobs isAvailable ifFalse: [
	out nextPutAll: 'AsyncJobs restart FAILED: no AsyncJobsPlugin'; lf; flush.
	Smalltalk exit: 1 ].
phase = 0
	ifTrue: [
		| during long |
		"a save while a job runs, in the same session"
		during := AsyncJobs probe: #spin arg: 500000.
		Smalltalk snapshot: true andQuit: false.
		check value: during wait >= 500000 value: 'the job that ran during the save'.
		check value: during state == #done value: 'its state ' , during state printString.
		"a save while a job runs and a process waits for it, then a restart"
		long := AsyncJobs probe: #spin arg: 60000000.
		[ | outcome |
		  outcome := [ long wait. #done ]
			  on: AsyncJobError
			  do: [ :error | error class name ].
		  Smalltalk globals at: #AsyncJobsRestartOutcome put: outcome ] forkAt: Processor userSchedulingPriority + 1.
		Processor yield.
		(Delay forMilliseconds: 50) wait.
		check value: long state == #running value: 'the long job runs: ' , long state printString.
		Smalltalk globals
			at: #AsyncJobsRestartJob put: long;
			at: #AsyncJobsRestartSemaphore put: AsyncJobs poolSemaphore;
			at: #AsyncJobsRestartDispatcher put: AsyncJobs dispatcherProcess;
			at: #AsyncJobsRestartFailures put: failures asArray;
			at: #AsyncJobsRestartPhase put: 1.
		out nextPutAll: 'AsyncJobs restart: saved with a running job and a waiter (run me again)'; lf; flush.
		Smalltalk snapshot: true andQuit: true ]
	ifFalse: [
		| deadline long fresh info |
		failures addAll: (Smalltalk globals at: #AsyncJobsRestartFailures).
		deadline := Time millisecondClockValue + 5000.
		[ (Smalltalk globals includesKey: #AsyncJobsRestartOutcome) or: [ Time millisecondClockValue > deadline ] ]
			whileFalse: [ (Delay forMilliseconds: 10) wait ].
		check
			value: (Smalltalk globals at: #AsyncJobsRestartOutcome ifAbsent: [ nil ]) == #AsyncJobStale
			value: 'the waiter got ' , (Smalltalk globals at: #AsyncJobsRestartOutcome ifAbsent: [ nil ]) printString.
		long := Smalltalk globals at: #AsyncJobsRestartJob.
		check value: long state == #stale value: 'the long job is ' , long state printString.
		check value: long isDone value: 'the long job is not done'.
		check value: ([ long result. false ] on: AsyncJobStale do: [ :error | error return: error isFromEarlierSession ]) value: 'its result'.
		check value: long cancel not value: 'its cancel'.
		check
			value: AsyncJobs poolSemaphore ~~ (Smalltalk globals at: #AsyncJobsRestartSemaphore)
			value: 'the pool semaphore is the saved one'.
		check
			value: (AsyncJobs dispatcherProcess notNil and: [
					 AsyncJobs dispatcherProcess ~~ (Smalltalk globals at: #AsyncJobsRestartDispatcher)
						 and: [ AsyncJobs dispatcherProcess isTerminated not ] ])
			value: 'the dispatcher was not restarted'.
		check
			value: (Smalltalk globals at: #AsyncJobsRestartDispatcher) isTerminated
			value: 'the saved dispatcher still runs'.
		info := AsyncJobs info.
		check value: (Smalltalk externalObjects at: (info at: #semaphore)) == AsyncJobs poolSemaphore value: 'the semaphore index'.
		check value: (info at: #submitted) = 0 value: 'the VM of this session has jobs: ' , (info at: #submitted) printString.
		fresh := AsyncJobs probe: #spin arg: 1000.
		check value: fresh wait >= 1000 value: 'a new job'.
		info := AsyncJobs info.
		check value: ((info at: #jobs) = 0 and: [ (info at: #finished) = 0 ]) value: 'left ' , info printString.
		out
			nextPutAll: (failures isEmpty
					 ifTrue: [ 'AsyncJobs restart ok' ]
					 ifFalse: [ 'AsyncJobs restart FAILED: ' , (failures joinUsing: '; ') ]);
			lf;
			flush.
		Smalltalk exit: (failures isEmpty ifTrue: [ 0 ] ifFalse: [ 1 ]) ]
