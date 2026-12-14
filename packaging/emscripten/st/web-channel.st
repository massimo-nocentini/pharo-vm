"The command channel of the web VMs, image side (experimental).

 JavaScript calls into the running image: Module.webChannel.call(bytes) of
 packaging/emscripten/host/web-channel.js queues the call and signals the external
 semaphore that WebChannel registered with primitiveChannelOpen of the WebHostPlugin;
 the dispatcher, a process at userSchedulingPriority + 1, takes every message there is
 with primitiveChannelNext and answers every call with primitiveChannelReply.  It waits
 on the semaphore, and never polls.

 A message is a record: a header that the host writes (kind, format, origin, id; see
 web-channel.js), then the call, strict JSON in format 0: {""op"": name, ""args"": anything},
 the op first (as channel-client.js sends it), so that the dispatcher reads the op only
 and the process of the call reads the arguments.  WebChannelJSON reads it: JSON and
 nothing else (no STON: no class is instantiated), at most 512 deep, each key of an object
 once.  The dispatcher reads at most 64 KiB of a call itself: the first 4 KiB of a call
 whose op comes first (maxHeaderBytes; an op has at most 512 characters, maxOpSize), else
 the call, when it is a #now call or its op does not come first, of at most 64 KiB
 (maxNowBytes); a larger one is refused.
 The answer is JSON too, with a status: 0 the value; 1 the error that the handler raised
 ({""error"": class name, ""message"": text}), or that its process was terminated
 (ProcessTerminated); 2 a request that is not a JSON call (BadRequest); 3 no handler of
 that name for that origin; 4 the channel's own refusal ({""error"": BusyError,
 TooLargeError or SerializationError, ""message"": text}).  A value that is not JSON is a
 SerializationError, never a string in its place: only the handler eval answers the
 printString of such a value.  Every call gets exactly one answer: what cannot be encoded
 (a lone surrogate, say) is sanitized, or answered with a constant SerializationError.

 A handler is a one-argument block, registered under a name with a mode and the origins
 it serves (#page, the page or node; #vm, another VM, once there is a mailbox: the host
 writes the origin, the caller cannot choose it):
   #now   it runs in the dispatcher, above the UI and the user's code: it must be
          quick, and must not wait or touch the UI (only the built-in handlers are);
   #fork  it runs in a process of its own at userSchedulingPriority, which a cancel
          (or a timeout of the caller) terminates;
   #ui    it runs in the UI process, deferred to the next cycle of the world; in a
          headless image (Console, Notebook) as #fork.
 A #fork or #ui call reads its arguments, runs its handler and encodes its answer in its
 own process, then posts itself to the dispatcher (a WaitfreeQueue, and a signal of the
 semaphore), which alone does the bookkeeping of the calls and answers them: no process
 ever changes its priority.  At most MaxRunning #fork and #ui calls run at once, and
 MaxWaiting more wait for their turn in the image; past that, a call is refused
 (BusyError).  #now calls never wait for them.  A cancel terminates the process of a call
 from a process of its own at userSchedulingPriority (WebChannel cancel), never in the
 dispatcher: a cleanup of the call that waits keeps nothing else waiting.  A call that its
 caller cancelled, or that a new session forgot, drops its arguments at once (discard).
 Stop leaves the channel alone (the dispatcher, the processes of the #fork calls and those
 that terminate them, ownsProcess:): callers cancel their own calls.

 Every opening of the channel has an epoch (primitiveChannelOpen answers it), which the
 answers carry: an image saved while calls ran forgets them in the startUp: of its next
 session (and terminates their processes, but the one that saved the image), and the host
 ignores an answer of another epoch.

 It files in with Pharo 12 and Pharo 15 (every method has a methodsFor: section of its
 own, as in web-repl.st), ASCII only.  The loader that vm-driver.js writes next to this
 file (its option channel) files it in only when the image has not got this text of it
 (stamp: of its bytes), else only opens the channel (WebChannel boot): a saved image, and an image of
 the site, which prepare-web-image.st prepared with it, compile nothing at boot.  An
 image that has it opens the channel from its startUp:; boot then gives the dispatcher
 the code there is and the site's built-in handlers."

