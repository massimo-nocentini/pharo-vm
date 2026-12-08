"The command channel of the web VMs, image side (SPIKE, Phase 4 item 1).

 JavaScript calls into the running image: Module.webChannel.call(bytes) of
 packaging/emscripten/host/web-channel.js queues the call and signals the external
 semaphore that WebChannel registered with primitiveChannelOpen of the WebHostPlugin;
 the dispatcher, a process at userSchedulingPriority + 1, takes the messages with
 primitiveChannelNext and answers every call with primitiveChannelReply.  It waits on
 the semaphore, and never polls.

 A call is JSON, {""op"": name, ""args"": anything}; the answer is JSON too, with a
 status: 0 the value, 1 the error that the handler raised, 2 a request that is not
 JSON, 3 no handler of that name.  A handler is a one-argument block, registered
 under a name with a mode:
   #now   it runs in the dispatcher, above the UI and the user's code: it must be
          quick, and must not wait or touch the UI;
   #fork  it runs in a process of its own at userSchedulingPriority, which a cancel
          (or a timeout of the caller) terminates;
   #ui    it runs in the UI process, deferred to the next cycle of the world.
 At most MaxRunning calls run at once; the other calls wait in the queue of
 JavaScript (back pressure); cancels are always taken.

 It files in with Pharo 12 and Pharo 15 (every method has a methodsFor: section of its
 own, as in web-repl.st).  The REPL, the notebook kernel and the world load it at
 every boot; an image that saved it starts it again from its startUp:."

| shared |
shared := { #Dispatcher. #ChannelSemaphore. #Handlers. #Running. #MaxRunning. #Full. #Session. #Counts }.
((Smalltalk hasClassNamed: #WebChannel) and: [ (Smalltalk at: #WebChannel) classVarNames asSet = shared asSet ])
	ifFalse: [
		(Object << #WebChannel
			sharedVariables: shared;
			package: 'WebChannel') install ]!

!WebChannel class methodsFor: 'running'!
start
	"Open the channel, or open it again: at every boot, and after a snapshot in the
	 startUp: of a new session.  Never terminate the active process"

	| semaphore index |
	Dispatcher ifNotNil: [ :process |
		process == Processor activeProcess ifFalse: [ process terminate ] ].
	ChannelSemaphore ifNotNil: [ :old | Smalltalk unregisterExternalObject: old ].
	Handlers ifNil: [ self registerDefaults ].
	Running := Dictionary new.
	MaxRunning ifNil: [ MaxRunning := 64 ].
	Full := false.
	Counts := Dictionary new.
	Session := Smalltalk session.
	SessionManager default registerUserClassNamed: self name.
	semaphore := ChannelSemaphore := Semaphore new.
	index := Smalltalk registerExternalObject: semaphore.
	Dispatcher := [ self dispatchOn: semaphore ]
		forkAt: self priority
		named: 'WebChannel dispatcher'.
	(self primOpen: index) == true ifFalse: [ self stop ]! !

!WebChannel class methodsFor: 'running'!
stop

	Dispatcher ifNotNil: [ :process |
		Dispatcher := nil.
		process == Processor activeProcess ifFalse: [ process terminate ] ].
	ChannelSemaphore ifNotNil: [ :old |
		ChannelSemaphore := nil.
		self primOpen: 0.
		Smalltalk unregisterExternalObject: old ]! !

!WebChannel class methodsFor: 'running'!
priority
	"Above the UI process and the user's code, below Stop's watcher
	 (userInterruptPriority)"

	^ Processor userSchedulingPriority + 1! !

!WebChannel class methodsFor: 'system startup'!
startUp: isImageStarting

	isImageStarting ifTrue: [ self start ]! !

!WebChannel class methodsFor: 'system startup'!
shutDown: quitting! !

!WebChannel class methodsFor: 'handlers'!
at: aName put: aBlock

	^ self at: aName mode: #fork put: aBlock! !

!WebChannel class methodsFor: 'handlers'!
at: aName mode: aSymbol put: aBlock

	(#(#now #fork #ui) includes: aSymbol) ifFalse: [ self error: 'mode #now, #fork or #ui' ].
	Handlers ifNil: [ Handlers := Dictionary new ].
	Handlers at: aName asString put: aSymbol -> aBlock.
	^ aBlock! !

!WebChannel class methodsFor: 'handlers'!
registerDefaults
	"The handlers of the spike: ping in the three modes, eval, and what the measures use"

	Handlers := Dictionary new.
	self
		at: 'ping' mode: #now put: [ :args | args ];
		at: 'ping-fork' mode: #fork put: [ :args | args ];
		at: 'ping-ui' mode: #ui put: [ :args | args ];
		at: 'eval' mode: #fork put: [ :source | Smalltalk compiler evaluate: source ];
		at: 'eval-now' mode: #now put: [ :source | Smalltalk compiler evaluate: source ];
		at: 'sleep' mode: #fork put: [ :ms | (Delay forMilliseconds: ms) wait. ms ];
		at: 'processes' mode: #now put: [ :args |
			(Process allSubInstances reject: [ :each | each isTerminated ])
				collect: [ :each | { each name asString. each priority } ] ];
		at: 'stats' mode: #now put: [ :args |
			Dictionary new
				at: 'running' put: Running size;
				at: 'counts' put: Counts copy;
				yourself ]! !

!WebChannel class methodsFor: 'dispatching'!
dispatchOn: aSemaphore
	"Take every message there is, then wait for the next one.  While MaxRunning calls run,
	 take only the cancels: the last of them to end signals aSemaphore"

	| record |
	[	aSemaphore wait.
		[ (record := self primNext: Running size < MaxRunning) notNil ]
			whileTrue: [ self take: record ].
		Full := Running size >= MaxRunning ] repeat! !

!WebChannel class methodsFor: 'dispatching'!
take: record
	"kind, id (4 bytes little endian), then the bytes of the call"

	| id |
	id := (record at: 2) + ((record at: 3) bitShift: 8) + ((record at: 4) bitShift: 16) + ((record at: 5) bitShift: 24).
	(record at: 1) = 2 ifTrue: [ ^ self cancel: id ].
	self call: id bytes: (record copyFrom: 6 to: record size)! !

!WebChannel class methodsFor: 'dispatching'!
call: id bytes: bytes

	| request op handler process |
	request := [ STONJSON fromString: bytes utf8Decoded ]
		on: Error
		do: [ :error | ^ self reply: id status: 2 value: (self describe: error) ].
	request isDictionary ifFalse: [
		^ self reply: id status: 2 value: (self describe: (Error new messageText: 'a call is a JSON object')) ].
	op := request at: 'op' ifAbsent: [ nil ].
	handler := Handlers at: op asString ifAbsent: [
		^ self reply: id status: 3 value: (Dictionary new
			at: 'error' put: 'NoHandler';
			at: 'message' put: 'no handler named ' , op printString;
			yourself) ].
	Counts at: handler key put: (Counts at: handler key ifAbsent: [ 0 ]) + 1.
	handler key == #now ifTrue: [
		^ self run: handler value with: (request at: 'args' ifAbsent: [ nil ]) id: id ].
	handler key == #ui ifTrue: [
		Running at: id put: #ui.
		^ UIManager default defer: [
			self run: handler value with: (request at: 'args' ifAbsent: [ nil ]) id: id ] ].
	process := [ self run: handler value with: (request at: 'args' ifAbsent: [ nil ]) id: id ] newProcess.
	process
		priority: Processor userSchedulingPriority;
		name: 'WebChannel call ' , id printString.
	Running at: id put: process.
	process resume! !

