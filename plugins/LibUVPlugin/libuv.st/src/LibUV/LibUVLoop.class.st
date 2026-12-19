"
Isolated Pharo wrapper around LibUVPlugin (libuv 1.53.0 dedicated uv_run thread
+ completion ring + 1 external semaphore; does not replace core aioPoll).

Unlocks cross-platform:
  - Timers (startTimerAfter:repeat:do:)
  - Subprocesses (runCommand:args:timeoutMs:) via uv_spawn
  - Filesystem watchers (watchPath:do:) via uv_fs_event
  - Async FS (statAsync:, scandirAsync:, readFileAsync:, writeFileAsync:bytes:)
  - Async DNS (resolveHost:) via uv_getaddrinfo
  - Unix domain sockets / Windows named pipes (pipeListen:onAccept:, pipeConnect:onData:)
"
Class {
	#name : 'LibUVLoop',
	#superclass : 'Object',
	#instVars : [
		'semaphore',
		'semaphoreIndex',
		'dispatchProcess',
		'handlers',
		'mutex',
		'running'
	],
	#classVars : [
		'Default'
	],
	#category : 'LibUV',
	#package : 'LibUV'
}

{ #category : 'accessing' }
LibUVLoop class >> default [

	Default ifNil: [ Default := self new ].
	^ Default
]

{ #category : 'primitives' }
LibUVLoop class >> info [
	<primitive: 'primitiveInfo' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'class initialization' }
LibUVLoop class >> initialize [

	SessionManager default registerSystemClassNamed: self name
]

{ #category : 'system startup' }
LibUVLoop class >> shutDown: quitting [

	Default ifNotNil: [ Default stop ]
]

{ #category : 'system startup' }
LibUVLoop class >> startUp: resuming [

	resuming ifTrue: [
		Default ifNotNil: [ Default resetAfterSnapshot ] ]
]

{ #category : 'lifecycle' }
LibUVLoop >> closeHandle: handleId [

	mutex critical: [ handlers removeKey: handleId ifAbsent: [ ] ].
	^ self primitiveCloseHandle: handleId
]

{ #category : 'private' }
LibUVLoop >> dispatchLoop [

	[ running ] whileTrue: [
		| events |
		events := self primitivePollEvents: 256.
		events isEmpty
			ifTrue: [ semaphore waitTimeoutMilliseconds: 50 ]
			ifFalse: [
				events do: [ :ev |
					| hid cb |
					hid := ev first.
					cb := mutex critical: [ handlers at: hid ifAbsent: [ nil ] ].
					cb ifNotNil: [ cb value: ev ] ] ] ]
]

{ #category : 'lifecycle' }
LibUVLoop >> ensureStarted [

	running ifTrue: [ ^ self ].
	self start
]

{ #category : 'initialize-release' }
LibUVLoop >> initialize [

	super initialize.
	handlers := Dictionary new.
	mutex := Semaphore forMutualExclusion.
	running := false
]

{ #category : 'pipes' }
LibUVLoop >> pipeConnect: pipePath onEvent: aBlock [

	self ensureStarted.
	^ mutex critical: [
		| hid |
		hid := self primitivePipeConnect: pipePath.
		handlers at: hid put: aBlock.
		hid ]
]

{ #category : 'pipes' }
LibUVLoop >> pipeListen: pipePath backlog: backlog onAccept: acceptBlock [

	self ensureStarted.
	^ mutex critical: [
		| hid |
		hid := self primitivePipeListen: pipePath backlog: backlog.
		handlers at: hid put: acceptBlock.
		hid ]
]

{ #category : 'pipes' }
LibUVLoop >> pipeWrite: handleId bytes: bytesOrString [

	^ self primitivePipeWrite: handleId bytes: bytesOrString
]

{ #category : 'primitives' }
LibUVLoop >> primitiveCloseHandle: handleId [
	<primitive: 'primitiveCloseHandle' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveFsEventStart: path flags: flags [
	<primitive: 'primitiveFsEventStart' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveFsReadFile: path maxBytes: maxBytes [
	<primitive: 'primitiveFsReadFile' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveFsScandir: path [
	<primitive: 'primitiveFsScandir' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveFsStat: path [
	<primitive: 'primitiveFsStat' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveFsWriteFile: path bytes: bytes [
	<primitive: 'primitiveFsWriteFile' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveGetAddrInfo: host service: serviceOrNil [
	<primitive: 'primitiveGetAddrInfo' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitivePipeConnect: pipePath [
	<primitive: 'primitivePipeConnect' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitivePipeListen: pipePath backlog: backlog [
	<primitive: 'primitivePipeListen' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitivePipeWrite: handleId bytes: bytes [
	<primitive: 'primitivePipeWrite' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitivePollEvents: maxEvents [
	<primitive: 'primitivePollEvents' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveProcessKill: handleId signal: signum [
	<primitive: 'primitiveProcessKill' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveSpawn: executable args: argsArray cwd: cwdOrNil env: envOrNil [
	<primitive: 'primitiveSpawn' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveStart: semaIndex [
	<primitive: 'primitiveStart' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveStop [
	<primitive: 'primitiveStop' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
LibUVLoop >> primitiveTimerStart: timeoutMs repeat: repeatMs [
	<primitive: 'primitiveTimerStart' module: 'LibUVPlugin'>
	self primitiveFailed
]

{ #category : 'async-fs' }
LibUVLoop >> readFile: path maxBytes: maxBytes timeoutMs: timeoutMs [

	| done result hid |
	self ensureStarted.
	done := Semaphore new.
	result := nil.
	mutex critical: [
		hid := self primitiveFsReadFile: path maxBytes: maxBytes.
		handlers at: hid put: [ :ev |
			result := ev.
			mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
			done signal ] ].
	(done waitTimeoutMilliseconds: timeoutMs) ifTrue: [
		mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
		self error: 'LibUV readFile timed out' ].
	^ result
]

{ #category : 'pipes' }
LibUVLoop >> registerHandler: aBlock forHandle: handleId [

	mutex critical: [ handlers at: handleId put: aBlock ]
]

{ #category : 'lifecycle' }
LibUVLoop >> resetAfterSnapshot [

	running := false.
	dispatchProcess := nil.
	semaphoreIndex := nil.
	semaphore := nil.
	handlers := Dictionary new.
	mutex := Semaphore forMutualExclusion
]

{ #category : 'async-dns' }
LibUVLoop >> resolveHost: hostString timeoutMs: timeoutMs [

	| done result hid |
	self ensureStarted.
	done := Semaphore new.
	result := nil.
	mutex critical: [
		hid := self primitiveGetAddrInfo: hostString service: nil.
		handlers at: hid put: [ :ev |
			result := ev.
			mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
			done signal ] ].
	(done waitTimeoutMilliseconds: timeoutMs) ifTrue: [
		mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
		self error: 'LibUV getaddrinfo timed out' ].
	^ result
]

{ #category : 'subprocesses' }
LibUVLoop >> runCommand: executable args: argsArray timeoutMs: timeoutMs [
	"Spawn subprocess via uv_spawn and answer a Dictionary with #exitStatus, #termSignal, #stdout, #stderr."

	| done stdoutStream stderrStream exitStatus termSignal gotExit outEof errEof hid checkDone |
	self ensureStarted.
	done := Semaphore new.
	stdoutStream := WriteStream on: ByteArray new.
	stderrStream := WriteStream on: ByteArray new.
	exitStatus := nil.
	termSignal := 0.
	gotExit := false.
	outEof := false.
	errEof := false.
	checkDone := [
		(gotExit and: [ outEof and: [ errEof ] ]) ifTrue: [
			mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
			done signal ] ].
	mutex critical: [
		hid := self primitiveSpawn: executable args: argsArray cwd: nil env: nil.
		handlers at: hid put: [ :ev |
			| kind status pay |
			kind := ev second.
			status := ev third.
			pay := ev fifth.
			kind = 13 ifTrue: [
				status > 0
					ifTrue: [ pay ifNotNil: [ stdoutStream nextPutAll: pay ] ]
					ifFalse: [ outEof := true ] ].
			kind = 14 ifTrue: [
				status > 0
					ifTrue: [ pay ifNotNil: [ stderrStream nextPutAll: pay ] ]
					ifFalse: [ errEof := true ] ].
			kind = 2 ifTrue: [
				exitStatus := status.
				termSignal := ev fourth.
				gotExit := true.
				termSignal < 0 ifTrue: [ outEof := true. errEof := true ] ].
			checkDone value ] ].
	(done waitTimeoutMilliseconds: timeoutMs) ifTrue: [
		mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
		[ self primitiveProcessKill: hid signal: 9 ] on: Error do: [ ].
		self error: 'LibUV spawn timed out' ].
	^ Dictionary new
		  at: #exitStatus put: exitStatus;
		  at: #termSignal put: termSignal;
		  at: #stdout put: stdoutStream contents utf8Decoded;
		  at: #stderr put: stderrStream contents utf8Decoded;
		  yourself
]

{ #category : 'async-fs' }
LibUVLoop >> scandir: path timeoutMs: timeoutMs [

	| done result hid |
	self ensureStarted.
	done := Semaphore new.
	result := nil.
	mutex critical: [
		hid := self primitiveFsScandir: path.
		handlers at: hid put: [ :ev |
			result := ev.
			mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
			done signal ] ].
	(done waitTimeoutMilliseconds: timeoutMs) ifTrue: [
		mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
		self error: 'LibUV scandir timed out' ].
	^ result
]

{ #category : 'lifecycle' }
LibUVLoop >> start [

	running ifTrue: [ ^ self ].
	semaphore := Semaphore new.
	semaphoreIndex := Smalltalk registerExternalObject: semaphore.
	[
		self primitiveStart: semaphoreIndex.
		running := true.
		dispatchProcess := [ self dispatchLoop ]
			forkAt: Processor highIOPriority
			named: 'LibUVPlugin Dispatcher' ]
		ifCurtailed: [
			running := false.
			semaphore ifNotNil: [ Smalltalk unregisterExternalObject: semaphore ].
			semaphore := nil.
			semaphoreIndex := nil ]
]

{ #category : 'async-fs' }
LibUVLoop >> stat: path timeoutMs: timeoutMs [

	| done result hid |
	self ensureStarted.
	done := Semaphore new.
	result := nil.
	mutex critical: [
		hid := self primitiveFsStat: path.
		handlers at: hid put: [ :ev |
			result := ev.
			mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
			done signal ] ].
	(done waitTimeoutMilliseconds: timeoutMs) ifTrue: [
		mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
		self error: 'LibUV stat timed out' ].
	^ result
]

{ #category : 'lifecycle' }
LibUVLoop >> stop [

	running ifFalse: [ ^ self ].
	running := false.
	[ self primitiveStop ] on: Error do: [ ].
	semaphore ifNotNil: [ semaphore signal ].
	dispatchProcess ifNotNil: [
		dispatchProcess terminate.
		dispatchProcess := nil ].
	semaphoreIndex ifNotNil: [
		Smalltalk unregisterExternalObject: semaphore.
		semaphoreIndex := nil ].
	semaphore := nil.
	mutex critical: [ handlers removeAll ]
]

{ #category : 'timers' }
LibUVLoop >> timerAfter: timeoutMs repeat: repeatMs do: aBlock [

	self ensureStarted.
	^ mutex critical: [
		| hid |
		hid := self primitiveTimerStart: timeoutMs repeat: repeatMs.
		handlers at: hid put: aBlock.
		hid ]
]

{ #category : 'fs-events' }
LibUVLoop >> watchPath: path flags: flags do: aBlock [

	self ensureStarted.
	^ mutex critical: [
		| hid |
		hid := self primitiveFsEventStart: path flags: flags.
		handlers at: hid put: aBlock.
		hid ]
]

{ #category : 'async-fs' }
LibUVLoop >> writeFile: path bytes: bytes timeoutMs: timeoutMs [

	| done result hid |
	self ensureStarted.
	done := Semaphore new.
	result := nil.
	mutex critical: [
		hid := self primitiveFsWriteFile: path bytes: bytes.
		handlers at: hid put: [ :ev |
			result := ev.
			mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
			done signal ] ].
	(done waitTimeoutMilliseconds: timeoutMs) ifTrue: [
		mutex critical: [ handlers removeKey: hid ifAbsent: [ ] ].
		self error: 'LibUV writeFile timed out' ].
	^ result
]
