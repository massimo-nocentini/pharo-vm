"Lane 90-zstd: the ZstdPlugin on WebAssembly, where vm_resume runs the steps of its jobs.

	ZSTD_LANE_STEP=<step> pharo --headless Pharo.image --no-default-preferences st --quit zstd-lane.st

 On an image into which plugins/ZstdPlugin/tests/load-zstd.st loaded the groups Core and Tests of
 BaselineOfZstd (and with them the group Async of vm-plugins-primitives.st), the step (suite when
 ZSTD_LANE_STEP is not set, as in the REPL of the web check) is one of

	suite      runs the package Zstd-Tests and prints
	           'Zstd-Tests: <run> run, <failures> failures, <errors> errors, <skipped> skipped,
	           mode <mode> budget <bytes>', then each test that failed or raised an error, and
	           'skipped Class>>#selector' for each one skipped; then 'Zstd: grow 64 MiB ok' when
	           Smalltalk growMemoryByAtLeast: 64 MiB still succeeds after the suite (the C heap,
	           which never shrinks, must not have taken the window of old space), or
	           'Zstd: grow 64 MiB FAILED <why>';
	roundtrip  round trips: the synchronous path (at most 256 KiB: empty, 1 byte, 100,000 bytes at
	           levels 1, 3 and 19, the content size declared) and the jobs (1 MiB + 7 and 3 MiB of
	           text at levels 1, 3 and 9, compressAsync:level: and decompressAsync:maxSize:,
	           ZstdWriteStream and ZstdReadStream, two frames one after the other); then no job and
	           no stream left;
	cap        the caps: a decompression one byte short of the content signals ZstdLimitExceeded,
	           64 MiB of zeros in a few KB stop at a cap of 1 MiB (one-shot, the read stream and
	           decompressAsync:maxSize:, within 5 s), and no C memory is held after them,
	           a bad level and a negative cap are refused, and the plugin's budget of held C memory
	           is 256 MiB here; then no job and no stream left;
	streamed   8 MiB of text, then a collection of old space (Smalltalk garbageCollect, so that
	           the three calls start from the same heap whatever ran before: with the VM's
	           growth before a global GC (docs/GC.md), the one collection that their 28 MiB of
	           allocations could start fell in the read), after 1 s of a ticker alone (one
	           priority above the caller, waiting on 1 ms Delays), with that ticker running:
	           compressed at level 3 by Zstd
	           compress:level: (8 jobs of 1 MiB on the runner of vm_resume), decompressed by Zstd
	           decompress:maxSize: (the jobs, then one answer of 8 MiB) and read again by a
	           ZstdReadStream with readInto:startingAt:count: 1 MiB at a time into one buffer;
	           prints 'Zstd streamed: 8388608 bytes, <n> ticks per s idle, compress <ms> ms ticks
	           <per mille> gap <ms>, decompress ..., read ..., round trips <ok|FAILED> <ok|FAILED>
	           (full GCs <n>/<n>/<n>)' (ticks: what the ticker did per ms during the call over what
	           it did alone; gap: the longest time between two of its ticks during the call; full
	           GCs: the collections of old space during each call, Smalltalk vm parameterAt: 7).

 roundtrip and cap print 'ok <check>' or 'not ok <check>: got <value>, want <value>', then
 'Zstd <step>: <n> passed, <n> failed'.  The classes go through the globals, so that the file
 compiles on any image."