!WebChannel class methodsFor: 'dispatching'!
cancel: id
	"The caller gave up (a cancel, a timeout): terminate the call, which answers nobody"

	(Running removeKey: id ifAbsent: [ nil ]) ifNotNil: [ :process |
		process isSymbol ifFalse: [ process terminate ] ].
	self noteEnd! !

!WebChannel class methodsFor: 'dispatching'!
run: aBlock with: args id: id
	"Answer the value of aBlock, or the error it raised.  The bookkeeping and the answer
	 happen at the priority of the dispatcher, which therefore never sees Running
	 half changed (equal priorities do not preempt each other)"

	| value status process priority |
	status := 0.
	value := [ aBlock value: args ]
		on: Error, Warning, Halt
		do: [ :error |
			status := 1.
			error return: (self describe: error) ].
	process := Processor activeProcess.
	priority := process priority.
	priority < self priority ifTrue: [ process priority: self priority ].
	Running removeKey: id ifAbsent: [ nil ].
	self reply: id status: status value: value.
	self noteEnd.
	"(the UI process of a #ui call goes on at its own priority)"
	process priority: priority! !

!WebChannel class methodsFor: 'dispatching'!
noteEnd
	"A call ended: when the dispatcher stopped taking calls, let it take them again"

	(Full and: [ Running size < MaxRunning ]) ifTrue: [
		Full := false.
		ChannelSemaphore ifNotNil: [ :semaphore | semaphore signal ] ]! !

!WebChannel class methodsFor: 'dispatching'!
reply: id status: status value: anObject

	| json |
	json := [ STONJSON toString: anObject ]
		on: Error
		do: [ :error | error return: (STONJSON toString: anObject printString) ].
	^ self primReply: id status: status bytes: json utf8Encoded! !

!WebChannel class methodsFor: 'dispatching'!
describe: anException

	^ Dictionary new
		at: 'error' put: anException class name asString;
		at: 'message' put: anException messageText asString;
		yourself! !

!WebChannel class methodsFor: 'primitives'!
primOpen: semaphoreIndex

	<primitive: #primitiveChannelOpen module: #WebHostPlugin>
	^ false! !

!WebChannel class methodsFor: 'primitives'!
primNext: callsToo
	"The next message, or nil; with callsToo false, only a cancel"

	<primitive: #primitiveChannelNext module: #WebHostPlugin>
	^ nil! !

!WebChannel class methodsFor: 'primitives'!
primReply: id status: status bytes: aByteArray

	<primitive: #primitiveChannelReply module: #WebHostPlugin>
	^ false! !

WebChannel start!
