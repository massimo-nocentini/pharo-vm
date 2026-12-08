"The command channel of the web VMs, image side (experimental).

 JavaScript calls into the running image: Module.webChannel.call(bytes) of
 packaging/emscripten/host/web-channel.js queues the call and signals the external
 semaphore that WebChannel registered with primitiveChannelOpen of the WebHostPlugin;
 the dispatcher, a process at userSchedulingPriority + 1, takes every message there is
 with primitiveChannelNext and answers every call with primitiveChannelReply.  It waits
 on the semaphore, and never polls.

 A message is a record: a header that the host writes (kind, format, origin, id; see
 web-channel.js), then the call, JSON in format 0: {""op"": name, ""args"": anything}.
 The answer is JSON too, with a status: 0 the value; 1 the error that the handler raised
 ({""error"": class name, ""message"": text}), or that its process was terminated
 (ProcessTerminated); 2 a request that is not a JSON call; 3 no handler of that name for
 that origin; 4 the channel's own refusal ({""error"": BusyError or SerializationError,
 ""message"": text}).  A value that is not JSON is a SerializationError, never a string in
 its place: only the handler eval answers the printString of such a value.

 A handler is a one-argument block, registered under a name with a mode and the origins
 it serves (#page, the page or node; #vm, another VM, once there is a mailbox: the host
 writes the origin, the caller cannot choose it):
   #now   it runs in the dispatcher, above the UI and the user's code: it must be
          quick, and must not wait or touch the UI (only the built-in handlers are);
   #fork  it runs in a process of its own at userSchedulingPriority, which a cancel
          (or a timeout of the caller) terminates;
   #ui    it runs in the UI process, deferred to the next cycle of the world; in a
          headless image (Console, Notebook) as #fork.
 At most MaxRunning #fork and #ui calls run at once, and MaxWaiting more wait for their
 turn in the image; past that, a call is refused (BusyError).  #now calls never wait for
 them.  Stop leaves the channel alone (the dispatcher and the calls' processes): callers
 cancel their own calls.

 Every opening of the channel has an epoch (primitiveChannelOpen answers it), which the
 answers carry: an image saved while calls ran forgets them in the startUp: of its next
 session (and terminates their processes), and the host ignores an answer of another
 epoch.

 It files in with Pharo 12 and Pharo 15 (every method has a methodsFor: section of its
 own, as in web-repl.st), ASCII only.  An image that saved it opens the channel again from
 its startUp:; the file-in at boot then only gives the dispatcher the code just filed in
 (WebChannel boot)."

| shared |
shared := { #Dispatcher. #ChannelSemaphore. #Epoch. #OpenSession. #Handlers. #Builtins. #Calls. #Waiting. #RunningCount. #MaxRunning. #MaxWaiting. #Counts }.
((Smalltalk hasClassNamed: #WebChannel) and: [ (Smalltalk at: #WebChannel) classVarNames asSet = shared asSet ])
	ifFalse: [
		(Object << #WebChannel
			sharedVariables: shared;
			package: 'WebChannel') install ]!

| slots |
slots := #(#id #epoch #mode #block #args #process #state).
((Smalltalk hasClassNamed: #WebChannelCall) and: [ (Smalltalk at: #WebChannelCall) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #WebChannelCall
			slots: slots;
			package: 'WebChannel') install ]!

!WebChannelCall methodsFor: 'initialization'!
id: anInteger epoch: anEpoch mode: aSymbol block: aBlock args: anObject

	id := anInteger.
	epoch := anEpoch.
	mode := aSymbol.
	block := aBlock.
	args := anObject.
	state := #new! !

!WebChannelCall methodsFor: 'accessing'!
id

	^ id! !

!WebChannelCall methodsFor: 'accessing'!
epoch

	^ epoch! !

!WebChannelCall methodsFor: 'accessing'!
mode

	^ mode! !

!WebChannelCall methodsFor: 'accessing'!
mode: aSymbol

	mode := aSymbol! !

!WebChannelCall methodsFor: 'accessing'!
block

	^ block! !

!WebChannelCall methodsFor: 'accessing'!
args

	^ args! !

!WebChannelCall methodsFor: 'accessing'!
process
	"The process of a #fork call, else nil"

	^ process! !

!WebChannelCall methodsFor: 'accessing'!
process: aProcess

	process := aProcess! !

!WebChannelCall methodsFor: 'accessing'!
state
	"#new, #waiting (for a turn), #running, #done (answered) or #cancelled (nobody waits)"

	^ state! !

!WebChannelCall methodsFor: 'accessing'!
state: aSymbol

	state := aSymbol! !

!WebChannel class methodsFor: 'running'!
start
	"Open the channel, or open it again: at the first boot of an image, and in the startUp: of
	 every new session.  The calls of before are forgotten (see forgetCalls), and the built-in
	 handlers registered again.  Answer whether the host has a channel"

	| semaphore index epoch |
	self close.
	self registerDefaults.
	MaxRunning ifNil: [ MaxRunning := 64 ].
	MaxWaiting ifNil: [ MaxWaiting := 10000 ].
	Counts := Dictionary new.
	self registerStartUp.
	semaphore := Semaphore new.
	index := Smalltalk registerExternalObject: semaphore.
	epoch := self primOpen: index.
	(epoch isInteger and: [ epoch > 0 ]) ifFalse: [
		Smalltalk unregisterExternalObject: semaphore.
		^ false ].
	ChannelSemaphore := semaphore.
	Epoch := epoch.
	OpenSession := Smalltalk session.
	self spawnOn: semaphore.
	^ true! !

!WebChannel class methodsFor: 'running'!
boot
	"The file-in at every boot ends here: open the channel, unless the startUp: of this session
	 did; then a new dispatcher runs the code just filed in, and the calls go on"

	(OpenSession == Smalltalk session and: [ ChannelSemaphore notNil ]) ifFalse: [ ^ self start ].
	self registerDefaults.
	self spawnOn: ChannelSemaphore.
	^ true! !

!WebChannel class methodsFor: 'running'!
stop
	"Close the channel (the next session opens it again)"

	self close! !

!WebChannel class methodsFor: 'running'!
close
	"Stop the dispatcher, forget the calls and close the channel: the host rejects the calls
	 that the image took.  The semaphore is unregistered after the channel is closed, so that
	 no late signal reaches an index used again (see host-events.js)"

	| dispatcher |
	dispatcher := Dispatcher.
	Dispatcher := nil.
	(dispatcher notNil and: [ dispatcher ~~ Processor activeProcess ]) ifTrue: [ dispatcher terminate ].
	self forgetCalls.
	Epoch := nil.
	OpenSession := nil.
	ChannelSemaphore ifNotNil: [ :old |
		ChannelSemaphore := nil.
		self primOpen: 0.
		Smalltalk unregisterExternalObject: old ]! !

!WebChannel class methodsFor: 'running'!
forgetCalls
	"Nobody waits for the calls there are: terminate their processes, but the active one and one
	 that saves the image.  SessionManager>>#snapshot:andQuit: saves in a process of its own,
	 which runs the startUp: of the next session, while the process that asked for the save (a
	 call that saved the image) waits for it, and then goes on with the session: the call ends
	 unanswered (and catches nothing on its way, see #run:)"

	| calls |
	calls := Calls.
	Calls := Dictionary new.
	Waiting := OrderedCollection new.
	RunningCount := 0.
	calls ifNil: [ ^ self ].
	calls do: [ :call |
		call state: #cancelled.
		call process ifNotNil: [ :process |
			(process == Processor activeProcess or: [ self isSaving: process ])
				ifFalse: [ process terminate ] ] ]! !

!WebChannel class methodsFor: 'running'!
isSaving: aProcess
	"Whether aProcess waits for a snapshot of the image (SessionManager>>#snapshot:andQuit:)"

	| context |
	context := aProcess suspendedContext.
	[ context notNil ] whileTrue: [
		(context receiver isKindOf: SessionManager) ifTrue: [ ^ true ].
		context := context sender ].
	^ false! !

!WebChannel class methodsFor: 'running'!
spawnOn: aSemaphore
	"A new dispatcher in place of the one there is, which waits on aSemaphore: terminating it
	 loses no signal"

	| old |
	old := Dispatcher.
	Dispatcher := [ self dispatchOn: aSemaphore ] newProcess.
	Dispatcher
		priority: self priority;
		name: 'WebChannel dispatcher'.
	(old notNil and: [ old ~~ Processor activeProcess ]) ifTrue: [ old terminate ].
	Dispatcher resume! !

!WebChannel class methodsFor: 'running'!
registerStartUp

	(SessionManager default hasRegistered: self name) ifFalse: [
		SessionManager default registerUserClassNamed: self name ]! !

!WebChannel class methodsFor: 'running'!
priority
	"Above the UI process and the user's code, below Stop's watcher
	 (userInterruptPriority)"

	^ Processor userSchedulingPriority + 1! !

!WebChannel class methodsFor: 'running'!
isOpen

	^ ChannelSemaphore notNil! !

!WebChannel class methodsFor: 'running'!
ownsProcess: aProcess
	"Whether aProcess is the dispatcher or runs a call: Stop leaves them alone
	 (OSWebDriver>>#processToInterrupt)"

	aProcess ifNil: [ ^ false ].
	aProcess == Dispatcher ifTrue: [ ^ true ].
	^ Calls notNil and: [ Calls anySatisfy: [ :call | call process == aProcess ] ]! !

!WebChannel class methodsFor: 'settings'!
maxRunning: anInteger
	"How many #fork and #ui calls run at once (64 when not set)"

	self exclusively: [
		MaxRunning := anInteger max: 1.
		Waiting ifNotNil: [ self launchWaiting ] ]! !

!WebChannel class methodsFor: 'settings'!
maxWaiting: anInteger
	"How many #fork and #ui calls wait for their turn in the image, past which the next is refused
	 (10000 when not set)"

	MaxWaiting := anInteger max: 0! !

!WebChannel class methodsFor: 'settings'!
exclusively: aBlock
	"Evaluate aBlock at the priority of the dispatcher at least, which therefore never sees the
	 calls half changed (equal priorities do not preempt each other); the active process then goes
	 on at its own priority"

	| process priority |
	process := Processor activeProcess.
	priority := process priority.
	priority < self priority ifTrue: [ process priority: self priority ].
	^ aBlock ensure: [ process priority = priority ifFalse: [ process priority: priority ] ]! !

!WebChannel class methodsFor: 'system startup'!
startUp: isImageStarting

	isImageStarting ifTrue: [ self start ]! !

!WebChannel class methodsFor: 'system startup'!
shutDown: quitting! !

!WebChannel class methodsFor: 'handlers'!
at: aName put: aBlock
	"A handler of the calls named aName from the page, in a process of its own"

	^ self at: aName mode: #fork put: aBlock! !

!WebChannel class methodsFor: 'handlers'!
at: aName mode: aSymbol put: aBlock
	"A handler of the calls named aName from the page"

	^ self at: aName mode: aSymbol origins: #(#page) put: aBlock! !

!WebChannel class methodsFor: 'handlers'!
at: aName mode: aSymbol origins: anArray put: aBlock
	"A handler of the calls named aName from the origins of anArray: #page (the page, node), #vm
	 (another VM, once there is a mailbox).  aSymbol is #now, #fork or #ui (see the comment of
	 the file)"

	aName isString ifFalse: [ ^ self error: 'the name of a handler is a string' ].
	(#(#now #fork #ui) includes: aSymbol) ifFalse: [ ^ self error: 'the mode is #now, #fork or #ui' ].
	(anArray allSatisfy: [ :each | #(#page #vm) includes: each ]) ifFalse: [
		^ self error: 'the origins are #page and #vm' ].
	Builtins ifNotNil: [ :names | names remove: aName asString ifAbsent: [ nil ] ].
	"a copy in place of the dictionary, which the dispatcher (above this process) never sees half
	 changed"
	Handlers := (Handlers ifNil: [ Dictionary new ] ifNotNil: [ :handlers | handlers copy ])
		at: aName asString put: { aSymbol. anArray asArray. aBlock };
		yourself.
	^ aBlock! !

!WebChannel class methodsFor: 'handlers'!
removeHandler: aName

	| handlers handler |
	Builtins ifNotNil: [ :names | names remove: aName asString ifAbsent: [ nil ] ].
	Handlers ifNil: [ ^ nil ].
	handlers := Handlers copy.
	handler := handlers removeKey: aName asString ifAbsent: [ nil ].
	Handlers := handlers.
	^ handler! !

!WebChannel class methodsFor: 'handlers'!
handlerNames

	^ Handlers ifNil: [ #() ] ifNotNil: [ :handlers | handlers keys asSortedCollection asArray ]! !

!WebChannel class methodsFor: 'handlers'!
registerDefaults
	"The built-in handlers, again at every boot: an image saved with the built-in handlers of
	 before gets the site's, and keeps the handlers of its own"

	Builtins ifNotNil: [ :names |
		Builtins := nil.
		names do: [ :name | self removeHandler: name ] ].
	self
		at: 'ping' mode: #now origins: #(#page #vm) put: [ :args | args ];
		at: 'ping-fork' mode: #fork origins: #(#page #vm) put: [ :args | args ];
		at: 'ping-ui' mode: #ui origins: #(#page #vm) put: [ :args | args ];
		at: 'eval' mode: #fork origins: #(#page) put: [ :source | self evaluate: source ];
		at: 'sleep' mode: #fork put: [ :ms | (Delay forMilliseconds: ms) wait. ms ];
		at: 'stats' mode: #now put: [ :args | self stats ];
		at: 'processes' mode: #now put: [ :args | self processes ].
	Builtins := #('ping' 'ping-fork' 'ping-ui' 'eval' 'sleep' 'stats' 'processes') asSet! !

!WebChannel class methodsFor: 'handlers'!
evaluate: source
	"The handler eval, for the page only: the value of source, or its printString when it is not
	 JSON"

	source isString ifFalse: [ ^ self error: 'eval takes source code, a string' ].
	^ self jsonOrPrintString: (Smalltalk compiler evaluate: source)! !

!WebChannel class methodsFor: 'handlers'!
stats

	^ Dictionary new
		at: 'running' put: RunningCount;
		at: 'waiting' put: Calls size - RunningCount;
		at: 'maxRunning' put: MaxRunning;
		at: 'maxWaiting' put: MaxWaiting;
		at: 'counts' put: Counts copy;
		yourself! !

!WebChannel class methodsFor: 'handlers'!
processes
	"The name and the priority of every process there is"

	^ (Process allSubInstances reject: [ :each | each isTerminated ]) asArray
		collect: [ :each | { each name asString. each priority } ]! !

!WebChannel class methodsFor: 'dispatching'!
dispatchOn: aSemaphore
	"Take every message there is, then wait for the next one.  Should this process end anyway
	 (a #now handler that terminates it, say), another takes its place"

	| me |
	me := Processor activeProcess.
	[ [	self drain.
		aSemaphore wait ] repeat ]
		ensure: [
			Dispatcher == me ifTrue: [
				Dispatcher := nil.
				self spawnOn: aSemaphore ] ]! !

!WebChannel class methodsFor: 'dispatching'!
drain
	"Take every message there is: the host signals again only once the image found none"

	| record |
	[ (record := self primNext: false) notNil ] whileTrue: [
		record == #retry ifFalse: [ self safelyTake: record ] ]! !

!WebChannel class methodsFor: 'dispatching'!
safelyTake: record
	"A failure of the channel's own code ends the message, never the dispatcher"

	[ self take: record ]
		on: Exception
		do: [ :exception |
			(self passes: exception)
				ifTrue: [ exception pass ]
				ifFalse: [
					self report: exception.
					exception return: nil ] ]! !

!WebChannel class methodsFor: 'dispatching'!
take: record
	"The header of web-channel.js: kind, format, origin, 0, the id on 4 bytes little endian;
	 then the bytes of the call"

	| kind id |
	record size < 8 ifTrue: [ ^ self ].
	kind := record at: 1.
	id := (record at: 5) + ((record at: 6) bitShift: 8) + ((record at: 7) bitShift: 16) + ((record at: 8) bitShift: 24).
	kind = 2 ifTrue: [ ^ self cancel: id ].
	kind = 1 ifTrue: [
		^ self call: id format: (record at: 2) origin: (record at: 3) bytes: (record copyFrom: 9 to: record size) ]
	"3 and 4 are reserved (the answer of a call of the image, an event)"! !

!WebChannel class methodsFor: 'dispatching'!
call: id format: format origin: originByte bytes: bytes

	| request op origin handler mode call |
	format = 0 ifFalse: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'the format ' , format printString , ' is unknown') ].
	request := [ STONJSON fromString: bytes utf8Decoded ]
		on: Error
		do: [ :error | ^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: ((self describe: error) at: 'message')) ].
	request isDictionary ifFalse: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'a call is a JSON object') ].
	op := request at: 'op' ifAbsent: [ nil ].
	op isString ifFalse: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'the op of a call is a string') ].
	(Calls includesKey: id) ifTrue: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'a call with the id of another') ].
	origin := #(#page #vm) at: originByte ifAbsent: [ nil ].
	handler := Handlers at: op ifAbsent: [ nil ].
	(handler isNil or: [ ((handler at: 2) includes: origin) not ]) ifTrue: [
		^ self refuse: id status: 3 value: (self problem: 'NoHandler' text: 'no handler named ' , op printString ,
			(handler ifNil: [ '' ] ifNotNil: [ ' for this origin' ])) ].
	mode := handler first.
	(mode == #ui and: [ self isHeadless ]) ifTrue: [ mode := #fork ].
	Counts at: mode asString put: (Counts at: mode asString ifAbsent: [ 0 ]) + 1.
	call := WebChannelCall new id: id epoch: Epoch mode: mode block: (handler at: 3) args: (request at: 'args' ifAbsent: [ nil ]).
	mode == #now ifTrue: [
		call state: #running.
		^ self run: call ].
	Calls size - RunningCount >= MaxWaiting ifTrue: [
		^ self refuse: id status: 4 value: (self problem: 'BusyError' text: 'the image runs ' , RunningCount printString ,
			' calls, and ' , MaxWaiting printString , ' more wait') ].
	Calls at: id put: call.
	RunningCount < MaxRunning
		ifTrue: [ self launch: call ]
		ifFalse: [
			call state: #waiting.
			Waiting addLast: call ]! !

!WebChannel class methodsFor: 'dispatching'!
isHeadless
	"Whether there is no UI process: UIManager default defer: would then evaluate at once, here"

	^ UIManager default uiProcess isNil! !

!WebChannel class methodsFor: 'dispatching'!
launch: aCall
	"Run aCall: in a process of its own at userSchedulingPriority (#fork), or in the UI process at
	 its next cycle (#ui)"

	| process |
	RunningCount := RunningCount + 1.
	aCall state: #running.
	aCall mode == #ui ifTrue: [ ^ UIManager default defer: [ self run: aCall ] ].
	process := [ self run: aCall ] newProcess.
	process
		priority: Processor userSchedulingPriority;
		name: 'WebChannel call ' , aCall id printString.
	aCall process: process.
	process resume! !

!WebChannel class methodsFor: 'dispatching'!
launchWaiting
	"Run the calls that wait, while there is room (a call cancelled while it waited is skipped)"

	| next |
	[ RunningCount < MaxRunning and: [ Waiting notEmpty ] ] whileTrue: [
		next := Waiting removeFirst.
		next state == #waiting ifTrue: [ self launch: next ] ]! !

!WebChannel class methodsFor: 'dispatching'!
cancel: id
	"The caller gave up (a cancel, a timeout): forget the call, which answers nobody, and
	 terminate its process.  A #ui call that the UI process runs already goes on, unanswered"

	| call |
	call := Calls removeKey: id ifAbsent: [ ^ self ].
	call state == #running ifTrue: [ RunningCount := RunningCount - 1 ].
	call state: #cancelled.
	call process ifNotNil: [ :process |
		process == Processor activeProcess ifFalse: [ process terminate ] ].
	self launchWaiting! !

!WebChannel class methodsFor: 'dispatching'!
run: aCall
	"Evaluate the handler of aCall, and answer the call: the value, the error that the handler
	 raised, or that its process was terminated.  Whatever happens, finish:status:value: does the
	 bookkeeping"

	| value status |
	aCall state == #running ifFalse: [ ^ self ].
	[	value := [ aCall block cull: aCall args ]
			on: Exception
			do: [ :exception |
				"a call forgotten (in the startUp: of the next session, for the process of a call that
				 saved the image, in which the command line and the REPL then run) catches nothing"
				((self passes: exception) or: [ aCall state ~~ #running ])
					ifTrue: [ exception pass ]
					ifFalse: [
						status := 1.
						exception return: (self describe: exception) ] ].
		status ifNil: [ status := 0 ] ]
		ensure: [ self finish: aCall status: status value: value ]! !

!WebChannel class methodsFor: 'dispatching'!
finish: aCall status: status value: anObject
	"At the priority of the dispatcher (#exclusively:); the process (the UI process of a #ui call)
	 then goes on at its own priority"

	self exclusively: [
		[ self end: aCall status: status value: anObject ]
			on: Exception
			do: [ :exception |
				(self passes: exception)
					ifTrue: [ exception pass ]
					ifFalse: [
						self report: exception.
						exception return: nil ] ] ]! !

!WebChannel class methodsFor: 'dispatching'!
end: aCall status: status value: anObject
	"status nil: the process of the call ended without a value or an error"

	aCall state == #running ifFalse: [ ^ self ].
	aCall state: #done.
	aCall mode == #now ifFalse: [
		(Calls at: aCall id ifAbsent: [ nil ]) == aCall ifTrue: [ Calls removeKey: aCall id ].
		RunningCount := RunningCount - 1 ].
	status
		ifNil: [ self reply: aCall status: 1 value: (self problem: 'ProcessTerminated' text: 'the process of the call was terminated') ]
		ifNotNil: [ self reply: aCall status: status value: anObject ].
	self launchWaiting! !

!WebChannel class methodsFor: 'dispatching'!
reply: aCall status: status value: anObject
	"A value that is not JSON is refused, never replaced by its printString"

	| bytes |
	bytes := [ (STONJSON toString: anObject) utf8Encoded ]
		on: Error
		do: [ :error |
			^ self primReply: aCall id epoch: aCall epoch status: 4 bytes: (STONJSON toString: (self
				problem: 'SerializationError'
				text: 'the answer, ' , (self printStringOf: anObject limitedTo: 100) , ', is not JSON: ' , ((self describe: error) at: 'message'))) utf8Encoded ].
	^ self primReply: aCall id epoch: aCall epoch status: status bytes: bytes! !

!WebChannel class methodsFor: 'dispatching'!
refuse: id status: status value: aDictionary
	"Answer the call id at once, of this epoch"

	^ self primReply: id epoch: Epoch status: status bytes: (STONJSON toString: aDictionary) utf8Encoded! !

!WebChannel class methodsFor: 'dispatching'!
problem: aName text: aString

	^ Dictionary new
		at: 'error' put: aName;
		at: 'message' put: aString;
		yourself! !

!WebChannel class methodsFor: 'dispatching'!
describe: anException
	"{error: its class name, message: its text, never empty}"

	| text |
	text := [ anException messageText ] on: Error do: [ :error | error return: nil ].
	(text notNil and: [ text asString notEmpty ]) ifFalse: [
		text := [ anException description ] on: Error do: [ :error | error return: nil ] ].
	(text notNil and: [ text asString notEmpty ]) ifFalse: [ text := anException class name ].
	^ self problem: anException class name asString text: text asString! !

!WebChannel class methodsFor: 'dispatching'!
passes: anException
	"Notifications, deprecations and Exit (which quits) go on as they would without the channel"

	(anException isKindOf: Notification) ifTrue: [ ^ true ].
	^ #(#Deprecation #Exit) anySatisfy: [ :name |
		(Smalltalk at: name ifAbsent: [ nil ])
			ifNil: [ false ]
			ifNotNil: [ :class | anException isKindOf: class ] ]! !

!WebChannel class methodsFor: 'dispatching'!
report: anException
	"A failure of the channel's own code, on stderr"

	[ Stdio stderr
		nextPutAll: 'WebChannel: ';
		nextPutAll: anException description asString;
		lf;
		flush ] on: Error do: [ :error | error return: nil ]! !

!WebChannel class methodsFor: 'serializing'!
jsonOrPrintString: anObject
	"anObject when it is JSON, else its printString"

	^ [ STONJSON toString: anObject. anObject ]
		on: Error
		do: [ :error | error return: (self printStringOf: anObject) ]! !

!WebChannel class methodsFor: 'serializing'!
printStringOf: anObject

	^ [ anObject printString ]
		on: Error
		do: [ :error | error return: 'an object that cannot print itself' ]! !

!WebChannel class methodsFor: 'serializing'!
printStringOf: anObject limitedTo: anInteger

	^ [ anObject printStringLimitedTo: anInteger ]
		on: Error
		do: [ :error | error return: 'an object that cannot print itself' ]! !

!WebChannel class methodsFor: 'primitives'!
primOpen: semaphoreIndex
	"The epoch of this opening, a positive integer; 0 closes the channel"

	<primitive: #primitiveChannelOpen module: #WebHostPlugin>
	^ false! !

!WebChannel class methodsFor: 'primitives'!
primNext: dropIfNoMemory
	"The next record, nil when there is none, or #retry when the host could not give it (the
	 image had no room for it after a garbage collection, say): the host then rejected its call,
	 take the next one"

	<primitive: #primitiveChannelNext module: #WebHostPlugin error: ec>
	ec == #'insufficient object memory' ifTrue: [
		dropIfNoMemory ifTrue: [ ^ #retry ].
		Smalltalk garbageCollect.
		^ self primNext: true ].
	ec == #'inappropriate operation' ifTrue: [ ^ #retry ].
	^ nil! !

!WebChannel class methodsFor: 'primitives'!
primReply: id epoch: epoch status: status bytes: aByteArray

	<primitive: #primitiveChannelReply module: #WebHostPlugin>
	^ false! !

"The VM files this in at every boot (vm-driver.js, its option channel), as the first file of its
 st command: an error here must not keep the REPL, the kernel or the world from starting"
[ WebChannel boot ] on: Error do: [ :error | WebChannel report: error ]!