| shared |
shared := { #Dispatcher. #ChannelSemaphore. #Epoch. #OpenSession. #Handlers. #Builtins. #Removed. #Calls. #Waiting. #Finished. #RunningCount. #MaxRunning. #MaxWaiting. #Counts. #Wakes. #Stamp. #Owned. #FreeOwned. #VMOriginProcesses. #VMOriginLock. #VMOriginBox. #Terminators. #PendingTerminations. #BootWaiter. #BootDeferredSession }.
((Smalltalk hasClassNamed: #WebChannel) and: [ shared allSatisfy: [ :each | (Smalltalk at: #WebChannel) classVarNames includes: each ] ])
	ifFalse: [
		(Object << #WebChannel
			sharedVariables: ((Smalltalk hasClassNamed: #WebChannel)
				ifTrue: [ ((Smalltalk at: #WebChannel) classVarNames asSet addAll: shared; yourself) asArray ]
				ifFalse: [ shared ]);
			package: 'WebChannel') install ]!

| slots |
slots := #(#id #epoch #mode #origin #block #args #record #argsAt #process #state #answer #ownedAt).
((Smalltalk hasClassNamed: #WebChannelCall) and: [ (Smalltalk at: #WebChannelCall) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #WebChannelCall
			slots: slots;
			package: 'WebChannel') install ]!

| slots |
slots := #(#string #position #depth).
((Smalltalk hasClassNamed: #WebChannelJSON) and: [ (Smalltalk at: #WebChannelJSON) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #WebChannelJSON
			slots: slots;
			package: 'WebChannel') install ]!

!WebChannelCall methodsFor: 'initialization'!
id: anInteger epoch: anEpoch mode: aSymbol block: aBlock

	^ self id: anInteger epoch: anEpoch mode: aSymbol origin: #page block: aBlock! !

!WebChannelCall methodsFor: 'initialization'!
id: anInteger epoch: anEpoch mode: aSymbol origin: anOrigin block: aBlock

	id := anInteger.
	epoch := anEpoch.
	mode := aSymbol.
	origin := anOrigin.
	block := aBlock.
	argsAt := 0.
	state := #new! !

!WebChannelCall methodsFor: 'accessing'!
origin

	^ origin! !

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
block

	^ block! !

!WebChannelCall methodsFor: 'accessing'!
args
	"The arguments, once read (see #record:argsAt:)"

	^ args! !

!WebChannelCall methodsFor: 'accessing'!
args: anObject

	args := anObject.
	record := nil.
	argsAt := 0! !

!WebChannelCall methodsFor: 'accessing'!
record: aByteArray argsAt: anInteger
	"The arguments are the bytes of aByteArray from anInteger on, not read yet: the value of
	 args, then the rest of the call (see WebChannelJSON>>#parseRestOfCall)"

	record := aByteArray.
	argsAt := anInteger! !

!WebChannelCall methodsFor: 'accessing'!
readArgs
	"Read the arguments that the dispatcher did not read (in the process of the call)"

	| value raw at parsed |
	"The fields first and argsAt last: discard sets argsAt first, so a discard that preempts
	 this process anywhere here makes at negative, or leaves value and raw as they were"
	value := args.
	raw := record.
	at := argsAt.
	at < 0 ifTrue: [ ^ self error: 'the call was dropped' ].
	at = 0 ifTrue: [ ^ value ].
	parsed := (WebChannelJSON on: (WebChannel stringOfUtf8: raw from: at)) parseRestOfCall.
	argsAt = at ifTrue: [
		record := nil.
		args := parsed.
		argsAt := 0 ].
	^ parsed! !

!WebChannelCall methodsFor: 'accessing'!
discard
	"Nobody waits for the answer (a cancel, a new session): drop the arguments, read or not,
	 and the handler.  A process that runs the call meanwhile reads no arguments any more
	 (readArgs fails, see WebChannel class>>#run:), so its handler never gets nil in their place"

	argsAt := -1.
	record := nil.
	args := nil.
	block := nil! !

!WebChannelCall methodsFor: 'accessing'!
process
	"The process of a #fork call, else nil"

	^ process! !

!WebChannelCall methodsFor: 'accessing'!
process: aProcess

	process := aProcess! !

!WebChannelCall methodsFor: 'accessing'!
ownedAt
	"The slot of its process in Owned (see WebChannel class>>#own:), else nil"

	^ ownedAt! !

!WebChannelCall methodsFor: 'accessing'!
ownedAt: anInteger

	ownedAt := anInteger! !

!WebChannelCall methodsFor: 'accessing'!
state
	"#new, #waiting (for a turn), #running, #done (answered), #cancelled (by its caller: it
	 still catches its errors, and nobody hears its answer) or #forgotten (in a new session,
	 or when the channel closed: it catches nothing, see WebChannel class>>#forgetCalls)"

	^ state! !

!WebChannelCall methodsFor: 'accessing'!
state: aSymbol

	state := aSymbol! !

!WebChannelCall methodsFor: 'accessing'!
answer
	"status -> the bytes of the answer, once encoded (by the process of the call)"

	^ answer! !

!WebChannelCall methodsFor: 'accessing'!
answer: anAssociation

	answer := anAssociation! !

!WebChannelJSON class methodsFor: 'instance creation'!
on: aString

	^ self new setString: aString! !

!WebChannelJSON class methodsFor: 'reading'!
parse: aString
	"The value of aString, JSON and nothing after it; an Error when it is not"

	^ (self on: aString) parseDocument! !

!WebChannelJSON class methodsFor: 'reading'!
maxDepth
	"How deep arrays and objects may nest"

	^ 512! !

!WebChannelJSON class methodsFor: 'reading'!
specials
	"The characters that end a plain run of a string: control characters, the quote and the
	 backslash (a map of ByteString class>>#findFirstInString:inSet:startingAt:)"

	| map |
	map := ByteArray new: 256.
	1 to: 32 do: [ :i | map at: i put: 1 ].
	map at: 35 put: 1.
	map at: 93 put: 1.
	^ map! !

!WebChannelJSON methodsFor: 'initialization'!
setString: aString

	string := aString.
	position := 1.
	depth := 0! !

!WebChannelJSON methodsFor: 'reading'!
parseDocument

	| value |
	value := self parseValue.
	self skipSpace.
	position <= string size ifTrue: [ self fail: 'more after the value' ].
	^ value! !

!WebChannelJSON methodsFor: 'reading'!
parseRestOfCall
	"The value of args, then the members after it (each key once, never op or args again),
	 the end of the object and nothing after it"

	| value keys |
	value := self parseValue.
	keys := Set new.
	[ self skipSpace. self peekIs: $, ] whileTrue: [
		| key |
		position := position + 1.
		self skipSpace.
		(self peekIs: $") ifFalse: [ self fail: 'a key is a string' ].
		key := self parseString.
		((#('op' 'args') includes: key) or: [ keys includes: key ]) ifTrue: [ self failTwice: key ].
		keys add: key.
		self expect: $:.
		self parseValue ].
	self expect: $}.
	self skipSpace.
	position <= string size ifTrue: [ self fail: 'more after the call' ].
	^ value! !

!WebChannelJSON methodsFor: 'reading'!
parseValue

	| c |
	self skipSpace.
	position > string size ifTrue: [ ^ self fail: 'a value is missing' ].
	c := string at: position.
	c = ${ ifTrue: [ ^ self parseObject ].
	c = $[ ifTrue: [ ^ self parseArray ].
	c = $" ifTrue: [ ^ self parseString ].
	(c = $- or: [ c between: $0 and: $9 ]) ifTrue: [ ^ self parseNumber ].
	(self skip: 'true') ifTrue: [ ^ true ].
	(self skip: 'false') ifTrue: [ ^ false ].
	(self skip: 'null') ifTrue: [ ^ nil ].
	^ self fail: 'not JSON'! !

!WebChannelJSON methodsFor: 'reading'!
parseObject

	| dictionary |
	self enter.
	position := position + 1.
	dictionary := Dictionary new.
	self skipSpace.
	(self peekIs: $}) ifFalse: [
		[	| key |
			self skipSpace.
			(self peekIs: $") ifFalse: [ self fail: 'a key is a string' ].
			key := self parseString.
			(dictionary includesKey: key) ifTrue: [ self failTwice: key ].
			self expect: $:.
			dictionary at: key put: self parseValue.
			self skipSpace.
			self peekIs: $, ] whileTrue: [ position := position + 1 ] ].
	self expect: $}.
	depth := depth - 1.
	^ dictionary! !

!WebChannelJSON methodsFor: 'reading'!
parseArray

	| elements |
	self enter.
	position := position + 1.
	elements := OrderedCollection new.
	self skipSpace.
	(self peekIs: $]) ifFalse: [
		[	elements addLast: self parseValue.
			self skipSpace.
			self peekIs: $, ] whileTrue: [ position := position + 1 ] ].
	self expect: $].
	depth := depth - 1.
	^ elements asArray! !

!WebChannelJSON methodsFor: 'reading'!
parseString
	"At the opening quote"

	| out stop c |
	position := position + 1.
	[	stop := self nextSpecial.
		stop = 0 ifTrue: [ self fail: 'a string without its end' ].
		c := string at: stop.
		c = $" ifTrue: [
			| run |
			run := string copyFrom: position to: stop - 1.
			position := stop + 1.
			^ out ifNil: [ run ] ifNotNil: [ out nextPutAll: run; contents ] ].
		c = $\ ifFalse: [ self fail: 'a control character in a string' ].
		out ifNil: [ out := WriteStream on: (String new: stop - position + 16) ].
		out nextPutAll: (string copyFrom: position to: stop - 1).
		position := stop + 1.
		self parseEscapeOn: out ] repeat! !

!WebChannelJSON methodsFor: 'reading'!
parseEscapeOn: aStream

	| c code low |
	position > string size ifTrue: [ self fail: 'a string without its end' ].
	c := string at: position.
	position := position + 1.
	c = $u ifFalse: [
		| i |
		i := '"\/bfnrt' indexOf: c.
		i = 0 ifTrue: [ self fail: 'an escape that JSON has not' ].
		^ aStream nextPut: ({ $". $\. $/. Character value: 8. Character value: 12. Character value: 10. Character value: 13. Character value: 9 } at: i) ].
	"\uD800-\uDBFF and \uDC00-\uDFFF only as a pair, the character beyond 16rFFFF that it
	 encodes: a lone surrogate is no character (and UTF-8 cannot encode it)"
	code := self parseHex.
	(code between: 16rDC00 and: 16rDFFF) ifTrue: [ self fail: 'a lone surrogate' ].
	(code between: 16rD800 and: 16rDBFF) ifTrue: [
		(position + 5 <= string size and: [ (string at: position) = $\ and: [ (string at: position + 1) = $u ] ])
			ifFalse: [ self fail: 'a lone surrogate' ].
		position := position + 2.
		low := self parseHex.
		(low between: 16rDC00 and: 16rDFFF) ifFalse: [ self fail: 'a lone surrogate' ].
		code := 16r10000 + ((code - 16rD800) bitShift: 10) + (low - 16rDC00) ].
	aStream nextPut: (Character value: code)! !

!WebChannelJSON methodsFor: 'reading'!
parseHex

	| code |
	position + 3 > string size ifTrue: [ self fail: 'an escape \u without its 4 digits' ].
	code := 0.
	position to: position + 3 do: [ :i |
		| d |
		d := '0123456789abcdef' indexOf: (string at: i) asLowercase.
		d = 0 ifTrue: [ self fail: 'an escape \u without its 4 digits' ].
		code := code * 16 + d - 1 ].
	position := position + 4.
	^ code! !

!WebChannelJSON methodsFor: 'reading'!
parseNumber
	"-?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?: an Integer, or a Float when it has a
	 fraction or an exponent, the Float nearest to its value (0.0 below the smallest one).
	 At most 1000 digits before the exponent; a value beyond the largest Float is an error"

	| negative digits fraction exponent exponentNegative all first last mantissa scale magnitude value |
	negative := self peekIs: $-.
	negative ifTrue: [ position := position + 1 ].
	(position <= string size and: [ (string at: position) between: $0 and: $9 ]) ifFalse: [ self fail: 'a number without digits' ].
	digits := self digits.
	(digits size > 1 and: [ digits first = $0 ]) ifTrue: [ self fail: 'a number with a leading 0' ].
	fraction := ''.
	(self peekIs: $.) ifTrue: [
		position := position + 1.
		fraction := self digits.
		fraction isEmpty ifTrue: [ self fail: 'a fraction without digits' ] ].
	exponent := nil.
	exponentNegative := false.
	((self peekIs: $e) or: [ self peekIs: $E ]) ifTrue: [
		position := position + 1.
		exponentNegative := self peekIs: $-.
		(exponentNegative or: [ self peekIs: $+ ]) ifTrue: [ position := position + 1 ].
		exponent := self digits.
		exponent isEmpty ifTrue: [ self fail: 'an exponent without digits' ] ].
	digits size + fraction size > 1000 ifTrue: [ self fail: 'a number of more than 1000 digits' ].
	(fraction isEmpty and: [ exponent isNil ]) ifTrue: [
		value := digits asNumber.
		^ negative ifTrue: [ value negated ] ifFalse: [ value ] ].
	"the value is mantissa * (10 raisedTo: scale), the mantissa its significant digits"
	all := digits , fraction.
	first := all findFirst: [ :c | c ~= $0 ].
	value := first = 0
		ifTrue: [ 0.0 ]
		ifFalse: [
			last := all findLast: [ :c | c ~= $0 ].
			mantissa := (all copyFrom: first to: last) asNumber.
			"the exponent without its leading zeros: of more than 6 digits, it is beyond any range"
			exponent := exponent
				ifNil: [ '' ]
				ifNotNil: [ :text |
					| nonZero |
					nonZero := text findFirst: [ :c | c ~= $0 ].
					nonZero = 0 ifTrue: [ '' ] ifFalse: [ text copyFrom: nonZero to: text size ] ].
			exponent size > 6
				ifTrue: [
					exponentNegative ifFalse: [ self fail: 'a number out of range' ].
					0.0 ]
				ifFalse: [
					exponent := exponent isEmpty ifTrue: [ 0 ] ifFalse: [ exponent asNumber ].
					exponentNegative ifTrue: [ exponent := exponent negated ].
					scale := exponent - fraction size + (all size - last).
					"10 ^ magnitude <= the value < 10 ^ (magnitude + 1)"
					magnitude := last - first + scale.
					magnitude > 308 ifTrue: [ self fail: 'a number out of range' ].
					magnitude < -324
						ifTrue: [ 0.0 ]
						ifFalse: [ self floatOf: mantissa scale: scale ] ] ].
	^ negative ifTrue: [ value negated ] ifFalse: [ value ]! !

!WebChannelJSON methodsFor: 'reading'!
floatOf: mantissa scale: scale
	"The Float nearest to mantissa * (10 raisedTo: scale), exact arithmetic rounded once; an
	 error beyond the largest Float"

	| value |
	value := scale >= 0
		ifTrue: [ (mantissa * (10 raisedTo: scale)) asFloat ]
		ifFalse: [ (mantissa / (10 raisedTo: scale negated)) asFloat ].
	value isInfinite ifTrue: [ self fail: 'a number out of range' ].
	^ value! !

!WebChannelJSON methodsFor: 'reading'!
digits

	| start |
	start := position.
	[ position <= string size and: [ (string at: position) between: $0 and: $9 ] ] whileTrue: [ position := position + 1 ].
	^ string copyFrom: start to: position - 1! !

!WebChannelJSON methodsFor: 'private'!
nextSpecial
	"The index of the next quote, backslash or control character from position on, 0 when
	 there is none"

	string isByteString ifTrue: [
		^ ByteString findFirstInString: string inSet: self class specials startingAt: position ].
	position to: string size do: [ :i |
		| c |
		c := string at: i.
		(c = $" or: [ c = $\ or: [ c asInteger < 32 ] ]) ifTrue: [ ^ i ] ].
	^ 0! !

!WebChannelJSON methodsFor: 'private'!
enter

	depth := depth + 1.
	depth > self class maxDepth ifTrue: [
		self fail: 'arrays and objects nested deeper than ' , self class maxDepth printString ]! !

!WebChannelJSON methodsFor: 'private'!
skipSpace

	| c |
	[ position <= string size and: [
		c := (string at: position) asInteger.
		c = 32 or: [ c = 10 or: [ c = 13 or: [ c = 9 ] ] ] ] ] whileTrue: [ position := position + 1 ]! !

!WebChannelJSON methodsFor: 'private'!
peekIs: aCharacter

	^ position <= string size and: [ (string at: position) = aCharacter ]! !

!WebChannelJSON methodsFor: 'private'!
skip: aWord

	(position + aWord size - 1 <= string size and: [
		(string copyFrom: position to: position + aWord size - 1) = aWord ]) ifFalse: [ ^ false ].
	position := position + aWord size.
	^ true! !

!WebChannelJSON methodsFor: 'private'!
expect: aCharacter

	self skipSpace.
	(self peekIs: aCharacter) ifFalse: [ self fail: aCharacter asString , ' expected' ].
	position := position + 1! !

!WebChannelJSON methodsFor: 'private'!
failTwice: aKey

	^ self fail: 'the key ' , (aKey printStringLimitedTo: 60) , ' twice'! !

!WebChannelJSON methodsFor: 'private'!
fail: aString

	^ self error: aString , ' (at ' , position printString , ')'! !

!WebChannel class methodsFor: 'running'!
start
	"Open the channel, or open it again: at the first boot of an image, and in the startUp: of
	 every new session.  The calls of before are forgotten (see forgetCalls), and the built-in
	 handlers registered again.  The host gets the new semaphore before the old one is
	 unregistered (no late signal reaches an index used again, see host-events.js), and
	 rejects the calls that the image took before (ChannelClosedError).  Answer whether the
	 host has a channel"

	| semaphore index epoch old |
	self retireBootWaiter.
	self retire.
	Epoch := nil.
	OpenSession := nil.
	self registerDefaults.
	MaxRunning ifNil: [ MaxRunning := 64 ].
	MaxWaiting ifNil: [ MaxWaiting := 10000 ].
	Counts := Dictionary new.
	Wakes := 0.
	self registerStartUp.
	old := ChannelSemaphore.
	ChannelSemaphore := nil.
	semaphore := Semaphore new.
	index := Smalltalk registerExternalObject: semaphore.
	epoch := self primOpen: index.
	(epoch isInteger and: [ epoch > 0 ]) ifFalse: [
		Smalltalk unregisterExternalObject: semaphore.
		old ifNotNil: [
			self primOpen: 0.
			Smalltalk unregisterExternalObject: old ].
		^ false ].
	old ifNotNil: [ Smalltalk unregisterExternalObject: old ].
	ChannelSemaphore := semaphore.
	Epoch := epoch.
	OpenSession := Smalltalk session.
	self spawnOn: semaphore.
	^ true! !

!WebChannel class methodsFor: 'running'!
boot
	"The loader ends here at every boot, and so does the file-in: open the channel, unless the
	 startUp: of this session did; then a new dispatcher runs the code there is, and the calls
	 go on.  When vm-driver.js signals PHARO_WEB_CHANNEL_BOOT_WAIT, defer opening until the
	 command-line boot process finishes so channel evals never race with boot file-ins"

	self shouldDeferBoot ifTrue: [
		self deferBootAfter: Processor activeProcess.
		^ true ].
	^ self bootNow! !

!WebChannel class methodsFor: 'running'!
bootNow
	"Open the channel synchronously, or refresh the dispatcher when already open in this session"

	(OpenSession == Smalltalk session and: [ ChannelSemaphore notNil ]) ifFalse: [ ^ self start ].
	self registerDefaults.
	self spawnOn: ChannelSemaphore.
	^ true! !

!WebChannel class methodsFor: 'running'!
isDeferredBoot
	"Whether vm-driver.js will run web-channel-boot.st in this session (startUp: must wait)"

	^ ([ OSEnvironment current at: 'PHARO_WEB_CHANNEL_BOOT' ifAbsent: [ nil ] ]
		on: Error
		do: [ :e | e return: nil ]) notNil! !

!WebChannel class methodsFor: 'running'!
isCommandLineBootProcess
	"Whether the active process is evaluating command-line st files (BasicCommandLineHandler
	 in Pharo 12, ClapCommandLineHandler in Pharo 15)"

	^ [
		| clh ctx found |
		clh := Smalltalk at: #CommandLineHandler ifAbsent: [ nil ].
		found := false.
		clh ifNotNil: [
			ctx := thisContext sender.
			[ ctx notNil and: [ found not ] ] whileTrue: [
				(ctx receiver isKindOf: clh) ifTrue: [ found := true ].
				ctx := ctx sender ] ].
		found ]
		on: Error
		do: [ :e | e return: false ]! !

!WebChannel class methodsFor: 'running'!
shouldDeferBoot
	"Defer opening until the command-line boot process finishes evaluating its st files, once
	 per session, when PHARO_WEB_CHANNEL_BOOT_WAIT is set"

	BootDeferredSession == Smalltalk session ifTrue: [ ^ false ].
	([ OSEnvironment current at: 'PHARO_WEB_CHANNEL_BOOT_WAIT' ifAbsent: [ nil ] ]
		on: Error
		do: [ :e | e return: nil ]) ifNil: [ ^ false ].
	^ self isCommandLineBootProcess! !

!WebChannel class methodsFor: 'running'!
retireBootWaiter

	| old |
	old := BootWaiter.
	BootWaiter := nil.
	(old notNil and: [ old ~~ Processor activeProcess ]) ifTrue: [ old terminate ]! !

!WebChannel class methodsFor: 'running'!
deferBootAfter: bootProcess
	"Wait for bootProcess to terminate (all boot st files finished) before opening the channel"

	| session old |
	session := Smalltalk session.
	BootDeferredSession := session.
	old := BootWaiter.
	BootWaiter := [
		| me |
		me := Processor activeProcess.
		[
			[ BootWaiter == me and: [ session == Smalltalk session and: [ bootProcess isTerminated not ] ] ]
				whileTrue: [ (Delay forMilliseconds: 2) wait ].
			(BootWaiter == me and: [ session == Smalltalk session ]) ifTrue: [
				BootWaiter := nil.
				self finishDeferredBridgeBoot.
				[ self bootNow ] on: Error do: [ :error | self report: error ] ] ]
			ensure: [ BootWaiter == me ifTrue: [ BootWaiter := nil ] ] ] newProcess.
	BootWaiter
		priority: Processor userSchedulingPriority;
		name: 'WebChannel boot'.
	(old notNil and: [ old ~~ Processor activeProcess ]) ifTrue: [ old terminate ].
	BootWaiter resume! !

!WebChannel class methodsFor: 'running'!
finishDeferredBridgeBoot
	"If WebJS also deferred its boot in this session, ensure WebJS finishes opening
	 before the command channel opens"

	[
		(Smalltalk at: #WebJS ifAbsent: [ nil ]) ifNotNil: [ :js |
			(js respondsTo: #finishDeferredBoot) ifTrue: [ js finishDeferredBoot ] ] ]
		on: Error
		do: [ :error | self report: error ]! !

!WebChannel class methodsFor: 'running'!
resetSessionState
	"Clear old-session channel state (retiring any old dispatcher and forgetting stale calls
	 from a saved image) without calling primOpen: yet, when vm-driver.js defers startup to
	 web-channel-boot.st (PHARO_WEB_CHANNEL_BOOT)"

	self retireBootWaiter.
	self retire.
	Epoch := nil.
	OpenSession := nil.
	ChannelSemaphore ifNotNil: [ :old |
		ChannelSemaphore := nil.
		Smalltalk unregisterExternalObject: old ]! !

!WebChannel class methodsFor: 'running'!
stop
	"Close the channel (the next session opens it again)"

	self close! !

!WebChannel class methodsFor: 'running'!
close
	"Stop the dispatcher, forget the calls and close the channel: the host rejects the calls
	 that the image took, and those that come until it opens the channel again
	 (ChannelClosedError).  The semaphore is unregistered after the channel is closed, so
	 that no late signal reaches an index used again (see host-events.js)"

	self retireBootWaiter.
	self retire.
	Epoch := nil.
	OpenSession := nil.
	ChannelSemaphore ifNotNil: [ :old |
		ChannelSemaphore := nil.
		self primOpen: 0.
		Smalltalk unregisterExternalObject: old ]! !

!WebChannel class methodsFor: 'running'!
retire
	"Stop the dispatcher and forget the calls.  A dispatcher that saves the image (a #now
	 handler that saved it) is left alone: it goes on in the next session, where it only
	 ends its call, sees another dispatcher, and ends (see dispatchOn:)"

	| dispatcher |
	self resyncVMOriginProcesses.
	dispatcher := Dispatcher.
	Dispatcher := nil.
	(dispatcher notNil and: [ dispatcher ~~ Processor activeProcess and: [ (self isSaving: dispatcher) not ] ])
		ifTrue: [ dispatcher terminate ].
	self forgetCalls! !

!WebChannel class methodsFor: 'running'!
forgetCalls
	"Nobody waits for the calls there are: terminate their processes (later, see
	 terminateLater:), but the active one and one that saves the image.
	 SessionManager>>#snapshot:andQuit: saves in a process of its own, which runs the startUp:
	 of the next session, while the process that asked for the save (a call that saved the
	 image) waits for it, and then goes on with the session: the call ends unanswered (and
	 catches nothing on its way, see #run:)"

	| calls |
	calls := Calls.
	Calls := Dictionary new.
	Waiting := OrderedCollection new.
	RunningCount := 0.
	Finished := WaitfreeQueue new.
	self resyncVMOriginProcesses.
	"(Owned stays: the processes of before post their ends to the new Finished)"
	calls ifNotNil: [
		calls do: [ :call |
			call state: #forgotten.
			call discard.
			call process ifNotNil: [ :process |
				(process == Processor activeProcess or: [ call origin ~= #vm and: [ self isSaving: process ] ])
					ifFalse: [ self terminateLater: process ownedAt: call ownedAt isVM: call origin == #vm ] ] ] ].
	self drainPendingTerminations! !

!WebChannel class methodsFor: 'running'!
maxVMOriginSlots
	"Capacity of the C-owned WebJSPlugin #vm tracking table (VM_ORIGIN_MAX)."

	^ 512! !

!WebChannel class methodsFor: 'running'!
maxTerminators
	"Maximum concurrent cancel terminator processes so stuck ensure: blocks cannot grow
	 processes or exhaust the C #vm tracking table unboundedly."

	^ 32! !

!WebChannel class methodsFor: 'running'!
maxVMCallSlots
	"Reserve maxTerminators slots in the C #vm table so cancelling max concurrent #vm calls
	 can always track its cancel terminators and drain cleanly without deadlocking."

	^ self maxVMOriginSlots - self maxTerminators! !

!WebChannel class methodsFor: 'running'!
isLiveTerminator: aProcess

	Terminators ifNil: [ ^ false ].
	1 to: Terminators size do: [ :i |
		| p |
		p := Terminators at: i.
		(p == aProcess and: [ p isTerminated not ]) ifTrue: [ ^ true ] ].
	^ false! !

!WebChannel class methodsFor: 'running'!
liveTerminatorCount

	| count |
	Terminators ifNil: [ ^ 0 ].
	count := 0.
	1 to: Terminators size do: [ :i |
		| p |
		p := Terminators at: i.
		(p isNil or: [ p isTerminated ])
			ifTrue: [ p ifNotNil: [ Terminators at: i put: nil ] ]
			ifFalse: [ count := count + 1 ] ].
	^ count! !

!WebChannel class methodsFor: 'running'!
recordTerminator: aProcess
	"Track aProcess weakly in Terminators so hanging cleanups on unreachable semaphores stay
	 collectable (matching Owned's weak ownership) while live stuck terminators are bounded."

	| slot |
	(Terminators isNil or: [ Terminators size < self maxTerminators ]) ifTrue: [
		Terminators := WeakArray new: self maxTerminators ].
	slot := 0.
	1 to: Terminators size do: [ :i |
		| p |
		p := Terminators at: i.
		(p isNil or: [ p isTerminated ]) ifTrue: [
			p ifNotNil: [ Terminators at: i put: nil ].
			slot = 0 ifTrue: [ slot := i ] ] ].
	slot > 0 ifTrue: [ Terminators at: slot put: aProcess ]! !

!WebChannel class methodsFor: 'running'!
forgetTerminator: aProcess

	Terminators ifNil: [ ^ self ].
	1 to: Terminators size do: [ :i |
		(Terminators at: i) == aProcess ifTrue: [ Terminators at: i put: nil ] ]! !

!WebChannel class methodsFor: 'running'!
terminateLater: aProcess ownedAt: anIndex

	^ self terminateLater: aProcess ownedAt: anIndex isVM: (self isVMOriginProcess: aProcess)! !

!WebChannel class methodsFor: 'running'!
queuePendingTermination: aProcess ownedAt: anIndex isVM: isVM

	(aProcess isTerminated not and: [ aProcess ~~ Processor activeProcess ]) ifTrue: [
		aProcess suspend ].
	PendingTerminations ifNil: [ PendingTerminations := OrderedCollection new ].
	PendingTerminations size < 512 ifTrue: [
		PendingTerminations addLast: { aProcess. anIndex. isVM }.
		^ self ].
	isVM ifTrue: [
		| evictIdx |
		evictIdx := 0.
		1 to: PendingTerminations size do: [ :i |
			(evictIdx = 0 and: [ ((PendingTerminations at: i) at: 3) ~= true ]) ifTrue: [
				evictIdx := i ] ].
		evictIdx > 0 ifTrue: [
			| old |
			old := PendingTerminations removeAt: evictIdx.
			self disown: (old at: 1) at: (old at: 2).
			PendingTerminations addLast: { aProcess. anIndex. true } ].
		^ self ].
	self disown: aProcess at: anIndex! !

!WebChannel class methodsFor: 'running'!
terminateLater: aProcess ownedAt: anIndex isVM: aBoolean
	"Terminate aProcess, whose slot in Owned is anIndex (or nil), from a process of its own at
	 userSchedulingPriority: its unwind blocks run there, never in the dispatcher (nor in the
	 startUp: of a session), and one that waits keeps only that process waiting.  Stop leaves
	 both alone until then (own:).  Bounds live terminators to maxTerminators; excess cancelled
	 processes are suspended and queued in PendingTerminations."

	| terminator index isVM |
	isVM := aBoolean or: [ self isVMOriginProcess: aProcess ].
	self liveTerminatorCount >= self maxTerminators ifTrue: [
		^ self queuePendingTermination: aProcess ownedAt: anIndex isVM: isVM ].
	terminator := [
		[ aProcess isTerminated ifFalse: [ aProcess terminate ] ]
			ensure: [
				self disownLater: { Processor activeProcess. index. aProcess. anIndex. isVM } ] ] newProcess.
	terminator
		priority: Processor userSchedulingPriority;
		name: 'WebChannel cancel'.
	isVM ifTrue: [
		(self trackVMOriginProcess: terminator forTerminator: true) ifFalse: [
			terminator terminate.
			^ self queuePendingTermination: aProcess ownedAt: anIndex isVM: true ] ].
	index := self own: terminator.
	self recordTerminator: terminator.
	terminator resume! !

!WebChannel class methodsFor: 'running'!
drainPendingTerminations

	| remaining |
	(PendingTerminations isNil or: [ PendingTerminations isEmpty ]) ifTrue: [ ^ self ].
	remaining := PendingTerminations size.
	[ remaining > 0 and: [ self liveTerminatorCount < self maxTerminators and: [ PendingTerminations notEmpty ] ] ] whileTrue: [
		| entry proc ownedIdx isVM |
		remaining := remaining - 1.
		entry := PendingTerminations removeFirst.
		proc := entry at: 1.
		ownedIdx := entry at: 2.
		isVM := (entry at: 3) == true.
		proc isTerminated
			ifTrue: [
				self disown: proc at: ownedIdx.
				isVM ifTrue: [ self untrackVMOriginProcess: proc ] ]
			ifFalse: [
				self terminateLater: proc ownedAt: ownedIdx isVM: isVM ] ]! !

!WebChannel class methodsFor: 'running'!
own: aProcess
	"Stop leaves aProcess alone (ownsProcess:) until it is disowned: answer its slot in Owned.
	 Stop's process reads Owned above the dispatcher, which may be halfway through a change of
	 its own: a slot is written at once (at:put:), and a larger array takes the place of a full
	 one once it has all the slots of before.  Its references are weak: a process that waits
	 forever on a semaphore that nobody else knows (a cleanup that hangs) is garbage still.
	 Only the dispatcher calls this, or a process that retired it (forgetCalls)"

	| index |
	(FreeOwned isNil or: [ FreeOwned isEmpty ]) ifTrue: [ self growOwned ].
	index := FreeOwned removeLast.
	Owned at: index put: aProcess.
	^ index! !

!WebChannel class methodsFor: 'running'!
growOwned
	"Free slots for own:: those that the garbage collector emptied (their processes never
	 ended), else those of an array twice as large"

	| old free taken new |
	old := Owned ifNil: [ #() ].
	free := FreeOwned ifNil: [ OrderedCollection new ].
	taken := free asSet.
	(1 to: old size) do: [ :i | ((old at: i) isNil and: [ (taken includes: i) not ]) ifTrue: [ free addLast: i ] ].
	FreeOwned := free.
	free isEmpty ifFalse: [ ^ self ].
	new := WeakArray new: (old size * 2 max: 64).
	new replaceFrom: 1 to: old size with: old startingAt: 1.
	Owned := new.
	new size to: old size + 1 by: -1 do: [ :i | free addLast: i ]! !

!WebChannel class methodsFor: 'running'!
disown: aProcess at: anIndex
	"aProcess ended (see own:): free its slot, unless another process has it already"

	| owned |
	owned := Owned.
	(aProcess notNil and: [ anIndex notNil and: [ owned notNil and: [ anIndex <= owned size and: [ (owned at: anIndex) == aProcess ] ] ] ])
		ifFalse: [ ^ self ].
	owned at: anIndex put: nil.
	FreeOwned addLast: anIndex! !

!WebChannel class methodsFor: 'running'!
disownLater: anArray
	"A process that terminated the process of a call ends: the dispatcher disowns both
	 ({terminator. its slot. process. its slot}, see takeFinished)"

	Finished ifNotNil: [ :queue | queue nextPut: anArray ].
	self wake! !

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
	 loses no signal.  One that saves the image ends by itself (see retire)"

	| old |
	old := Dispatcher.
	Dispatcher := [ self dispatchOn: aSemaphore ] newProcess.
	Dispatcher
		priority: self priority;
		name: 'WebChannel dispatcher'.
	(old notNil and: [ old ~~ Processor activeProcess and: [ (self isSaving: old) not ] ])
		ifTrue: [ old terminate ].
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
	"Whether aProcess is the dispatcher, runs a #fork call, or terminates one (WebChannel
	 cancel): Stop leaves them alone (OSWebDriver>>#processToInterrupt).  Stop's process runs
	 above the dispatcher, maybe halfway through a change of the calls: it reads Owned only,
	 whose slots change one at a time (see own:)"

	aProcess ifNil: [ ^ false ].
	aProcess == Dispatcher ifTrue: [ ^ true ].
	aProcess == BootWaiter ifTrue: [ ^ true ].
	^ Owned
		ifNil: [ false ]
		ifNotNil: [ :slots | slots identityIncludes: aProcess ]! !

!WebChannel class methodsFor: 'running'!
isVMOriginCall
	"Whether the active process is running a #vm-origin command channel call (used by WebJS to
	 refuse DOM/JS bridge access from untrusted VM-origin calls)."

	^ VMOriginProcesses
		ifNil: [ false ]
		ifNotNil: [ :procs | procs identityIncludes: Processor activeProcess ]! !

!WebChannel class methodsFor: 'running'!
isVMOriginProcess: aProcess

	aProcess ifNil: [ ^ false ].
	^ VMOriginProcesses
		ifNil: [ false ]
		ifNotNil: [ :procs | procs identityIncludes: aProcess ]! !

!WebChannel class methodsFor: 'running'!
vmOriginLock

	^ VMOriginLock ifNil: [ VMOriginLock := Semaphore forMutualExclusion ]! !

!WebChannel class methodsFor: 'running'!
vmOriginBox

	^ VMOriginBox ifNil: [ VMOriginBox := { VMOriginProcesses ifNil: [ #() ] } ]! !

!WebChannel class methodsFor: 'running'!
syncWebJSOriginBox

	| webJS |
	self vmOriginBox.
	webJS := Smalltalk at: #WebJS ifAbsent: [ nil ].
	(webJS notNil and: [ webJS respondsTo: #syncVMOriginBox ]) ifTrue: [
		webJS syncVMOriginBox ]! !

!WebChannel class methodsFor: 'running'!
resyncVMOriginProcesses
	"Prune terminated #vm processes and re-track every live #vm process in the C-owned
	 WebJSPlugin slot table (essential after image snapshot/reload, where C static memory
	 starts empty).  Fails closed by suspending any live #vm process that cannot be tracked."

	self vmOriginLock critical: [
		| dead alive |
		dead := OrderedCollection new.
		alive := OrderedCollection new.
		(VMOriginProcesses ifNil: [ #() ]) do: [ :each |
			(each isNil or: [ each isTerminated ])
				ifTrue: [ each ifNotNil: [ dead add: each ] ]
				ifFalse: [ alive add: each ] ].
		dead do: [ :each | self primUntrackVMOrigin: each ].
		alive do: [ :each |
			(self primTrackVMOrigin: each) == true ifFalse: [
				each == Processor activeProcess ifFalse: [ each suspend ] ] ].
		VMOriginProcesses := alive asArray ]! !

!WebChannel class methodsFor: 'running'!
trackVMOriginProcess: aProcess
	"Track a #vm call process in both VMOriginProcesses and the C-owned WebJSPlugin slot table.
	 Reserves maxTerminators slots for cancel terminators so cancelling max concurrent #vm calls
	 never deadlocks; answers false (fail closed) when at capacity."

	^ self trackVMOriginProcess: aProcess forTerminator: false! !

!WebChannel class methodsFor: 'running'!
trackVMOriginProcess: aProcess forTerminator: isTerminator
	"Track aProcess in both VMOriginProcesses and the C-owned WebJSPlugin slot table.
	 Answers true iff tracking succeeded; fails closed (answers false) when the C table is
	 full or refuses tracking."

	aProcess ifNil: [ ^ false ].
	^ self vmOriginLock critical: [
		| dead alive ok |
		dead := OrderedCollection new.
		alive := OrderedCollection new.
		(VMOriginProcesses ifNil: [ #() ]) do: [ :each |
			(each isNil or: [ each isTerminated ])
				ifTrue: [ each ifNotNil: [ dead add: each ] ]
				ifFalse: [ alive add: each ] ].
		dead do: [ :each | self primUntrackVMOrigin: each ].
		(isTerminator not
			and: [ (alive identityIncludes: aProcess) not
			and: [ (alive count: [ :each | (self isLiveTerminator: each) not ]) >= self maxVMCallSlots ] ])
			ifTrue: [
				VMOriginProcesses := alive asArray.
				false ]
			ifFalse: [
				ok := (self primTrackVMOrigin: aProcess) == true.
				ok ifTrue: [
					(alive identityIncludes: aProcess) ifFalse: [ alive add: aProcess ] ].
				VMOriginProcesses := alive asArray.
				ok ] ]! !

!WebChannel class methodsFor: 'running'!
untrackVMOriginProcess: aProcess

	aProcess ifNil: [ ^ self ].
	self vmOriginLock critical: [
		| dead alive |
		dead := OrderedCollection new.
		alive := OrderedCollection new.
		(VMOriginProcesses ifNil: [ #() ]) do: [ :each |
			(each == aProcess or: [ each isNil or: [ each isTerminated ] ])
				ifTrue: [ each ifNotNil: [ dead add: each ] ]
				ifFalse: [ alive add: each ] ].
		VMOriginProcesses := alive asArray.
		self primUntrackVMOrigin: aProcess.
		dead do: [ :each | each == aProcess ifFalse: [ self primUntrackVMOrigin: each ] ] ]! !

!WebChannel class methodsFor: 'running'!
wake
	"Have the dispatcher look at the calls again"

	ChannelSemaphore ifNotNil: [ :semaphore | semaphore signal ]! !

!WebChannel class methodsFor: 'loading'!
load: aPath
	"The loader of vm-driver.js asks first: when the image has the code of the file at aPath
	 (its stamp), open the channel (boot) and answer true; false when the file must be filed
	 in.  Never fails"

	| bytes |
	bytes := [ self bytesOfFile: aPath ] on: Error do: [ :error | error return: nil ].
	bytes ifNotNil: [
		(self isStamped: bytes) ifFalse: [ ^ false ] ].
	[ self boot ] on: Error do: [ :error | self report: error ].
	^ true! !

!WebChannel class methodsFor: 'loading'!
stampFile: aPath
	"The image has the code of the file at aPath, just filed in"

	self stamp: (self bytesOfFile: aPath)! !

!WebChannel class methodsFor: 'loading'!
bytesOfFile: aPath

	^ aPath asFileReference binaryReadStreamDo: [ :stream | stream upToEnd ]! !

!WebChannel class methodsFor: 'loading'!
stampOf: aByteArray
	"What tells the bytes of web-channel.st that an image filed in from others (its size and
	 its hash, which a ByteArray takes from its bytes)"

	^ aByteArray size printString , '-' , aByteArray asByteArray hash printString! !

!WebChannel class methodsFor: 'loading'!
stamp: aByteArray
	"The image has the code of web-channel.st, whose bytes are aByteArray (the loader of
	 vm-driver.js and prepare-web-image.st, once they filed it in)"

	Stamp := self stampOf: aByteArray! !

!WebChannel class methodsFor: 'loading'!
isStamped: aByteArray
	"Whether the image has the code of web-channel.st, whose bytes are aByteArray, already"

	^ Stamp notNil and: [ Stamp = (self stampOf: aByteArray) ]! !

!WebChannel class methodsFor: 'settings'!
maxRunning: anInteger
	"How many #fork and #ui calls run at once (64 when not set)"

	MaxRunning := anInteger max: 1.
	self wake! !

!WebChannel class methodsFor: 'settings'!
maxWaiting: anInteger
	"How many #fork and #ui calls wait for their turn in the image, past which the next is refused
	 (10000 when not set)"

	MaxWaiting := anInteger max: 0! !

!WebChannel class methodsFor: 'settings'!
maxNowBytes
	"The largest call that the dispatcher reads itself (a #now call, or one whose op does not
	 come first): its JSON, in bytes"

	^ 65536! !

!WebChannel class methodsFor: 'settings'!
maxHeaderBytes
	"How far the dispatcher reads a call whose op comes first, for its op: from its start to the
	 value of args, in bytes (an op of maxOpSize characters fits, escaped)"

	^ 4096! !

!WebChannel class methodsFor: 'settings'!
maxOpSize
	"The longest op, in characters"

	^ 512! !

!WebChannel class methodsFor: 'system startup'!
startUp: isImageStarting

	isImageStarting ifFalse: [ ^ self ].
	self isDeferredBoot ifTrue: [
		self resetSessionState.
		^ self ].
	self start! !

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
	 the file).  A handler of the name of a built-in one stays the user's at the next boots"

	aName isString ifFalse: [ ^ self error: 'the name of a handler is a string' ].
	(#(#now #fork #ui) includes: aSymbol) ifFalse: [ ^ self error: 'the mode is #now, #fork or #ui' ].
	(anArray allSatisfy: [ :each | #(#page #vm) includes: each ]) ifFalse: [
		^ self error: 'the origins are #page and #vm' ].
	Builtins ifNotNil: [ :names | names remove: aName asString ifAbsent: [ nil ] ].
	Removed ifNotNil: [ :names | names remove: aName asString ifAbsent: [ nil ] ].
	"a copy in place of the dictionary, which the dispatcher (above this process) never sees half
	 changed"
	Handlers := (Handlers ifNil: [ Dictionary new ] ifNotNil: [ :handlers | handlers copy ])
		at: aName asString put: { aSymbol. anArray asArray. aBlock };
		yourself.
	^ aBlock! !

!WebChannel class methodsFor: 'handlers'!
removeHandler: aName
	"Remove the handler named aName: a built-in one stays removed at the next boots, until a
	 handler of that name is registered again"

	| handlers handler |
	Builtins ifNotNil: [ :names | names remove: aName asString ifAbsent: [ nil ] ].
	(Removed ifNil: [ Removed := Set new ]) add: aName asString.
	Handlers ifNil: [ ^ nil ].
	handlers := Handlers copy.
	handler := handlers removeKey: aName asString ifAbsent: [ nil ].
	Handlers := handlers.
	^ handler! !

!WebChannel class methodsFor: 'handlers'!
handlerNames

	^ Handlers ifNil: [ #() ] ifNotNil: [ :handlers | handlers keys asSortedCollection asArray ]! !

!WebChannel class methodsFor: 'handlers'!
defaults
	"The built-in handlers: name -> {mode. origins. block}"

	^ Dictionary new
		at: 'ping' put: { #now. #(#page #vm). [ :args | args ] };
		at: 'ping-fork' put: { #fork. #(#page #vm). [ :args | args ] };
		at: 'ping-ui' put: { #ui. #(#page). [ :args | args ] };
		at: 'eval' put: { #fork. #(#page). [ :source | self evaluate: source ] };
		at: 'sleep' put: { #fork. #(#page). [ :ms | (Delay forMilliseconds: ms) wait. ms ] };
		at: 'stats' put: { #now. #(#page). [ :args | self stats ] };
		at: 'processes' put: { #now. #(#page). [ :args | self processes ] };
		yourself! !

!WebChannel class methodsFor: 'handlers'!
registerDefaults
	"The built-in handlers, again at every boot, in one table that replaces the one there is (the
	 dispatcher never sees one without them): an image saved with the built-in handlers of before
	 gets the site's, and keeps the handlers of its own, under the name of a built-in one too,
	 and the built-in ones it removed stay removed"

	| handlers builtins old removed |
	handlers := Handlers ifNil: [ Dictionary new ] ifNotNil: [ :table | table copy ].
	old := Builtins ifNil: [ #() ].
	removed := Removed ifNil: [ #() ].
	builtins := Set new.
	old do: [ :name | handlers removeKey: name ifAbsent: [ nil ] ].
	self defaults keysAndValuesDo: [ :name :handler |
		((removed includes: name) or: [ (handlers includesKey: name) ]) ifFalse: [
			handlers at: name put: handler.
			builtins add: name ] ].
	Builtins := builtins.
	Handlers := handlers! !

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
		at: 'wakes' put: Wakes;
		yourself! !

!WebChannel class methodsFor: 'handlers'!
processes
	"The name and the priority of every process there is"

	^ (Process allSubInstances reject: [ :each | each isTerminated ]) asArray
		collect: [ :each | { each name asString. each priority } ]! !

!WebChannel class methodsFor: 'dispatching'!
dispatchOn: aSemaphore
	"Take every message and every finished call there is, then wait for the next one, as long
	 as this process is the dispatcher.  Should it end anyway (a #now handler that terminates
	 it, say), another takes its place"

	| me |
	me := Processor activeProcess.
	[ [ Dispatcher == me ] whileTrue: [
		self drain: me.
		Dispatcher == me ifTrue: [
			aSemaphore wait.
			Wakes := (Wakes ifNil: [ 0 ]) + 1 ] ] ]
		ensure: [
			Dispatcher == me ifTrue: [
				Dispatcher := nil.
				self spawnOn: aSemaphore ] ]! !

!WebChannel class methodsFor: 'dispatching'!
drain: me
	"Answer the calls that ended, take every message there is (the host signals again only once
	 the image found none), and launch the calls that wait, while there is room"

	| record |
	[	self safely: [ self takeFinished ].
		Dispatcher == me and: [ (record := self primNext: false) notNil ] ] whileTrue: [
			record == #retry ifFalse: [ self safely: [ self take: record ] ] ].
	self safely: [ self drainPendingTerminations ].
	self safely: [ self launchWaiting ]! !

!WebChannel class methodsFor: 'dispatching'!
safely: aBlock
	"A failure of the channel's own code ends the message, never the dispatcher"

	aBlock
		on: Exception
		do: [ :exception |
			(self passes: exception)
				ifTrue: [ exception pass ]
				ifFalse: [
					self report: exception.
					exception return: nil ] ]! !

!WebChannel class methodsFor: 'dispatching'!
takeFinished
	"Answer the #fork and #ui calls that ended"

	| queue item |
	queue := Finished ifNil: [ ^ self ].
	[ (item := queue nextOrNil) notNil ] whileTrue: [
		item isArray
			ifTrue: [
				self disown: (item at: 1) at: (item at: 2).
				self disown: (item at: 3) at: (item at: 4).
				self forgetTerminator: (item at: 1).
				(item size >= 5 and: [ (item at: 5) == true ]) ifTrue: [
					self untrackVMOriginProcess: (item at: 1).
					self untrackVMOriginProcess: (item at: 3) ].
				self drainPendingTerminations ]
			ifFalse: [
				self disown: item process at: item ownedAt.
				(item origin == #vm and: [ item process notNil ]) ifTrue: [
					self untrackVMOriginProcess: item process ].
				self end: item ] ]! !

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
		^ self call: id format: (record at: 2) origin: (record at: 3) record: record ]
	"3 and 4 are reserved (the answer of a call of the image, an event)"! !

!WebChannel class methodsFor: 'dispatching'!
call: id format: format origin: originByte record: record
	"Read the op (the arguments too when the op does not come first, or for a #now call), and
	 run the call, or launch it, or have it wait for its turn"

	| header request op origin handler mode call |
	format = 0 ifFalse: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'the format ' , format printString , ' is unknown') ].
	(Calls includesKey: id) ifTrue: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'a call with the id of another') ].
	header := [ self headerOf: record ]
		on: Error
		do: [ :error | ^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: ((self describe: error) at: 'message')) ].
	header
		ifNil: [
			record size - 8 > self maxNowBytes ifTrue: [
				^ self refuse: id status: 4 value: (self problem: 'TooLargeError' text: 'a call of ' , (record size - 8) printString ,
					' bytes whose op does not come first (in its first ' , self maxHeaderBytes printString , ' bytes): more than ' ,
					self maxNowBytes printString) ].
			request := [ WebChannelJSON parse: (self stringOfUtf8: record from: 9) ]
				on: Error
				do: [ :error | ^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: ((self describe: error) at: 'message')) ].
			request isDictionary ifFalse: [
				^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'a call is a JSON object') ].
			op := request at: 'op' ifAbsent: [ nil ] ]
		ifNotNil: [ op := header first ].
	op isString ifFalse: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'the op of a call is a string') ].
	op size > self maxOpSize ifTrue: [
		^ self refuse: id status: 2 value: (self problem: 'BadRequest' text: 'an op of more than ' , self maxOpSize printString , ' characters') ].
	origin := #(#page #vm) at: originByte ifAbsent: [ nil ].
	handler := Handlers at: op ifAbsent: [ nil ].
	(handler isNil or: [ ((handler at: 2) includes: origin) not ]) ifTrue: [
		^ self refuse: id status: 3 value: (self problem: 'NoHandler' text: 'no handler named ' , (self printStringOf: op limitedTo: 100) ,
			(handler ifNil: [ '' ] ifNotNil: [ ' for this origin' ])) ].
	mode := handler first.
	(mode == #ui and: [ origin == #vm ]) ifTrue: [
		^ self refuse: id status: 3 value: (self problem: 'NoHandler' text: 'mode #ui is not available for origin #vm') ].
	(mode == #ui and: [ self isHeadless ]) ifTrue: [ mode := #fork ].
	(mode == #now and: [ record size - 8 > self maxNowBytes ]) ifTrue: [
		^ self refuse: id status: 4 value: (self problem: 'TooLargeError' text: 'a #now call of ' , (record size - 8) printString ,
			' bytes: more than ' , self maxNowBytes printString) ].
	Counts at: mode asString put: (Counts at: mode asString ifAbsent: [ 0 ]) + 1.
	call := WebChannelCall new id: id epoch: Epoch mode: mode origin: origin block: (handler at: 3).
	header
		ifNil: [ call args: (request at: 'args' ifAbsent: [ nil ]) ]
		ifNotNil: [ header second = 0 ifFalse: [ call record: record argsAt: header second ] ].
	mode == #now ifTrue: [
		call state: #running.
		origin == #vm ifTrue: [
			| sem proc ownedIdx |
			sem := Semaphore new.
			proc := [ [ self run: call ] ensure: [ sem signal ] ] newProcess.
			proc
				priority: self priority;
				name: 'WebChannel now-vm ' , id printString.
			(self trackVMOriginProcess: proc) ifFalse: [
				call state: #refused.
				call discard.
				proc terminate.
				^ self refuse: id status: 4 value: (self problem: 'BusyError' text: 'too many concurrent #vm calls (VM-origin tracking table full)') ].
			ownedIdx := self own: proc.
			[ proc resume. sem wait ] ensure: [
				proc isTerminated
					ifTrue: [
						self disown: proc at: ownedIdx.
						self untrackVMOriginProcess: proc ]
					ifFalse: [
						self terminateLater: proc ownedAt: ownedIdx isVM: true ] ].
			^ self ].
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
headerOf: record
	"The op of a call {""op"": name, ""args"": ...} (the op first, as channel-client.js sends it),
	 read from its bytes without reading the rest: {op. the index of the first byte of the value
	 of args, or 0 when there are none}; nil when the call is not of that shape within its first
	 maxHeaderBytes (WebChannelJSON then reads it all, when it is not too large).  Never reads
	 beyond those bytes; an op that does not end within them is an error"

	| limit i end op |
	limit := record size min: 8 + self maxHeaderBytes.
	i := self skipSpaceIn: record from: 9 to: limit.
	(i <= limit and: [ (record at: i) = 123 ]) ifFalse: [ ^ nil ].
	i := self skipSpaceIn: record from: i + 1 to: limit.
	(self in: record at: i is: '"op"' to: limit) ifFalse: [ ^ nil ].
	i := self skipSpaceIn: record from: i + 4 to: limit.
	(i <= limit and: [ (record at: i) = 58 ]) ifFalse: [ ^ nil ].
	i := self skipSpaceIn: record from: i + 1 to: limit.
	(i <= limit and: [ (record at: i) = 34 ]) ifFalse: [ ^ nil ].
	end := i + 1.
	[ end <= limit and: [ (record at: end) ~= 34 ] ] whileTrue: [
		end := (record at: end) = 92 ifTrue: [ end + 2 ] ifFalse: [ end + 1 ] ].
	end > limit ifTrue: [
		limit < record size ifTrue: [
			^ self error: 'an op that does not end in the first ' , self maxHeaderBytes printString , ' bytes of the call' ].
		^ nil ].
	op := WebChannelJSON parse: (self stringOfUtf8: (record copyFrom: i to: end) from: 1).
	i := self skipSpaceIn: record from: end + 1 to: limit.
	i > limit ifTrue: [ ^ nil ].
	(record at: i) = 125 ifTrue: [
		(self skipSpaceIn: record from: i + 1 to: limit) > record size ifFalse: [ ^ nil ].
		^ { op. 0 } ].
	(record at: i) = 44 ifFalse: [ ^ nil ].
	i := self skipSpaceIn: record from: i + 1 to: limit.
	(self in: record at: i is: '"args"' to: limit) ifFalse: [ ^ nil ].
	i := self skipSpaceIn: record from: i + 6 to: limit.
	(i <= limit and: [ (record at: i) = 58 ]) ifFalse: [ ^ nil ].
	^ { op. i + 1 }! !

!WebChannel class methodsFor: 'dispatching'!
skipSpaceIn: bytes from: start to: limit
	"The index of the first byte from start on that is not a space, at most limit + 1"

	| i |
	i := start.
	[ i <= limit and: [ #(32 9 10 13) includes: (bytes at: i) ] ] whileTrue: [ i := i + 1 ].
	^ i! !

!WebChannel class methodsFor: 'dispatching'!
in: bytes at: start is: aString to: limit

	start + aString size - 1 > limit ifTrue: [ ^ false ].
	^ self in: bytes at: start is: aString! !

!WebChannel class methodsFor: 'dispatching'!
in: bytes at: start is: aString

	start + aString size - 1 > bytes size ifTrue: [ ^ false ].
	aString doWithIndex: [ :c :k | (bytes at: start + k - 1) = c asInteger ifFalse: [ ^ false ] ].
	^ true! !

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
	aCall origin == #vm ifTrue: [
		(self trackVMOriginProcess: process) ifFalse: [
			RunningCount := RunningCount - 1.
			Calls removeKey: aCall id ifAbsent: [ nil ].
			aCall state: #refused.
			aCall discard.
			process terminate.
			^ self refuse: aCall id status: 4 value: (self problem: 'BusyError' text: 'too many concurrent #vm calls (VM-origin tracking table full)') ] ].
	aCall process: process.
	aCall ownedAt: (self own: process).
	process resume! !

!WebChannel class methodsFor: 'dispatching'!
launchWaiting
	"Run the calls that wait, while there is room (a call cancelled while it waited is skipped)"

	| next |
	Waiting ifNil: [ ^ self ].
	[ RunningCount < MaxRunning and: [ Waiting notEmpty ] ] whileTrue: [
		next := Waiting removeFirst.
		next state == #waiting ifTrue: [ self launch: next ] ]! !

!WebChannel class methodsFor: 'dispatching'!
cancel: id
	"The caller gave up (a cancel, a timeout): forget the call, which answers nobody, and
	 terminate its process (later, from a process of its own: terminateLater:).  A #ui call that
	 the UI process runs already goes on, unanswered, and still catches its errors"

	| call waited |
	call := Calls removeKey: id ifAbsent: [ ^ self ].
	waited := call state == #waiting.
	call state == #running ifTrue: [ RunningCount := RunningCount - 1 ].
	call state: #cancelled.
	call discard.
	call process ifNotNil: [ :process |
		self terminateLater: process ownedAt: call ownedAt isVM: call origin == #vm ].
	waited ifTrue: [ self compactWaiting ].
	self launchWaiting! !

!WebChannel class methodsFor: 'dispatching'!
compactWaiting
	"Drop the calls cancelled while they waited, once they are more than half of Waiting and
	 1024 (amortized O(1) a cancel; launchWaiting skips the others)"

	Waiting size > ((Calls size - RunningCount) * 2 + 1024) ifTrue: [
		Waiting := Waiting select: [ :call | call state == #waiting ] ]! !

!WebChannel class methodsFor: 'dispatching'!
run: aCall
	"In the process of the call (#fork), the UI process (#ui) or the dispatcher (#now): read the
	 arguments, evaluate the handler, encode the answer (the value, the error that the handler
	 raised); then finish: hands it to the dispatcher, whatever happens (a process terminated
	 answers ProcessTerminated)"

	| block args value status |
	(aCall state == #running and: [ (block := aCall block) notNil ]) ifFalse: [ ^ self ].
	[	args := [ aCall readArgs ]
			on: Error
			do: [ :error |
				status := 2.
				error return: (self problem: 'BadRequest' text: ((self describe: error) at: 'message')) ].
		status
			ifNil: [
				value := [ block cull: args ]
					on: Exception
					do: [ :exception |
						"a call forgotten (in the startUp: of the next session, for the process of a call
						 that saved the image, in which the command line and the REPL may then run)
						 catches nothing"
						((self passes: exception) or: [ aCall state == #forgotten ])
							ifTrue: [ exception pass ]
							ifFalse: [
								status := 1.
								exception return: (self describe: exception) ] ].
				status ifNil: [ status := 0 ] ]
			ifNotNil: [ value := args ].
		aCall answer: (self encode: value status: status) ]
		ensure: [ self finish: aCall ]! !

!WebChannel class methodsFor: 'dispatching'!
finish: aCall
	"Hand aCall to the dispatcher: a #now call is in it; a #fork or #ui call goes into Finished,
	 and the dispatcher is woken.  Never fails"

	aCall answer ifNil: [
		aCall answer: 1 -> (self problemBytes: 'ProcessTerminated' text: 'the process of the call was terminated') ].
	aCall mode == #now ifTrue: [ ^ self safely: [ self end: aCall ] ].
	Finished ifNotNil: [ :queue | queue nextPut: aCall ].
	self wake! !

!WebChannel class methodsFor: 'dispatching'!
end: aCall
	"In the dispatcher: answer aCall, unless it was cancelled or forgotten, or is of another
	 epoch"

	| answer |
	aCall epoch = Epoch ifFalse: [ ^ self ].
	aCall state == #running ifFalse: [ ^ self ].
	aCall state: #done.
	aCall mode == #now ifFalse: [
		(Calls at: aCall id ifAbsent: [ nil ]) == aCall ifTrue: [ Calls removeKey: aCall id ].
		RunningCount := RunningCount - 1 ].
	answer := aCall answer.
	self primReply: aCall id epoch: aCall epoch status: answer key bytes: answer value! !

!WebChannel class methodsFor: 'dispatching'!
refuse: id status: status value: aDictionary
	"Answer the call id at once, of this epoch"

	^ self primReply: id epoch: Epoch status: status bytes: (self problemBytes: (aDictionary at: 'error') text: (aDictionary at: 'message'))! !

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
	text := [ anException messageText ] on: Exception do: [ :error | error return: nil ].
	(text notNil and: [ text asString notEmpty ]) ifFalse: [
		text := [ anException description ] on: Exception do: [ :error | error return: nil ] ].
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
		nextPutAll: (self sanitized: anException description asString);
		lf;
		flush ] on: Error do: [ :error | error return: nil ]! !

!WebChannel class methodsFor: 'serializing'!
encode: anObject status: status
	"status -> the UTF-8 bytes of the JSON of anObject.  Never fails: a value that is not JSON is
	 a SerializationError (status 4), an error whose text cannot be encoded is sanitized"

	| reason |
	(self jsonBytesOf: anObject ifNot: [ :text | reason := text. nil ]) ifNotNil: [ :bytes | ^ status -> bytes ].
	status = 0 ifTrue: [
		^ 4 -> (self problemBytes: 'SerializationError' text: 'the answer, ' , (self printStringOf: anObject limitedTo: 100) ,
			', is not JSON: ' , reason) ].
	^ status -> (self problemBytes: ([ anObject at: 'error' ] on: Error do: [ :error | error return: 'Error' ])
		text: ([ anObject at: 'message' ] on: Error do: [ :error | error return: reason ]))! !

!WebChannel class methodsFor: 'serializing'!
jsonBytesOf: anObject ifNot: aBlock
	"The UTF-8 bytes of the JSON of anObject, or the value of aBlock with the reason why not"

	| reason bytes |
	bytes := [ self utf8Of: (STONJSON toString: anObject) ]
		on: Exception
		do: [ :exception |
			(self passes: exception)
				ifTrue: [ exception pass ]
				ifFalse: [
					reason := (self describe: exception) at: 'message'.
					exception return: nil ] ].
	^ bytes ifNil: [ aBlock value: reason ]! !

!WebChannel class methodsFor: 'serializing'!
problemBytes: aName text: aString
	"The JSON bytes of {error: aName, message: aString}, sanitized: never fails"

	^ [ self utf8Of: (STONJSON toString: (self problem: (self sanitized: aName asString) text: (self sanitized: aString asString))) ]
		on: Exception
		do: [ :exception | exception return: '{"error":"SerializationError","message":"the answer cannot be encoded"}' asByteArray ]! !

!WebChannel class methodsFor: 'serializing'!
sanitized: aString
	"aString with ? in place of what UTF-8 cannot encode: a surrogate, a code point beyond
	 16r10FFFF"

	^ [ aString isByteString
		ifTrue: [ aString ]
		ifFalse: [
			aString collect: [ :c |
				| code |
				code := c asInteger.
				((code between: 16rD800 and: 16rDFFF) or: [ code > 16r10FFFF ])
					ifTrue: [ $? ]
					ifFalse: [ c ] ] ] ]
		on: Exception
		do: [ :exception | exception return: 'a text that cannot be encoded' ]! !

!WebChannel class methodsFor: 'serializing'!
utf8Of: aString
	"The UTF-8 bytes of aString: a copy when it is ASCII"

	| bytes |
	(aString isByteString and: [ (ByteString findFirstInString: aString inSet: self highBytes startingAt: 1) = 0 ]) ifTrue: [
		bytes := ByteArray new: aString size.
		bytes replaceFrom: 1 to: aString size with: aString startingAt: 1.
		^ bytes ].
	^ aString utf8Encoded! !

!WebChannel class methodsFor: 'serializing'!
stringOfUtf8: bytes from: start
	"The text of the UTF-8 bytes from start on: a copy when they are ASCII"

	| size string |
	size := bytes size - start + 1.
	string := ByteString new: (size max: 0).
	size > 0 ifTrue: [ string replaceFrom: 1 to: size with: bytes startingAt: start ].
	(ByteString findFirstInString: string inSet: self highBytes startingAt: 1) = 0 ifTrue: [ ^ string ].
	^ (start = 1 ifTrue: [ bytes ] ifFalse: [ bytes copyFrom: start to: bytes size ]) utf8Decoded! !

!WebChannel class methodsFor: 'serializing'!
highBytes
	"The bytes that are not ASCII (a map of ByteString class>>#findFirstInString:inSet:startingAt:)"

	| map |
	map := ByteArray new: 256.
	129 to: 256 do: [ :i | map at: i put: 1 ].
	^ map! !

!WebChannel class methodsFor: 'serializing'!
jsonOrPrintString: anObject
	"anObject when it is JSON, else its printString (sanitized)"

	(self jsonBytesOf: anObject ifNot: [ :reason | nil ]) ifNotNil: [ ^ anObject ].
	^ self sanitized: (self printStringOf: anObject)! !

!WebChannel class methodsFor: 'serializing'!
printStringOf: anObject

	^ [ anObject printString ]
		on: Exception
		do: [ :exception |
			(self passes: exception)
				ifTrue: [ exception pass ]
				ifFalse: [ exception return: 'an object that cannot print itself' ] ]! !

!WebChannel class methodsFor: 'serializing'!
printStringOf: anObject limitedTo: anInteger

	^ [ anObject printStringLimitedTo: anInteger ]
		on: Exception
		do: [ :exception |
			(self passes: exception)
				ifTrue: [ exception pass ]
				ifFalse: [ exception return: 'an object that cannot print itself' ] ]! !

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

!WebChannel class methodsFor: 'primitives'!
primTrackVMOrigin: aProcess

	<primitive: #primitiveJSTrackVMOrigin module: #WebJSPlugin>
	^ false! !

!WebChannel class methodsFor: 'primitives'!
primUntrackVMOrigin: aProcess

	<primitive: #primitiveJSUntrackVMOrigin module: #WebJSPlugin>
	^ false! !

"The VM files this in when the image has not got it (the loader of vm-driver.js, its option
 channel), before the files of its st command: an error here must not keep the REPL, the
 kernel or the world from starting"
([ OSEnvironment current at: 'PHARO_WEB_CHANNEL_BOOT' ifAbsent: [ nil ] ] on: Error do: [ :e | e return: nil ])
	ifNil: [ [ WebChannel boot ] on: Error do: [ :error | WebChannel report: error ] ]!
