"Lane 88-sqlite, check callbacks: the image's blocks inside SQLite (sqlite.st's group Callbacks) where the
 SQLitePlugin cannot call back.  WebAssembly has no backend of the callback kit (docs/CallbackKit.md), so
 every registration must signal CallbackKitUnavailable and the connection must work as without the group.

	SQLITE_PLUGIN_DIR=<repository>/plugins/SQLitePlugin VPP_DIR=<repository>/plugins/UtilsPlugin/vm-plugins-primitives.st \
	pharo --headless Pharo.image --no-default-preferences st --quit sqlite-callbacks-lane.st

 On an image into which plugins/SQLitePlugin/tests/load-sqlite.st loaded the groups Core and Tests of
 BaselineOfSQLite.  It loads, with Metacello, the group Callbacks of vm-plugins-primitives.st (the
 package CallbackKit) from VPP_DIR and the groups Callbacks and CallbacksTests of sqlite.st (the
 packages SQLite-Callbacks and SQLite-Callbacks-Tests) from SQLITE_PLUGIN_DIR/sqlite.st, then tries
 each registration on an in-memory connection, runs a query on it, runs SQLiteCallbackTest (only
 testUnavailable runs without a backend; the others skip themselves) and prints

	SQLite callbacks: backend <backend>, refused <n> of 6, query <answer>, <run> run, <failures> failures, <errors> errors, <skipped> skipped, testUnavailable <passed or not run>

 then each test that failed or raised an error, as 'failed Class>>#selector' or 'error ...'.  Anything
 that goes wrong prints 'SQLite callbacks FAILED <why>'.  The classes go through the globals, so that
 the file compiles on any image.  No exclamation mark in this file: the chunk reader of st would split
 there."

| out lineEnd environment vpp plugin load kit primitives sqlite unavailable db refused registrations answer testClass result passed |
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
environment := [ :name | [ OSEnvironment current at: name ifAbsent: [ nil ] ] on: Error do: [ :error | nil ] ].
vpp := environment value: 'VPP_DIR'.
plugin := environment value: 'SQLITE_PLUGIN_DIR'.
(vpp isNil or: [ plugin isNil ]) ifTrue: [
	out nextPutAll: 'SQLite callbacks FAILED VPP_DIR and SQLITE_PLUGIN_DIR must be set'; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
load := [ :baseline :directory :groups |
	[ [ Metacello new
		baseline: baseline;
		repository: 'tonel://' , (directory asFileReference / 'src') fullName;
		load: groups ]
		on: Warning
		do: [ :warning | warning resume ] ]
		on: Error
		do: [ :error |
			out nextPutAll: 'SQLite callbacks FAILED loading ' , baseline , ' ' , groups printString , ': ' , error description; nextPutAll: lineEnd; flush.
			Smalltalk exitFailure ] ].
load value: 'VMPluginsPrimitives' value: vpp value: #( 'Callbacks' ).
load value: 'SQLite' value: plugin , '/sqlite.st' value: #( 'Callbacks' 'CallbacksTests' ).
kit := Smalltalk globals at: #CallbackKit.
primitives := Smalltalk globals at: #SQLitePrimitives.
sqlite := Smalltalk globals at: #SQLite.
unavailable := Smalltalk globals at: #CallbackKitUnavailable.
db := sqlite memory.
db timeout: 10 seconds.
registrations := {
	[ db createFunction: 'f' arguments: 1 do: [ :x | x ] ].
	[ db createAggregate: 'a' arguments: 1 init: 0 step: [ :sum :x | sum + x ] final: [ :sum | sum ] ].
	[ db createAggregate: 'w' arguments: 1 init: 0 step: [ :sum :x | sum + x ] inverse: [ :sum :x | sum - x ] value: [ :sum | sum ] final: [ :sum | sum ] ].
	[ db createCollation: 'c' do: [ :a :b | 0 ] ].
	[ db authorizer: [ :action | #ok ] ].
	[ db progressEvery: 100 do: [ true ] ] }.
refused := registrations inject: 0 into: [ :count :each |
	count + ([ each value. 0 ] on: unavailable do: [ :error | error return: 1 ]) ].
answer := [ db valueOf: 'SELECT 41 + 1' ] on: Error do: [ :error | error description ].
db callbacks ifNotNil: [ answer := 'callbacks left on the connection' ].
db close.
testClass := Smalltalk globals at: #SQLiteCallbackTest.
result := testClass suite run.
passed := (result passed collect: [ :each | each selector ]) includes: #testUnavailable.
out
	nextPutAll: 'SQLite callbacks: backend '; print: (kit backendFor: primitives);
	nextPutAll: ', refused '; print: refused; nextPutAll: ' of '; print: registrations size;
	nextPutAll: ', query '; print: answer;
	nextPutAll: ', '; print: result runCount; nextPutAll: ' run, ';
	print: result failureCount; nextPutAll: ' failures, ';
	print: result errorCount; nextPutAll: ' errors, ';
	print: result skippedCount; nextPutAll: ' skipped, testUnavailable ';
	nextPutAll: (passed ifTrue: [ 'passed' ] ifFalse: [ 'not run' ]);
	nextPutAll: lineEnd.
result failures do: [ :each | out nextPutAll: 'failed '; print: each class; nextPutAll: '>>#'; nextPutAll: each selector; nextPutAll: lineEnd ].
result errors do: [ :each | out nextPutAll: 'error '; print: each class; nextPutAll: '>>#'; nextPutAll: each selector; nextPutAll: lineEnd ].
out flush
