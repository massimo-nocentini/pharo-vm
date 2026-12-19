"
SUnit test suite for isolated LibUVPlugin covering:
  - Timers
  - uv_spawn subprocesses (stdout, stderr, exit codes)
  - uv_fs_event filesystem watchers
  - Async FS (write, read, stat, scandir)
  - Async DNS (localhost)
  - Unix domain socket pipes (listen, accept, connect, echo)
"
Class {
	#name : 'LibUVTest',
	#superclass : 'TestCase',
	#instVars : [
		'loop'
	],
	#category : 'LibUV-Tests',
	#package : 'LibUV-Tests'
}

{ #category : 'running' }
LibUVTest >> setUp [

	super setUp.
	loop := LibUVLoop new.
	loop start
]

{ #category : 'running' }
LibUVTest >> tearDown [

	loop ifNotNil: [ loop stop ].
	super tearDown
]

{ #category : 'tests' }
LibUVTest >> testAsyncDnsLocalhost [

	| ev ips |
	ev := loop resolveHost: 'localhost' timeoutMs: 5000.
	self assert: ev second equals: 9.
	self assert: ev third >= 1.
	ips := ev fifth utf8Decoded.
	self assert: ((ips includesSubstring: '127.0.0.1') or: [ ips includesSubstring: '::1' ])
]

{ #category : 'tests' }
LibUVTest >> testAsyncFsWriteReadStatScandir [

	| tmpDir tmpFile wr rd st sc |
	tmpDir := FileLocator temp / ('pharo-libuv-test-' , UUID new asString36).
	tmpDir ensureCreateDirectory.
	tmpFile := tmpDir / 'hello.txt'.
	[
		wr := loop writeFile: tmpFile fullName bytes: 'hello libuv!' asByteArray timeoutMs: 5000.
		self assert: wr third equals: 12.

		rd := loop readFile: tmpFile fullName maxBytes: 0 timeoutMs: 5000.
		self assert: rd third equals: 12.
		self assert: rd fifth utf8Decoded equals: 'hello libuv!'.

		st := loop stat: tmpFile fullName timeoutMs: 5000.
		self assert: st third equals: 0.
		self assert: st fourth equals: 12.

		sc := loop scandir: tmpDir fullName timeoutMs: 5000.
		self assert: sc third >= 1.
		self assert: (sc fifth utf8Decoded includesSubstring: 'hello.txt')
	] ensure: [ tmpDir ensureDeleteAll ]
]

{ #category : 'tests' }
LibUVTest >> testFsEventWatcher [

	| tmpDir sem seen hid |
	tmpDir := FileLocator temp / ('pharo-libuv-watch-' , UUID new asString36).
	tmpDir ensureCreateDirectory.
	sem := Semaphore new.
	seen := nil.
	[
		hid := loop watchPath: tmpDir fullName flags: 0 do: [ :ev |
			ev second = 4 ifTrue: [
				seen := ev.
				sem signal ] ].
		(Delay forMilliseconds: 50) wait.
		(tmpDir / 'triggered.txt') writeStreamDo: [ :s | s nextPutAll: 'ping' ].
		self deny: (sem waitTimeoutMilliseconds: 5000).
		self assert: seen notNil.
		self assert: seen third > 0.
		loop closeHandle: hid
	] ensure: [ tmpDir ensureDeleteAll ]
]

{ #category : 'tests' }
LibUVTest >> testInfo [

	| info |
	info := LibUVLoop info.
	self assert: info first equals: 1.
	self assert: info second equals: 'LibUVPlugin'.
	self assert: (info at: 4) equals: true
]

{ #category : 'tests' }
LibUVTest >> testPipeEcho [

	| sockPath done echoed srvId cliId |
	sockPath := (FileLocator temp / ('pharo-uv-pipe-' , UUID new asString36 , '.sock')) fullName.
	sockPath asFileReference ensureDelete.
	done := Semaphore new.
	echoed := nil.
	[
		srvId := loop pipeListen: sockPath backlog: 8 onAccept: [ :ev |
			ev second = 11 ifTrue: [
				| acceptedId |
				acceptedId := ev fourth.
				loop registerHandler: [ :cev |
					(cev second = 3 and: [ cev third > 0 ]) ifTrue: [
						loop pipeWrite: acceptedId bytes: cev fifth ] ]
					forHandle: acceptedId ] ].
		(Delay forMilliseconds: 50) wait.
		cliId := loop pipeConnect: sockPath onEvent: [ :ev |
			ev second = 10 ifTrue: [
				loop pipeWrite: cliId bytes: 'ping-uv-pipe' asByteArray ].
			(ev second = 3 and: [ ev third > 0 ]) ifTrue: [
				echoed := ev fifth utf8Decoded.
				done signal ] ].
		self deny: (done waitTimeoutMilliseconds: 5000).
		self assert: echoed equals: 'ping-uv-pipe'.
		loop closeHandle: cliId.
		loop closeHandle: srvId
	] ensure: [ sockPath asFileReference ensureDelete ]
]

{ #category : 'tests' }
LibUVTest >> testSpawnSubprocess [

	| res |
	res := loop runCommand: '/bin/sh' args: #( '-c' 'echo out-ok; echo err-ok >&2; exit 7' ) timeoutMs: 5000.
	self assert: (res at: #exitStatus) equals: 7.
	self assert: (res at: #stdout) trimBoth equals: 'out-ok'.
	self assert: (res at: #stderr) trimBoth equals: 'err-ok'
]

{ #category : 'tests' }
LibUVTest >> testSpawnMissingExecutableCleansUpWithoutUaf [
	"Regression test for C1: failed uv_spawn (ENOENT) must uv_close proc cleanly and allow clean stop/restart."

	| res |
	res := loop runCommand: '/nonexistent_pharo_uv_binary_xyz' args: #(  ) timeoutMs: 5000.
	self assert: (res at: #exitStatus) < 0.
	loop stop.
	loop start.
	res := loop runCommand: '/bin/sh' args: #( '-c' 'echo alive' ) timeoutMs: 5000.
	self assert: (res at: #exitStatus) equals: 0.
	self assert: (res at: #stdout) trimBoth equals: 'alive'
]

{ #category : 'tests' }
LibUVTest >> testTimer [

	| sem fired hid |
	sem := Semaphore new.
	fired := false.
	hid := loop timerAfter: 25 repeat: 0 do: [ :ev |
		ev second = 1 ifTrue: [
			fired := true.
			sem signal ] ].
	self deny: (sem waitTimeoutMilliseconds: 5000).
	self assert: fired.
	loop closeHandle: hid
]
