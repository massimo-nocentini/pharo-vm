"Lane 89-async: the asynchronous jobs on WebAssembly, where vm_resume runs their steps.

	ASYNC_LANE_STEP=<step> pharo --headless Pharo.image --no-default-preferences st --quit async-lane.st

 On an image into which the groups Core, Services, Async and AsyncTests of
 BaselineOfVMPluginsPrimitives were loaded (plugins/UtilsPlugin/tests/load-utils.st), the step
 (suite when ASYNC_LANE_STEP is not set, as in the REPL of the web check) is one of

	suite     runs the package AsyncJobs-Tests and prints
	          'AsyncJobs-Tests: <run> run, <failures> failures, <errors> errors, <skipped> skipped,
	          mode <mode> threads <threads>', then each test that failed or raised an error, and
	          'skipped Class>>#selector' for each one skipped;
	probes    the probe jobs through the package, on the runner of vm_resume (no thread): what each
	          kind answers (#sleep refused), a cancel, waits with a timeout, three waiters,
	          whenDone:, 1000 pipelined jobs (the tables empty after them), primRunSlice: (0, it runs
	          nothing: the VM does), an unloadModule: of a loaded plugin without a moduleUnloaded of
	          its own (MiscPrimitivePlugin) and of the AsyncJobsPlugin while a job runs, and the pool
	          empty at the end;
	callback  inside an FFI callback (qsort of the C library): VMServices mayWait is false, a wait
	          signals VMWaitInCallback, waitTimeout: answers false at once, a running job does not
	          progress at all while the callback runs (no slice ends, so no step runs), a submit is
	          accepted and stays queued; after it the waits work again and both jobs end;
	runner    the share of the CPU the runner takes: a 2 s spin job (steps of at most 1 ms) while
	          the image sleeps waiting for it (lines '@@window idle' and '@@window off' around it),
	          then a CPU-bound loop at the caller's priority with a ticker one priority above it
	          (1 ms Delays), for 2 s without a job, during a 2 s spin job (between '@@window busy'
	          and '@@window off'), and 2 s without a job again; prints
	          'AsyncJobs runner: idle <ms> ms, busy <ms> ms, work <ratio>, ticks <ratio>, <n> ticks
	          per s, job <state>' where work and ticks are what the loop and the ticker did per ms
	          during the job over what they did, on average, in the two runs without one (per
	          mille).  The lane's wrapper of _vm_resume times each vm_resume between the window
	          lines.

 The probes and the callback print 'ok <check>' or 'not ok <check>: got <value>, want <value>',
 then 'AsyncJobs <step>: <n> passed, <n> failed'.  The classes go through the globals, so that
 the file compiles on any image."

| step out lineEnd passed failed check until prims services asyncJobs summary |
step := (Smalltalk globals at: #OSEnvironment) current at: 'ASYNC_LANE_STEP' ifAbsent: [ 'suite' ].
lineEnd := OSPlatform current lineEnding.
out := [ :text | Stdio stdout nextPutAll: text; nextPutAll: lineEnd; flush ].
passed := failed := 0.
check := [ :label :block :want |
	| got |
	got := [ block value ] on: Error do: [ :error | error class name , ' ' , error messageText asString ].
	got = want
		ifTrue: [
			passed := passed + 1.
			out value: 'ok ' , label ]
		ifFalse: [
			failed := failed + 1.
			out value: 'not ok ' , label , ': got ' , (got printString truncateTo: 300) , ', want ' , want printString ] ].
summary := [ out value: 'AsyncJobs ' , step , ': ' , passed printString , ' passed, ' , failed printString , ' failed' ].
asyncJobs := Smalltalk globals at: #AsyncJobs.
prims := Smalltalk globals at: #AsyncJobsPrimitives.
services := Smalltalk globals at: #VMServices.
"wait until aBlock answers true, polling every 2 ms, at most ms milliseconds; answer its last value"
until := [ :ms :aBlock |
	| deadline |
	deadline := Time millisecondClockValue + ms.
	[ aBlock value or: [ Time millisecondClockValue > deadline ] ] whileFalse: [ (Delay forMilliseconds: 2) wait ].
	aBlock value ].

step = 'suite' ifTrue: [
	| testCase classes suite result info |
	testCase := Smalltalk globals at: #TestCase.
	classes := (Smalltalk globals allClasses select: [ :each |
		each package notNil
			and: [ each package name asString = 'AsyncJobs-Tests'
			and: [ (each inheritsFrom: testCase)
			and: [ each isAbstract not ] ] ] ])
		asSortedCollection: [ :a :b | a name <= b name ].
	suite := TestSuite named: 'AsyncJobs-Tests'.
	classes do: [ :each | suite addTests: each suite tests ].
	result := suite run.
	info := asyncJobs info.
	out value: 'AsyncJobs-Tests: ' , result runCount printString , ' run, ' , result failureCount printString
		, ' failures, ' , result errorCount printString , ' errors, ' , result skippedCount printString
		, ' skipped, mode ' , (info at: #mode) printString , ' threads ' , (info at: #threads) printString.
	result failures asArray , result errors asArray do: [ :each |
		out value: each class name , '>>#' , each selector ].
	result skipped do: [ :each | out value: 'skipped ' , each class name , '>>#' , each selector ] ].

step = 'probes' ifTrue: [
	| job waiters done results ids |
	check value: 'mode' value: [ { asyncJobs isAvailable. asyncJobs info at: #mode. asyncJobs threads } ] value: { true. #wasm. 0 }.
	check value: 'noop' value: [ (asyncJobs probe: #noop arg: 0) wait ] value: 0.
	check value: 'spin 20 ms' value: [ (asyncJobs probe: #spin arg: 20000) wait >= 20000 ] value: true.
	check value: 'fail' value: [
		[ (asyncJobs probe: #fail arg: 5) wait ] on: (Smalltalk globals at: #AsyncJobFailed) do: [ :error | error return: error code ] ] value: -5.
	check value: 'sleep refused' value: [
		[ asyncJobs probe: #sleep arg: 1000. #submitted ]
			on: (Smalltalk globals at: #AsyncJobError) do: [ :error | error return: #refused ] ] value: #refused.
	check value: 'cancel' value: [
		| t |
		job := asyncJobs probe: #spin arg: 10000000.
		until value: 5000 value: [ job state == #running ].
		t := Time millisecondClockValue.
		job cancel.
		{ [ job wait ] on: (Smalltalk globals at: #AsyncJobCancelled) do: [ :error | error return: #cancelled ].
		  Time millisecondClockValue - t < 1000 } ] value: #( #cancelled true ).
	check value: 'waitTimeout' value: [
		job := asyncJobs probe: #spin arg: 300000.
		{ job waitTimeout: 10. job waitTimeout: 5000. job wait >= 300000 } ] value: #( false true true ).
	check value: 'three waiters and whenDone:' value: [
		results := OrderedCollection new.
		done := Semaphore new.
		job := asyncJobs probe: #spin arg: 50000.
		job whenDone: [ :finished | results add: #whenDone. done signal ].
		waiters := (1 to: 3) collect: [ :i |
			[ results add: job wait >= 50000. done signal ] forkAt: Processor activePriority ].
		4 timesRepeat: [ done waitTimeoutMilliseconds: 5000 ].
		{ results occurrencesOf: true. results occurrencesOf: #whenDone. results size } ] value: #( 3 1 4 ).
	check value: '1000 pipelined jobs' value: [
		ids := (1 to: 1000) collect: [ :i | asyncJobs probe: #noop arg: 0 ].
		{ (ids collect: [ :each | each wait ]) asSet asArray. until value: 5000 value: [ (asyncJobs info at: #jobs) = 0 ] } ] value: #( #(0) true ).
	check value: 'primRunSlice: runs nothing' value: [
		job := asyncJobs probe: #spin arg: 100000.
		{ prims primRunSlice: 20. job progress. job wait >= 100000 } ] value: #( 0 0 true ).
	check value: 'unload of a loaded plugin' value: [
		'abc' asUppercase.
		{ (Smalltalk vm listLoadedModules anySatisfy: [ :each | each beginsWith: 'MiscPrimitivePlugin' ]).
		  (Smalltalk vm unloadModule: 'MiscPrimitivePlugin') == Smalltalk vm.
		  (Smalltalk vm listLoadedModules anySatisfy: [ :each | each beginsWith: 'MiscPrimitivePlugin' ]).
		  'abc' asUppercase } ] value: #( true true false 'ABC' ).
	check value: 'unload while a job runs' value: [
		| outcome |
		job := asyncJobs probe: #spin arg: 10000000.
		until value: 5000 value: [ job state == #running ].
		[ outcome := [ job wait ] on: (Smalltalk globals at: #AsyncJobError) do: [ :error | error class name ] ]
			forkAt: Processor activePriority + 1.
		Smalltalk vm unloadModule: 'AsyncJobsPlugin'.
		until value: 5000 value: [ outcome notNil ].
		{ outcome. job finishedValue. prims primState: job id into: (Array new: 2). (asyncJobs probe: #noop arg: 0) wait } ]
		value: #( #AsyncJobCancelled -4 nil 0 ).
	check value: 'the pool empty' value: [
		until value: 5000 value: [
			| info |
			info := asyncJobs info.
			(info at: #queued) + (info at: #running) + (info at: #finished) + (info at: #jobs) = 0 ] ] value: true.
	summary value ].

step = 'callback' ifTrue: [
	| libc caller inside job second t |
	((FFILibrary << #AsyncLaneLibC) package: 'AsyncLane') install.
	libc := Smalltalk globals at: #AsyncLaneLibC.
	libc compile: 'unixLibraryName
	^ ''libc.so.6'''.
	((Object << #AsyncLaneCaller) package: 'AsyncLane') install.
	caller := Smalltalk globals at: #AsyncLaneCaller.
	caller class compile: 'qsort: base count: n size: s with: c
	^ self ffiCall: #(void qsort(ByteArray base, size_t n, size_t s, FFICallback c)) library: AsyncLaneLibC'.
	inside := OrderedCollection new.
	job := asyncJobs probe: #spin arg: 1000000.
	until value: 5000 value: [ (job progress ifNil: [ 0 ]) > 0 ].
	caller qsort: (ByteArray new: 8) count: 2 size: 4 with: (FFICallback
		signature: #( int #( void * a #, void * b ) )
		block: [ :a :b |
			| progress |
			inside add: services mayWait.
			inside add: ([ job wait. #waited ] on: (Smalltalk globals at: #VMWaitInCallback) do: [ :error | error return: #refused ]).
			t := Time millisecondClockValue.
			inside add: (job waitTimeout: 200).
			inside add: Time millisecondClockValue - t < 50.
			progress := job progress.
			t := Time millisecondClockValue.
			[ Time millisecondClockValue - t < 100 ] whileTrue.
			inside add: progress > 0.
			inside add: job progress = progress.
			second := asyncJobs probe: #noop arg: 0.
			inside add: second state.
			0 ]).
	check value: 'in the callback: mayWait, wait, waitTimeout:' value: [ (inside first: 4) asArray ] value: #( false #refused false true ).
	check value: 'in the callback: no step runs in 100 ms' value: [ (inside copyFrom: 5 to: 6) asArray ] value: #( true true ).
	check value: 'in the callback: a submit' value: [ inside at: 7 ] value: #queued.
	check value: 'after it' value: [ { services mayWait. second wait. job wait >= 1000000 } ] value: #( true 0 true ).
	summary value ].

step = 'runner' ifTrue: [
	| job t idle busy ticks stop ticker x measure runs base during |
	(asyncJobs probe: #noop arg: 0) wait.
	"the image sleeps until the job ends: the runner has the whole slice after each one"
	out value: '@@window idle'.
	t := Time millisecondClockValue.
	job := asyncJobs probe: #spin arg: 2000000.
	job wait.
	idle := Time millisecondClockValue - t.
	out value: '@@window off'.
	"a CPU-bound loop and a ticker one priority above it, for 2 s or during a 2 s job: { loops per ms. ticks per ms. ms }"
	x := 0.
	measure := [ :withJob |
		| n start elapsed |
		ticks := 0.
		stop := false.
		ticker := [ [ stop ] whileFalse: [ (Delay forMilliseconds: 1) wait. ticks := ticks + 1 ] ]
			forkAt: Processor activePriority + 1.
		withJob ifTrue: [
			out value: '@@window busy'.
			job := asyncJobs probe: #spin arg: 2000000 ].
		start := Time millisecondClockValue.
		n := 0.
		[ withJob
			ifTrue: [ job isDone ]
			ifFalse: [ Time millisecondClockValue - start >= 2000 ] ] whileFalse: [
				1 to: 2000 do: [ :i | x := x + i bitXor: 16r5A5A ].
				n := n + 1 ].
		elapsed := Time millisecondClockValue - start.
		withJob ifTrue: [ out value: '@@window off' ].
		stop := true.
		(Delay forMilliseconds: 5) wait.
		{ n / elapsed. ticks / elapsed. elapsed } ].
	runs := { measure value: false. measure value: true. measure value: false }.
	base := { ((runs first first + runs last first) / 2). ((runs first second + runs last second) / 2) }.
	during := runs second.
	busy := during third.
	out value: 'AsyncJobs runner: idle ' , idle printString , ' ms, busy ' , busy printString , ' ms, work '
		, (during first / base first * 1000) rounded printString , ', ticks '
		, (during second / base second * 1000) rounded printString , ', '
		, (base second * 1000) rounded printString , ' ticks per s, job ' , job state printString ].
