"restart.st -- the save and the restart of an image whose processes are inside the blocks of callback
kit operations (package CallbackKit of vm-plugins-primitives.st, group Callbacks; the test classes of
CallbackKit-Tests, group CallbacksTests; the CallbackKitTestPlugin of the VM).  Run it twice on a COPY
of an image that has both packages, with the same VM:

	pharo --headless copy.image st restart.st     # 1: saves the image and quits
	pharo --headless copy.image st restart.st     # 2: checks the restart, prints the verdict, quits

Run 1: an operation whose block saves the image without quitting (snapshot: true andQuit: false)
goes on in the same session and answers its sum; then process A waits in the block of its operation
(on a semaphore), and process B saves the image and quits from inside the block of its own operation
(snapshot: true andQuit: true), two operations live.  Run 2, in the new session: B goes on in its
block after the restart and gets CallbackKitStale when the block returns; A, woken by this run, gets
CallbackKitStale too; neither stale id reached the plugin (it has no live operation), their close
sends nothing, and a new operation runs.  Prints 'CallbackKit restart ok' and exits 0, or
'CallbackKit restart FAILED ...' and exits 1."

| out phase failures check prims |
out := Stdio stdout.
failures := OrderedCollection new.
check := [ :ok :label | ok ifFalse: [ failures add: label ] ].
prims := Smalltalk globals at: #CallbackKitTestPrimitives ifAbsent: [ nil ].
(prims notNil and: [ (Smalltalk globals at: #CallbackKit) isAvailableFor: prims ]) ifFalse: [
	out nextPutAll: 'CallbackKit restart FAILED: no CallbackKitTestPlugin with a backend (or no CallbackKit-Tests)'; lf; flush.
	Smalltalk exit: 1 ].
phase := Smalltalk globals at: #CallbackKitRestartPhase ifAbsent: [ 0 ].
phase = 0
	ifTrue: [
		| sum held inA |
		"a save without quitting inside a block: the same session goes on"
		sum := prims callN: 10 do: [ :i |
			i = 4 ifTrue: [ Smalltalk snapshot: true andQuit: false ].
			i ].
		check value: sum = 55 value: 'the sum across a save without quitting: ' , sum printString.
		check value: (CallbackKit liveOperationsFor: prims) = 0 value: 'live operations after it'.
		"A waits in a block; B saves and quits in a block"
		held := Semaphore new.
		inA := Semaphore new.
		Smalltalk globals at: #CallbackKitRestartHeld put: held.
		[ | outcome op evaluations |
		  evaluations := 0.
		  op := prims operationFor: [ :i |
			  evaluations := evaluations + 1.
			  i = 3 ifTrue: [ inA signal. held wait ].
			  i ].
		  Smalltalk globals at: #CallbackKitRestartOpA put: op.
		  outcome := [ op run: [ prims primCallN: 10 tag: 1 op: op ] ]
			  on: CallbackKitError
			  do: [ :error | { error class name. error isFromEarlierSession } ].
		  Smalltalk globals at: #CallbackKitRestartOutcomeA put: { outcome. evaluations } ] forkAt: Processor userSchedulingPriority + 1.
		inA wait.
		[ | outcome op evaluations |
		  evaluations := 0.
		  op := prims operationFor: [ :i |
			  evaluations := evaluations + 1.
			  i = 5 ifTrue: [
				  Smalltalk globals
					  at: #CallbackKitRestartLiveAtSave put: (CallbackKit liveOperationsFor: prims);
					  at: #CallbackKitRestartFailures put: failures asArray;
					  at: #CallbackKitRestartPhase put: 1.
				  out nextPutAll: 'CallbackKit restart: saved inside two blocks (run me again)'; lf; flush.
				  Smalltalk snapshot: true andQuit: true ].
			  i ].
		  Smalltalk globals at: #CallbackKitRestartOpB put: op.
		  outcome := [ op run: [ prims primCallN: 10 tag: 1 op: op ] ]
			  on: CallbackKitError
			  do: [ :error | { error class name. error isFromEarlierSession } ].
		  Smalltalk globals at: #CallbackKitRestartOutcomeB put: { outcome. evaluations } ] forkAt: Processor userSchedulingPriority + 1.
		"B quits the image; this process never goes on"
		Semaphore new wait ]
	ifFalse: [
		| deadline a b opA opB sum |
		failures addAll: (Smalltalk globals at: #CallbackKitRestartFailures).
		check
			value: (Smalltalk globals at: #CallbackKitRestartLiveAtSave) = 2
			value: 'live operations at the save: ' , (Smalltalk globals at: #CallbackKitRestartLiveAtSave) printString.
		(Smalltalk globals at: #CallbackKitRestartHeld) signal.
		deadline := Time millisecondClockValue + 5000.
		[ ((Smalltalk globals includesKey: #CallbackKitRestartOutcomeA) and: [ Smalltalk globals includesKey: #CallbackKitRestartOutcomeB ])
			  or: [ Time millisecondClockValue > deadline ] ] whileFalse: [ (Delay forMilliseconds: 10) wait ].
		a := Smalltalk globals at: #CallbackKitRestartOutcomeA ifAbsent: [ nil ].
		b := Smalltalk globals at: #CallbackKitRestartOutcomeB ifAbsent: [ nil ].
		check value: a = { { #CallbackKitStale. true }. 3 } value: 'A (waiting in its block at the save) got ' , a printString.
		check value: b = { { #CallbackKitStale. true }. 5 } value: 'B (which saved in its block) got ' , b printString.
		opA := Smalltalk globals at: #CallbackKitRestartOpA.
		opB := Smalltalk globals at: #CallbackKitRestartOpB.
		check value: (opA isStale and: [ opB isStale ]) value: 'the operations are not stale'.
		check value: (opA close isNil and: [ opB close isNil ]) value: 'the close of a stale operation answered something'.
		check value: (CallbackKit liveOperationsFor: prims) = 0 value: 'live operations in the new session: ' , (CallbackKit liveOperationsFor: prims) printString.
		check value: ((CallbackKit infoFor: prims) at: #callbacks) = 0 value: 'the plugin of the new session got answers: ' , ((CallbackKit infoFor: prims) at: #callbacks) printString.
		sum := prims callN: 1000 do: [ :i | i ].
		check value: sum = 500500 value: 'a new operation answered ' , sum printString.
		check value: (opA run: [ prims primCallN: 2 tag: 1 op: opA ]) = 3 value: 'a stale operation run again'.
		check value: (CallbackKit liveOperationsFor: prims) = 0 value: 'live operations at the end'.
		failures isEmpty
			ifTrue: [
				out nextPutAll: 'CallbackKit restart ok'; lf; flush.
				Smalltalk exit: 0 ]
			ifFalse: [
				out nextPutAll: 'CallbackKit restart FAILED: '; nextPutAll: (failures joinUsing: '; '); lf; flush.
				Smalltalk exit: 1 ] ]
