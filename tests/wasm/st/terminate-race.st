"Lane 91-terminate-race: terminating processes that change their priority, in the node VM.

	TERMINATE_RACE_KIND=prio|vu|yield pharo --headless Pharo.image --no-default-preferences st --quit terminate-race.st

 A controller at 50 starts, 40 times, a process at 40 that loops on a body, waits 1 to 7 ms and
 terminates it (see tests/wasm/terminate-race.test.js, which runs the same in the web VM).  Each
 process has an error handler that records the error and suspends the process: the stock image
 reports some terminations with Context>>#cannotReturn: ('computation has been terminated', as
 the native VMs do), which the headless image would otherwise answer with an exit.  Prints

	terminated 40, errors <n> <unexpected errors>

 where only 'computation has been terminated' is expected.  Before the fix of
 StackInterpreter>>#baseFrameCannotReturnTo: the VM froze (or crashed) in such a cannotReturn:."

| kind body handler done errors unexpected |
kind := (Smalltalk os environment at: 'TERMINATE_RACE_KIND' ifAbsent: [ 'prio' ]) asSymbol.
body := Dictionary new
	at: #prio put: [ Processor activeProcess priority: 41; priority: 40 ];
	at: #vu put: [ [ 3 + 4 ] valueUnpreemptively ];
	at: #yield put: [ Processor yield ];
	yourself.
body := body at: kind.
errors := OrderedCollection new.
handler := Object newAnonymousSubclass.
handler compile: 'handleError: anError
	(Smalltalk at: #TerminateRaceErrors) add: anError messageText asString.
	Processor activeProcess suspend'.
Smalltalk at: #TerminateRaceErrors put: errors.
handler := handler new.
done := Semaphore new.
[ 1 to: 40 do: [ :trial | | p |
		p := [ [ true ] whileTrue: [ body value ] ] newProcess.
		p priority: 40; errorHandler: handler; resume.
		(Delay forMilliseconds: 1 + (trial \\ 7)) wait.
		p terminate ].
	done signal ] forkAt: 50.
(done waitTimeoutSeconds: 30)
	ifTrue: [ Stdio stdout nextPutAll: 'timed out'; lf; flush ]
	ifFalse: [
		unexpected := errors reject: [ :e | e = 'computation has been terminated' ].
		Stdio stdout
			nextPutAll: 'terminated 40, errors ', errors size printString,
				(unexpected ifEmpty: [ '' ] ifNotEmpty: [ ' unexpected: ', unexpected asArray printString ]);
			lf; flush ].
Smalltalk at: #TerminateRaceErrors put: nil.
