"run-bench.st - the 12 microbenchmarks that compare the hybrid LLVM VM with
Cogit.  scripts/compare-cogit-hybrid.sh runs it, one VM process for each
benchmark, VM and round:

	BENCH=<name> BENCH_MODE=<mode> pharo --headless X.image \
		--no-default-preferences st run-bench.st --quit

	BENCH       the benchmark, a selector of the list below, or 'list': writes
	            their names, one LIST line each, and runs nothing
	BENCH_MODE  how LLVMOrcEngine (llvm.st) takes part; the modes other than
	            'none' need the VM's LLVMOrcPlugin and an image with llvm.st:
		none      not at all (the caller sets PHARO_LLVM_ORC=0; the default)
		shipped   as the image starts it; 10 more warm-up runs, 0.7 s apart
		idle      the same, with PHARO_LLVM_ORC_IDLE=1 set by the caller: the
		          background worker of an interactive image, forced headless
		kernel    the method of the benchmark, compiled at -O3 and installed
		adaptive  12 rounds of the promotion of the hot methods, each followed by a run

Each benchmark runs 3 times to warm up, then the mode is set up, then it runs
twice more, then BENCH_SAMPLES times (default 9) timed with the microsecond
clock, each after a garbage collection.  Writes one line, tab-separated:

	RESULT <name> <mode> <samples in ms, comma-separated> <printString of the answer> <ms of set-up> <what the set-up says>

Every benchmark answers a value that must be the same on every VM."

| env name mode samples say sources names cls instance run answer engine setupMs info times |
env := OSEnvironment current.
say := [ :string | Stdio stdout nextPutAll: string; lf; flush ].
name := env at: 'BENCH' ifAbsent: [ '' ].
mode := env at: 'BENCH_MODE' ifAbsent: [ 'none' ].
samples := (env at: 'BENCH_SAMPLES' ifAbsent: [ '9' ]) asInteger.

sources := #(
'fib32
	^ 32 benchFib'
'sort500k
	| r |
	r := Random seed: 42.
	^ (((1 to: 500000) collect: [ :i | r nextInteger: 1000000 ]) asArray sort: [ :a :b | a < b ]) hash'
'dict300k
	| d s |
	d := Dictionary new.
	1 to: 300000 do: [ :i | d at: i * 7 put: i ].
	s := 0.
	1 to: 300000 do: [ :i | s := s + (d at: i * 7) ].
	^ s'
'collectInject1M
	| z |
	5 timesRepeat: [
		z := ((1 to: 1000000) collect: [ :x | x * 2 ]) inject: 0 into: [ :a :b | a + b ] ].
	^ z'
'strings
	| ws |
	ws := String new writeStream.
	1 to: 200000 do: [ :i | ws print: i; space ].
	^ (ws contents substrings: '' '') size'
'fact2000
	| z |
	5 timesRepeat: [ z := 2000 factorial printString size ].
	^ z'
'floatloop
	| s |
	s := 0.0.
	1 to: 5000000 do: [ :i | s := s + (i asFloat * 0.5) ].
	^ s'
'opalCompile
	| n |
	n := 0.
	Collection methods , OrderedCollection methods , String methods , Integer methods do: [ :m |
		n := n + 1.
		m methodClass compiler parse: m sourceCode ].
	^ n'
'exceptions
	| z |
	50000 timesRepeat: [ z := [ Error signal ] on: Error do: [ :e | e return: 1 ] ].
	^ z'
'ensureNLR
	| z |
	1000000 timesRepeat: [ z := #( 1 2 3 ) detect: [ :x | x > 1 ] ].
	^ z'
'procSwitch
	| a b n |
	a := Semaphore new.
	b := Semaphore new.
	n := 200000.
	[ n timesRepeat: [ a wait. b signal ] ] fork.
	n timesRepeat: [ a signal. b wait ].
	^ n'
'allocation
	1 to: 10000000 do: [ :i | Object new ].
	^ 1' ).
names := sources collect: [ :source | source lines first ].

name = 'list' ifTrue: [
	names do: [ :each | say value: 'LIST ' , each ].
	Smalltalk snapshot: false andQuit: true ].

[
	(names includes: name) ifFalse: [ self error: 'no benchmark ''' , name , '''' ].
	(#( 'none' 'shipped' 'idle' 'kernel' 'adaptive' ) includes: mode) ifFalse: [
		self error: 'no mode ''' , mode , '''' ].
	cls := (Object << #CogitHybridBench slots: #(  ); package: 'CogitHybridBench') install.
	sources do: [ :source | cls compile: source ].
	instance := cls new.
	run := [ instance perform: name asSymbol ].
	3 timesRepeat: [ run value ].

	info := ''.
	setupMs := 0.
	mode = 'none' ifFalse: [
		engine := (Smalltalk globals
			at: #LLVMOrcEngine
			ifAbsent: [ self error: 'mode ' , mode , ': no LLVMOrcEngine in this image (llvm.st is not loaded)' ]) default.
		engine isAvailable ifFalse: [
			self error: 'mode ' , mode , ': this VM has no LLVMOrcPlugin' ].
		setupMs := Time millisecondsToRun: [
			(#( 'shipped' 'idle' ) includes: mode) ifTrue: [
				info := 'enabled=' , engine isEnabled printString
				, ' adaptive=' , engine autoPromoteAdaptive printString
				, ' idle=' , engine autoStartIdleOnResume printString.
				10 timesRepeat: [ run value. (Delay forMilliseconds: 700) wait ] ].
			mode = 'kernel' ifTrue: [
				engine enable.
				engine compileAndInstall: cls >> name asSymbol optLevel: 3 ].
			mode = 'adaptive' ifTrue: [
				engine enable.
				info := 'promoted/considered='.
				12 timesRepeat: [
					| promotion |
					promotion := engine promoteAdaptiveHotMethods.
					engine upgradeHotInstalledMethods.
					info := info , (promotion at: #promoted) printString , '/'
						, (promotion at: #considered) printString , ' '.
					run value ] ] ] ].

	2 timesRepeat: [ run value ].
	times := (1 to: samples) collect: [ :i |
		| started |
		Smalltalk garbageCollect.
		started := Time microsecondClockValue.
		answer := run value.
		(Time microsecondClockValue - started) / 1000.0 ].
	engine ifNotNil: [
		info := info , ' live=' , engine installedMethods size printString ].

	say value: (String tab join: {
		'RESULT'. name. mode.
		(',' join: (times collect: [ :each | each printShowingDecimalPlaces: 3 ])).
		answer printString. setupMs printString. info trimBoth })
] on: Error do: [ :error |
	Stdio stderr nextPutAll: 'run-bench: ' , error description asString; lf; flush.
	Smalltalk exitFailure ].
