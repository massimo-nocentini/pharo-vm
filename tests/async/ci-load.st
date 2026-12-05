"Load the AsyncJobsPlugin of the VM, as the CI jobs do with the VMMaker image, which has no
AsyncJobs package: this file compiles its own primitive methods.  Registers an external
semaphore for the pool, submits the probe jobs (noop, spin 2 ms, fail with code -5, sleep 3 ms
natively, and a spin of 10 s that it cancels once it runs), collects the five records from the
completion ring when the semaphore is signalled (with threads: 0 it runs the slices itself),
checks their states and values, discards every job (a second discard fails: not found), runs
one job in slice mode (threads: 0), and puts the pool back.  Prints

	AsyncJobsPlugin 1.0 threads <N> ok

(N: the pool's threads, min(4, CPUs) by default; 0 on Emscripten) and exits 0; else prints
'AsyncJobsPlugin FAILED ...' or 'AsyncJobsPlugin did not load' (which the jobs' grep of
'AsyncJobsPlugin 1.0 threads' does not match) and exits 1."

| lineEnd info semaphore index threads wasm keys ids records collect states ok line slice failure |
lineEnd := OSPlatform current lineEnding.
Object compile: 'ajInfo <primitive: ''primitiveInfo'' module: ''AsyncJobsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'ajConfigure: t semaphore: i
	<primitive: ''primitiveConfigure'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajNextFinishedInto: a
	<primitive: ''primitiveNextFinished'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajState: id into: a
	<primitive: ''primitiveState'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajCancel: id
	<primitive: ''primitiveCancel'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajDiscard: id
	<primitive: ''primitiveDiscard'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajRunSlice: ms
	<primitive: ''primitiveRunSlice'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajProbe: k arg: a key: key
	<primitive: ''primitiveSubmitProbe'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.

ok := false.
failure := ''.
info := nil ajInfo.
info ifNotNil: [
	[ | deadline buffer |
	wasm := (info at: 3) = 3.
	semaphore := Semaphore new.
	index := Smalltalk registerExternalObject: semaphore.
	threads := nil ajConfigure: -1 semaphore: index.
	"key -> { kind. argument. expected state. expected value }"
	keys := Dictionary new.
	keys at: 101 put: #( 0 0 2 0 ); at: 102 put: #( 1 2000 2 nil ); at: 103 put: #( 3 5 3 -5 ); at: 104 put: #( 1 10000000 4 0 ).
	wasm ifFalse: [ keys at: 105 put: #( 2 3000 2 nil ) ].
	ids := Dictionary new.
	keys keysAndValuesDo: [ :key :spec | ids at: key put: (nil ajProbe: spec first arg: (spec at: 2) key: key) ].
	(ids allSatisfy: [ :id | id isInteger and: [ id > 0 ] ])
		ifFalse: [ failure := 'submit ' , ids printString ].
	"the long spin, cancelled once it runs (or at once while it is queued)"
	deadline := Time millisecondClockValue + 5000.
	[ | state |
	  state := nil ajState: (ids at: 104) into: (Array new: 2).
	  state = 0 and: [ Time millisecondClockValue < deadline ] ] whileTrue: [
		threads = 0 ifTrue: [ nil ajRunSlice: 1 ].
		(Delay forMilliseconds: 1) wait ].
	(nil ajCancel: (ids at: 104)) == true ifFalse: [ failure := failure , ' cancel' ].
	"the records: one semaphore for the pool, drained until every job reported"
	records := Dictionary new.
	buffer := Array new: 3 * 8.
	deadline := Time millisecondClockValue + 10000.
	[ records size < keys size and: [ Time millisecondClockValue < deadline ] ] whileTrue: [
		| n |
		threads = 0 ifTrue: [ nil ajRunSlice: 20 ].
		n := nil ajNextFinishedInto: buffer.
		1 to: n do: [ :i | records at: (buffer at: 3 * i - 2) put: { buffer at: 3 * i - 1. buffer at: 3 * i } ].
		(n = 0 and: [ threads > 0 ]) ifTrue: [ semaphore waitTimeoutMilliseconds: 100 ] ].
	states := Dictionary new.
	ids keysAndValuesDo: [ :key :id | states at: key put: (nil ajState: id into: (Array new: 2)) ].
	keys keysAndValuesDo: [ :key :spec | | record |
		record := records at: key ifAbsent: [ nil ].
		(record notNil
			and: [ record first = (spec at: 3)
			and: [ ((spec at: 4) isNil or: [ record second = (spec at: 4) ])
			and: [ (states at: key) = (spec at: 3) ] ] ])
				ifFalse: [ failure := failure , ' job ' , key printString , ' ' , record printString ] ].
	(ids allSatisfy: [ :id | (nil ajDiscard: id) == true ])
		ifFalse: [ failure := failure , ' discard' ].
	(ids allSatisfy: [ :id | (nil ajDiscard: id) == true ])
		ifTrue: [ failure := failure , ' second discard' ].
	"slice mode: threads 0, the image runs the steps"
	(nil ajConfigure: 0 semaphore: -1) = 0 ifFalse: [ failure := failure , ' threads 0' ].
	slice := nil ajProbe: 0 arg: 0 key: 201.
	wasm ifFalse: [
		(nil ajState: slice into: (Array new: 2)) = 0 ifFalse: [ failure := failure , ' slice queued' ].
		(nil ajRunSlice: 10) = 0 ifFalse: [ failure := failure , ' slice run' ] ].
	deadline := Time millisecondClockValue + 5000.
	[ (nil ajState: slice into: (Array new: 2)) = 2 or: [ Time millisecondClockValue > deadline ] ]
		whileFalse: [ (Delay forMilliseconds: 1) wait ].
	(nil ajState: slice into: (Array new: 2)) = 2 ifFalse: [ failure := failure , ' slice done' ].
	buffer := Array new: 3.
	((nil ajNextFinishedInto: buffer) = 1 and: [ buffer first = 201 ]) ifFalse: [ failure := failure , ' slice record' ].
	nil ajDiscard: slice.
	nil ajConfigure: threads semaphore: 0.
	Smalltalk unregisterExternalObject: semaphore.
	info := nil ajInfo.
	((info at: 7) = 0 and: [ (info at: 8) = 0 and: [ (info at: 9) = 0 ] ])
		ifFalse: [ failure := failure , ' left ' , info printString ].
	ok := failure isEmpty ]
		on: Error
		do: [ :error | failure := failure , ' ' , error description ] ].
line := info
	ifNil: [ 'AsyncJobsPlugin did not load' ]
	ifNotNil: [
		ok
			ifTrue: [ (info at: 2) , ' threads ' , threads printString , ' ok' ]
			ifFalse: [ 'AsyncJobsPlugin FAILED' , failure , ' info ' , info printString ] ].
Stdio stdout nextPutAll: line; nextPutAll: lineEnd; flush.
Smalltalk exit: (ok ifTrue: [ 0 ] ifFalse: [ 1 ])
