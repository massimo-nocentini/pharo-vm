"Lane 87-pcre2: the SUnit tests of PCRE2, or a time-sliced catastrophic search.

	PCRE2_LANE_STEP=suite pharo --headless Pharo.image --no-default-preferences st --quit pcre2-lane.st

 On an image into which plugins/PCRE2Plugin/tests/load-pcre2.st loaded the groups Core and Tests
 of BaselineOfPCRE2.  PCRE2_LANE_STEP is suite (the default, also when the environment cannot be
 read, as in the REPL of the web check, which evaluates this file and prints the same lines) or
 slice.

 suite runs the test classes of the package PCRE2-Tests and prints

	PCRE2: free old space before <bytes>
	PCRE2-Tests: <run> run, <failures> failures, <errors> errors, <skipped> skipped, plugin <platform> <jit or interp>
	PCRE2: free old space after <bytes>
	PCRE2: grow 64 MiB ok, free old space <bytes>

 (the platform of the plugin, nil without it: the tests of the plugin skip themselves without it,
 and a skipped test is no failure), then each test that failed, raised an error or was skipped,
 as 'failed Class>>#selector', 'error ...' or 'skipped ...', one per line.  On WebAssembly the
 tests of the engine #jit skip (no JIT there), and PCRE2TestdataTest skips unless
 PCRE2_TESTDATA_DIR names PCRE2's testdata directory.  The C heap of the plugin never shrinks and
 grows into the window that old space needs, so after the whole suite Smalltalk
 growMemoryByAtLeast: 64 MiB must still succeed ('PCRE2: grow 64 MiB FAILED <why>' otherwise).

 slice runs, through the primitives, the search of docs/PCRE2.md (Blocking and time slices) that
 sets the threshold of the lane: '(\w+\s?)*$' with MULTILINE and newline ANYCRLF over 16 KiB of
 lines of 14 'a', an exclamation mark and a LF (each line one match, after a catastrophic try at each 'a'), with
 the limits of PCRE2MatchContext strict (match limit 100,000, heap limit 4,096 KiB) and the
 plugin's default time slice (20 ms on WebAssembly), and room for 2048 matches a call, so that
 only the slices end the calls.  PCRE2's interpreter cuts a search only between matches.  It
 stops after 3 INCOMPLETE answers (the search starts again from the first line when it ends
 sooner, up to 20 times), while a process of priority 50 counts the 2 ms Delays it waits (the ticks
 printed are those counted from the first call on), and prints

	PCRE2 slice: <calls> calls, <incomplete> INCOMPLETE, <matches> matches, <rounds> rounds, slowest <microseconds> us, ticks <n>, statistics <incompleteAnswers delta>, END calls 20 in <ms> ms, end ticks <n>

 or 'PCRE2 slice FAILED <why>'.  The lane checks the slowest call against its threshold and that
 the ticks advanced (the image ran another process between the calls).  Then 20 searches of
 '[a-z]+\d' over 200,000 characters without a digit, each one call that answers END, must let the
 ticker run too (end ticks): the plugin makes the next poll read the clock after every call, not
 only after INCOMPLETE (glue-1).  The classes go through
 the globals, so that the file compiles on any image.  No exclamation mark in this file: the
 chunk reader of st would split there."

| out lineEnd step testCase classes suite result primitives info free grown line
  ctx infoWords handle limits buffer lines answer start options window calls incomplete matches
  rounds slowest ticks ticksBefore ticker before stats endTicks endUs |
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
step := [ OSEnvironment current at: 'PCRE2_LANE_STEP' ifAbsent: [ nil ] ]
	on: Error
	do: [ :error | nil ].
(step isNil or: [ step isEmpty ]) ifTrue: [ step := 'suite' ].
primitives := Smalltalk globals at: #PCRE2Primitives.
info := primitives pluginInfo.

