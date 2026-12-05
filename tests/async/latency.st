"The round trip and throughput of the asynchronous jobs, with the probe kinds of the
AsyncJobsPlugin (the table of U-async 2.1, measured on its scratch prototype): for a pool of
4 threads and of 1 thread, 10000 noop jobs one at a time with the image idle (two rounds) and
with a lower-priority process keeping the VM busy, 100000 noop jobs in batches of 10, 100 and
1000 in flight on the pool's one semaphore, and 100 jobs sleeping 10 ms.  Each job is
submitted, its record taken from the completion ring once the semaphore is signalled, and
discarded.  Compiles its own primitive methods (no AsyncJobs package needed).  Run headless,
pinned to one NUMA node, e.g.
	taskset -c 41,43,45,47,49 pharo --headless <image> st tests/async/latency.st"

| out put sem index buffer oneByOne flag busy batch sleeping |
out := Stdio stdout.
put := [ :s | out nextPutAll: s; lf; flush ].
Object compile: 'ajInfo <primitive: ''primitiveInfo'' module: ''AsyncJobsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'ajConfigure: t semaphore: i
	<primitive: ''primitiveConfigure'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajNextFinishedInto: a
	<primitive: ''primitiveNextFinished'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajDiscard: id
	<primitive: ''primitiveDiscard'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajProbe: k arg: a key: key
	<primitive: ''primitiveSubmitProbe'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
nil ajInfo ifNil: [ put value: 'AsyncJobsPlugin did not load'. Smalltalk exit: 1 ].
sem := Semaphore new.
index := Smalltalk registerExternalObject: sem.
buffer := Array new: 3 * 1024.
"n noop jobs, one at a time: submit, wait for the signal, take the record, discard"
oneByOne := [ :n | | t0 |
	t0 := Time microsecondClockValue.
	1 to: n do: [ :i | | id |
		id := nil ajProbe: 0 arg: 0 key: i.
		[ (nil ajNextFinishedInto: buffer) = 0 ] whileTrue: [ sem wait ].
		nil ajDiscard: id ].
	(Time microsecondClockValue - t0) / n ].
"total noop jobs in batches of b in flight on the one semaphore"
batch := [ :total :b | | t0 ids |
	ids := Array new: b.
	t0 := Time microsecondClockValue.
	1 to: total // b do: [ :k | | got |
		1 to: b do: [ :i | ids at: i put: (nil ajProbe: 0 arg: 0 key: i) ].
		got := 0.
		[ got < b ] whileTrue: [ | n |
			n := nil ajNextFinishedInto: buffer.
			got := got + n.
			n = 0 ifTrue: [ sem wait ] ].
		ids do: [ :id | nil ajDiscard: id ] ].
	(Time microsecondClockValue - t0) / total ].
sleeping := [ | t0 ids got |
	t0 := Time microsecondClockValue.
	ids := (1 to: 100) collect: [ :i | nil ajProbe: 2 arg: 10000 key: i ].
	got := 0.
	[ got < 100 ] whileTrue: [ | n |
		n := nil ajNextFinishedInto: buffer.
		got := got + n.
		n = 0 ifTrue: [ sem wait ] ].
	ids do: [ :id | nil ajDiscard: id ].
	(Time microsecondClockValue - t0) // 1000 ].
#( 4 1 ) do: [ :threads |
	nil ajConfigure: threads semaphore: index.
	sem consumeAllSignals.
	put value: '== ', threads printString, '-thread pool'.
	#( 1 2 ) do: [ :round |
		put value: 'round ', round printString, ' idle image: 10000 noop jobs one by one: ',
			((oneByOne value: 10000) printShowingDecimalPlaces: 2), ' us per job (wall)' ].
	flag := true.
	busy := [ | x | x := 0. [ flag ] whileTrue: [ x := x + 1 ] ] forkAt: Processor userBackgroundPriority.
	put value: 'busy image: 10000 noop jobs one by one: ', ((oneByOne value: 10000) printShowingDecimalPlaces: 2), ' us per job (wall)'.
	flag := false.
	(Delay forMilliseconds: 10) wait.
	#( 10 100 1000 ) do: [ :b | | us |
		us := batch value: 100000 value: b.
		put value: 'throughput, ', b printString, ' in flight: ', (us printShowingDecimalPlaces: 2), ' us each (',
			(1000000 / us) rounded printString, ' jobs/s)' ].
	put value: '100 jobs sleeping 10 ms: ', sleeping value printString, ' ms' ].
nil ajConfigure: -1 semaphore: 0.
Smalltalk unregisterExternalObject: sem.
Smalltalk quitPrimitive