| step out lineEnd passed failed check until zstd text noJobLeft summary |
step := (Smalltalk globals at: #OSEnvironment) current at: 'ZSTD_LANE_STEP' ifAbsent: [ 'suite' ].
lineEnd := OSPlatform current lineEnding.
out := [ :line | Stdio stdout nextPutAll: line; nextPutAll: lineEnd; flush ].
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
summary := [ out value: 'Zstd ' , step , ': ' , passed printString , ' passed, ' , failed printString , ' failed' ].
zstd := Smalltalk globals at: #Zstd.
"wait until aBlock answers true, polling every 2 ms, at most ms milliseconds; answer its last value"
until := [ :ms :aBlock |
	| deadline |
	deadline := Time millisecondClockValue + ms.
	[ aBlock value or: [ Time millisecondClockValue > deadline ] ] whileFalse: [ (Delay forMilliseconds: 2) wait ].
	aBlock value ].
"size bytes of words that compress about 4 times (as ZstdTest>>#text:)"
text := [ :size |
	| words stream state |
	words := #( 'the ' 'zstd ' 'frame ' 'of ' 'a ' 'stream ' 'job ' 'pool ' 'image ' 'compresses ' 'window ' 'level ' ) collect: [ :each | each asByteArray ].
	stream := WriteStream on: (ByteArray new: size + 16).
	state := 12345.
	[ stream position < size ] whileTrue: [
		state := state * 1103515245 + 12345 bitAnd: 16r7FFFFFFF.
		stream nextPutAll: (words at: state \\ words size + 1) ].
	stream contents first: size ].
noJobLeft := [
	until value: 5000 value: [
		| info |
		info := (Smalltalk globals at: #AsyncJobs) info.
		(info at: #queued) + (info at: #running) = 0 and: [ (zstd info at: #openStreams) = 0 ] ] ].

step = 'suite' ifTrue: [
	| testCase classes suite result |
	testCase := Smalltalk globals at: #TestCase.
	classes := (Smalltalk globals allClasses select: [ :each |
		each package notNil
			and: [ each package name asString = 'Zstd-Tests'
			and: [ (each inheritsFrom: testCase)
			and: [ each isAbstract not ] ] ] ])
		asSortedCollection: [ :a :b | a name <= b name ].
	suite := TestSuite named: 'Zstd-Tests'.
	classes do: [ :each | suite addTests: each suite tests ].
	result := suite run.
	out value: 'Zstd-Tests: ' , result runCount printString , ' run, ' , result failureCount printString
		, ' failures, ' , result errorCount printString , ' errors, ' , result skippedCount printString
		, ' skipped, mode ' , ((Smalltalk globals at: #AsyncJobs) info at: #mode) printString
		, ' budget ' , (zstd info at: #budget) printString.
	result failures asArray , result errors asArray do: [ :each |
		out value: each class name , '>>#' , each selector ].
	result skipped do: [ :each | out value: 'skipped ' , each class name , '>>#' , each selector ].
	Smalltalk garbageCollect.
	out value: ([ Smalltalk growMemoryByAtLeast: 64 * 1048576. 'Zstd: grow 64 MiB ok' ]
		on: Error
		do: [ :error | error return: 'Zstd: grow 64 MiB FAILED ' , error class name , ' ' , error messageText asString ]) ].

step = 'roundtrip' ifTrue: [
	| small big frame back writer reader |
	small := text value: 100000.
	#( 1 3 19 ) do: [ :level |
		check value: 'synchronous, level ' , level printString value: [
			frame := zstd compress: small level: level.
			{ frame size < small size. zstd contentSizeOf: frame. (zstd decompress: frame maxSize: small size) = small } ]
			value: { true. small size. true } ].
	check value: 'empty and one byte' value: [
		{ zstd decompress: (zstd compress: #[]) maxSize: 0. zstd decompress: (zstd compress: #[ 42 ]) maxSize: 1 } ]
		value: #( #[] #[ 42 ] ).
	big := text value: 1048576 + 7.
	#( 1 3 9 ) do: [ :level |
		check value: 'jobs, 1 MiB + 7, level ' , level printString value: [
			frame := zstd compress: big level: level.
			back := zstd decompress: frame maxSize: big size.
			{ frame size < big size. back = big } ]
			value: #( true true ) ].
	check value: 'async forms' value: [
		frame := (zstd compressAsync: big level: 3) wait.
		back := (zstd decompressAsync: frame maxSize: big size) wait.
		back = big ] value: true.
	check value: 'write and read streams, 3 MiB' value: [
		| bytes target |
		bytes := text value: 3 * 1048576.
		target := WriteStream on: (ByteArray new: 1000).
		writer := (Smalltalk globals at: #ZstdWriteStream) on: target.
		writer nextPutAll: (bytes first: 1000000); nextPutAll: (bytes allButFirst: 1000000).
		writer close.
		reader := (Smalltalk globals at: #ZstdReadStream) on: target contents readStream maxSize: bytes size.
		{ (reader next: 10) = (bytes first: 10). (reader upToEnd) = (bytes allButFirst: 10) } ] value: #( true true ).
	check value: 'two frames' value: [
		frame := (zstd compress: small level: 3) , (zstd compress: big level: 3).
		(zstd decompress: frame maxSize: small size + big size) = (small , big) ] value: true.
	check value: 'no job or stream left' value: noJobLeft value: true.
	summary value ].

step = 'cap' ifTrue: [
	| bytes frame bomb limit start |
	limit := Smalltalk globals at: #ZstdLimitExceeded.
	bytes := text value: 2 * 1048576.
	frame := zstd compress: bytes level: 3.
	check value: 'one byte short' value: [
		[ zstd decompress: frame maxSize: bytes size - 1. #decompressed ] on: limit do: [ :error | error return: #limited ] ]
		value: #limited.
	bomb := [
		| target writer |
		target := WriteStream on: (ByteArray new: 1000).
		writer := (Smalltalk globals at: #ZstdWriteStream) on: target.
		64 timesRepeat: [ writer nextPutAll: (ByteArray new: 1048576) ].
		writer close.
		target contents ] value.
	check value: '64 MiB of zeros in a few KB' value: [ bomb size < 100000 ] value: true.
	start := Time millisecondClockValue.
	check value: 'the bomb stops at 1 MiB' value: [
		{ [ zstd decompress: bomb maxSize: 1048576. #decompressed ] on: limit do: [ :error | error return: #limited ].
		  [ ((Smalltalk globals at: #ZstdReadStream) on: bomb readStream maxSize: 1048576) upToEnd. #read ]
			  on: limit do: [ :error | error return: #limited ].
		  [ (zstd decompressAsync: bomb maxSize: 1048576) wait. #decompressed ]
			  on: Error do: [ :error | error return: #failed ] } ] value: #( #limited #limited #failed ).
	check value: 'within 5 s' value: [ Time millisecondClockValue - start < 5000 ] value: true.
	check value: 'no C memory held after it' value: [
		Smalltalk garbageCollect.
		until value: 5000 value: [ (zstd info at: #heldBytes) = 0 ] ] value: true.
	check value: 'bad level, negative cap' value: [
		{ [ zstd compress: bytes level: zstd maxLevel + 1. #compressed ] on: Error do: [ :error | error return: #refused ].
		  [ zstd decompress: frame maxSize: -1. #decompressed ] on: Error do: [ :error | error return: #refused ] } ]
		value: #( #refused #refused ).
	check value: 'budget 256 MiB, no zstd workers' value: [ { zstd info at: #budget. zstd maxWorkers } ] value: { 256 * 1048576. 0 }.
	check value: 'no job or stream left' value: noJobLeft value: true.
	summary value ].

step = 'streamed' ifTrue: [
	| bytes ticks gap last stop idle phase frame back readOk report |
	bytes := text value: 8 * 1048576.
	Smalltalk garbageCollect.
	ticks := gap := 0.
	stop := false.
	[
	[ stop ] whileFalse: [
		| now |
		(Delay forMilliseconds: 1) wait.
		ticks := ticks + 1.
		now := Time millisecondClockValue.
		last ifNotNil: [ gap := gap max: now - last ].
		last := now ] ] forkAt: Processor activePriority + 1.
	(Delay forMilliseconds: 1000) wait.
	idle := ticks / 1000.
	"phase: run aBlock, answer its time in ms, the ticker's ticks per ms over idle (per mille) and its longest gap"
	phase := [ :aBlock |
		| start ms fullGCs |
		ticks := gap := 0.
		fullGCs := Smalltalk vm parameterAt: 7.
		start := last := Time millisecondClockValue.
		aBlock value.
		ms := Time millisecondClockValue - start max: 1.
		{ ms. (ticks / ms / idle * 1000) rounded. gap. (Smalltalk vm parameterAt: 7) - fullGCs } ].
	report := OrderedCollection new.
	report add: (phase value: [ frame := zstd compress: bytes level: 3 ]).
	report add: (phase value: [ back := zstd decompress: frame maxSize: bytes size ]).
	report add: (phase value: [
		| reader piece at n |
		reader := (Smalltalk globals at: #ZstdReadStream) on: frame readStream maxSize: bytes size.
		piece := ByteArray new: 1048576.
		at := 0.
		readOk := true.
		[ (n := reader readInto: piece startingAt: 1 count: piece size) > 0 ] whileTrue: [
			readOk := readOk and: [ (piece first: n) = (bytes copyFrom: at + 1 to: at + n) ].
			at := at + n ].
		readOk := readOk and: [ at = bytes size ] ]).
	stop := true.
	(Delay forMilliseconds: 5) wait.
	out value: 'Zstd streamed: ' , bytes size printString , ' bytes, ' , (idle * 1000) rounded printString , ' ticks per s idle'
		, (String streamContents: [ :stream |
			#( 'compress' 'decompress' 'read' ) with: report do: [ :name :each |
				stream nextPutAll: ', ' , name , ' ' , each first printString , ' ms ticks ' , each second printString
					, ' gap ' , each third printString ] ])
		, ', round trips ' , (back = bytes ifTrue: [ 'ok' ] ifFalse: [ 'FAILED' ]) , ' '
		, (readOk ifTrue: [ 'ok' ] ifFalse: [ 'FAILED' ])
		, ' (full GCs ' , ((report collect: [ :each | each fourth printString ]) inject: '' into: [ :all :each |
			all isEmpty ifTrue: [ each ] ifFalse: [ all , '/' , each ] ]) , ')' ].