step = 'slice' ifTrue: [
	info ifNil: [
		out nextPutAll: 'PCRE2 slice FAILED no plugin'; nextPutAll: lineEnd; flush.
		Smalltalk exitFailure ].
	"the context words: newline ANYCRLF (5), JIT wanted (word 6)"
	ctx := WordArray new: 8.
	ctx at: 1 put: 5; at: 6 put: 1.
	infoWords := WordArray new: 16.
	handle := primitives primCompile: '(\w+\s?)*$' mode: 0 options: 16r400 context: ctx info: infoWords.
	(handle isInteger and: [ handle >= (1 bitShift: 56) ]) ifFalse: [
		out nextPutAll: 'PCRE2 slice FAILED the compile answers '; print: handle; nextPutAll: lineEnd; flush.
		Smalltalk exitFailure ].
	limits := (Smalltalk globals at: #PCRE2MatchContext) strict limitsWords.
	lines := String new: 16384 streamContents: [ :s |
		1024 timesRepeat: [
			s nextPutAll: (String new: 14 withAll: $a); nextPut: (Character value: 33); nextPut: Character lf ] ].
	buffer := WordArray new: 12 + (2048 * 2 * 2).
	before := (primitives primStatistics) at: 15.
	ticks := 0.
	ticker := [ [ (Delay forMilliseconds: 2) wait. ticks := ticks + 1 ] repeat ] forkAt: 50.
	calls := 0. incomplete := 0. matches := 0. rounds := 1. slowest := 0.
	start := 0. options := 0. window := 0.
	ticksBefore := ticks.
	[ | us |
		buffer at: 7 put: window.
		us := Time microsecondClockValue.
		answer := primitives primScan: handle subject: lines from: start options: options
			limits: limits max: 2048 into: buffer.
		us := Time microsecondClockValue - us.
		calls := calls + 1.
		slowest := slowest max: us.
		(answer isInteger and: [ answer between: 0 and: 2 ]) ifFalse: [
			ticker terminate.
			out nextPutAll: 'PCRE2 slice FAILED the search answers '; print: answer;
				nextPutAll: ' at '; print: start; nextPutAll: lineEnd; flush.
			Smalltalk exitFailure ].
		matches := matches + (buffer at: 1).
		answer = 2 ifTrue: [ incomplete := incomplete + 1 ].
		answer = 0
			ifTrue: [
				rounds := rounds + 1.
				start := 0. options := 0. window := 0 ]
			ifFalse: [ start := buffer at: 2. options := buffer at: 3. window := buffer at: 7 ].
		incomplete < 3 and: [ rounds <= 20 ] ] whileTrue.
	primitives primFree: handle.
	stats := (primitives primStatistics) at: 15.
	"20 searches that each answer END in one call (no match): the ticker runs during them too"
	handle := primitives primCompile: '[a-z]+\d' mode: 0 options: 0 context: ctx info: infoWords.
	lines := String new: 200000 withAll: $a.
	1 to: lines size by: 50 do: [ :i | lines at: i put: $  ].
	endTicks := ticks.
	endUs := Time microsecondClockValue.
	20 timesRepeat: [
		buffer at: 7 put: 0.
		answer := primitives primScan: handle subject: lines from: 0 options: 0
			limits: limits max: 2048 into: buffer.
		answer = 0 ifFalse: [
			ticker terminate.
			out nextPutAll: 'PCRE2 slice FAILED the END search answers '; print: answer; nextPutAll: lineEnd; flush.
			Smalltalk exitFailure ] ].
	endUs := Time microsecondClockValue - endUs.
	endTicks := ticks - endTicks.
	ticker terminate.
	primitives primFree: handle.
	out
		nextPutAll: 'PCRE2 slice: '; print: calls; nextPutAll: ' calls, ';
		print: incomplete; nextPutAll: ' INCOMPLETE, ';
		print: matches; nextPutAll: ' matches, ';
		print: rounds; nextPutAll: ' rounds, slowest ';
		print: slowest; nextPutAll: ' us, ticks ';
		print: ticks - ticksBefore; nextPutAll: ', statistics ';
		print: stats - before; nextPutAll: ', END calls 20 in ';
		print: endUs // 1000; nextPutAll: ' ms, end ticks ';
		print: endTicks; nextPutAll: lineEnd; flush.
	Smalltalk snapshot: false andQuit: true ].

free := [ :what |
	out
		nextPutAll: 'PCRE2: free old space ';
		nextPutAll: what;
		nextPutAll: ' ';
		print: (Smalltalk vm parameterAt: 54);
		nextPutAll: lineEnd;
		flush ].
free value: 'before'.
testCase := Smalltalk globals at: #TestCase.
classes := (Smalltalk globals allClasses select: [ :each |
	each package notNil
		and: [ each package name asString = 'PCRE2-Tests'
		and: [ (each inheritsFrom: testCase)
		and: [ each isAbstract not ] ] ] ])
	asSortedCollection: [ :a :b | a name <= b name ].
suite := TestSuite named: 'PCRE2-Tests'.
classes do: [ :each | suite addTests: each suite tests ].
result := suite run.
out
	nextPutAll: 'PCRE2-Tests: ';
	print: result runCount;
	nextPutAll: ' run, ';
	print: result failureCount;
	nextPutAll: ' failures, ';
	print: result errorCount;
	nextPutAll: ' errors, ';
	print: result skippedCount;
	nextPutAll: ' skipped, plugin '.
info
	ifNil: [ out nextPutAll: 'nil' ]
	ifNotNil: [
		out
			print: (info at: 4);
			nextPutAll: ((info at: 5) = 0 ifTrue: [ ' jit' ] ifFalse: [ ' interp' ]) ].
out nextPutAll: lineEnd; flush.
free value: 'after'.
grown := [ Smalltalk growMemoryByAtLeast: 64 * 1024 * 1024. nil ]
	on: Error
	do: [ :error | error description ].
line := grown
	ifNil: [ 'PCRE2: grow 64 MiB ok, free old space ' , (Smalltalk vm parameterAt: 54) printString ]
	ifNotNil: [ :why | 'PCRE2: grow 64 MiB FAILED ' , why ].
out nextPutAll: line; nextPutAll: lineEnd.
{ 'failed' -> result failures. 'error' -> result errors. 'skipped' -> result skipped } do: [ :kind |
	kind value asArray do: [ :each |
		out
			nextPutAll: kind key;
			nextPutAll: ' ';
			nextPutAll: each printString;
			nextPutAll: lineEnd ] ].
out flush.
