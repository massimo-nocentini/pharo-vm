"Synchronous JavaScript and DOM bridge for main-thread Pharo embedding (experimental).

 This package provides WebJS and JSObject for interacting directly with the host page's
 JavaScript runtime and DOM when the WebAssembly VM runs on the main thread (PharoEmbed).

 Security boundary:
 - In Web Worker modes (Console, World, Notebook) and the node CLI, Module.webJS is not
   attached by the host: WebJS isAvailable answers false and every operation signals
   WebJSUnavailableError.
 - Command channel calls arriving from origin #vm (another VM) are refused with
   WebJSSecurityError even on a main-thread embedded VM.

 Handle lifecycle:
 - Each non-primitive JavaScript value reaches Smalltalk as a JSObject holding a unique
   handle id and session epoch.
 - Handles are released automatically when their JSObject is garbage collected via
   FinalizationRegistry default (using WebJSFinalizer), or earlier via JSObject>>#release.
 - A session restart opens a fresh epoch so handles saved in an image can never alias
   objects in a later VM session.

 DOM events:
 - addEventListener:do: registers a DOM listener in host/web-js.js.  When the event fires,
   optional synchronous flags (preventDefault, stopPropagation) run immediately in JS, the
   event object is wrapped in a handle and queued, and the host signals EventSemaphore.
 - A dispatcher process at userSchedulingPriority + 1 drains the queue at the next slice
   (never re-entering interpret() unsafely) and runs each Smalltalk block in a forked
   process with error isolation so Smalltalk exceptions never crash the host page.

 Compatible with Pharo 12 and Pharo 15 (every class defined first, one method per
 methodsFor: section, ASCII only, ifNil:/ifNotNil: style)."

| slots |
slots := #(#jsName).
((Smalltalk hasClassNamed: #WebJSError) and: [ (Smalltalk at: #WebJSError) instVarNames asArray = slots ])
	ifFalse: [
		(Error << #WebJSError
			slots: slots;
			package: 'WebJS') install ]!

(Smalltalk hasClassNamed: #WebJSUnavailableError)
	ifFalse: [
		(WebJSError << #WebJSUnavailableError
			package: 'WebJS') install ]!

(Smalltalk hasClassNamed: #WebJSSecurityError)
	ifFalse: [
		(WebJSError << #WebJSSecurityError
			package: 'WebJS') install ]!

(Smalltalk hasClassNamed: #WebJSHandleError)
	ifFalse: [
		(WebJSError << #WebJSHandleError
			package: 'WebJS') install ]!

| shared |
shared := { #UniqueInstance }.
((Smalltalk hasClassNamed: #WebJSUndefined) and: [ (Smalltalk at: #WebJSUndefined) classVarNames asSet = shared asSet ])
	ifFalse: [
		(Object << #WebJSUndefined
			sharedVariables: shared;
			package: 'WebJS') install ]!

| slots |
slots := #(#handle #epoch).
((Smalltalk hasClassNamed: #WebJSFinalizer) and: [ (Smalltalk at: #WebJSFinalizer) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #WebJSFinalizer
			slots: slots;
			package: 'WebJS') install ]!

| slots |
slots := #(#id #epoch #eventType #block #once #removed).
((Smalltalk hasClassNamed: #WebJSListener) and: [ (Smalltalk at: #WebJSListener) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #WebJSListener
			slots: slots;
			package: 'WebJS') install ]!

| slots |
slots := #(#handle #epoch #finalizer).
((Smalltalk hasClassNamed: #JSObject) and: [ (Smalltalk at: #JSObject) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #JSObject
			slots: slots;
			package: 'WebJS') install ]!

| shared |
shared := { #EventSemaphore. #Dispatcher. #Epoch. #OpenSession. #Listeners. #NextListenerId. #Stamp. #CallbackErrorHandler }.
((Smalltalk hasClassNamed: #WebJS) and: [ (Smalltalk at: #WebJS) classVarNames asSet = shared asSet ])
	ifFalse: [
		(Object << #WebJS
			sharedVariables: shared;
			package: 'WebJS') install ]!

!WebJSError class methodsFor: 'signaling'!
signal: aMessage name: aJSName

	^ (self new
		jsName: aJSName;
		yourself) signal: aMessage! !

!WebJSError methodsFor: 'accessing'!
jsName

	^ jsName ifNil: [ self class name asString ]! !

!WebJSError methodsFor: 'accessing'!
jsName: aString

	jsName := aString! !

!WebJSUndefined class methodsFor: 'accessing'!
uniqueInstance

	^ UniqueInstance ifNil: [ UniqueInstance := self new ]! !

!WebJSUndefined methodsFor: 'printing'!
printOn: aStream

	aStream nextPutAll: 'JS undefined'! !

!WebJSFinalizer methodsFor: 'initialization'!
handle: aHandle epoch: anEpoch

	handle := aHandle.
	epoch := anEpoch! !

!WebJSFinalizer methodsFor: 'finalization'!
finalize

	| h e |
	h := handle.
	e := epoch.
	handle := 0.
	(h notNil and: [ h > 0 and: [ e notNil and: [ e > 0 ] ] ]) ifTrue: [
		WebJS primRelease: h epoch: e ]! !

!WebJSFinalizer methodsFor: 'finalization'!
cancel

	handle := 0! !

!WebJSListener methodsFor: 'initialization'!
id: anInteger epoch: anEpoch eventType: aString block: aBlock once: aBoolean

	id := anInteger.
	epoch := anEpoch.
	eventType := aString.
	block := aBlock.
	once := aBoolean.
	removed := false! !

!WebJSListener methodsFor: 'accessing'!
id

	^ id! !

!WebJSListener methodsFor: 'accessing'!
epoch

	^ epoch! !

!WebJSListener methodsFor: 'accessing'!
eventType

	^ eventType! !

!WebJSListener methodsFor: 'accessing'!
block

	^ block! !

!WebJSListener methodsFor: 'testing'!
isOnce

	^ once == true! !

!WebJSListener methodsFor: 'testing'!
isRemoved

	^ removed == true! !

!WebJSListener methodsFor: 'lifecycle'!
markRemoved

	removed := true.
	block := nil! !

!WebJSListener methodsFor: 'lifecycle'!
remove

	removed == true ifTrue: [ ^ false ].
	^ WebJS unregisterListener: self! !

!WebJSListener methodsFor: 'lifecycle'!
dispose

	^ self remove! !

!JSObject class methodsFor: 'testing'!
isAvailable

	^ WebJS isAvailable! !

!JSObject class methodsFor: 'accessing'!
global

	^ WebJS global! !

!JSObject class methodsFor: 'accessing'!
window

	^ WebJS window! !

!JSObject class methodsFor: 'accessing'!
document

	^ WebJS document! !

!JSObject class methodsFor: 'evaluating'!
eval: aJSString

	^ WebJS eval: aJSString! !

!JSObject class methodsFor: 'instance creation'!
new: aConstructorName

	^ WebJS new: aConstructorName withArguments: #()! !

!JSObject class methodsFor: 'instance creation'!
new: aConstructorName withArguments: anArray

	^ WebJS new: aConstructorName withArguments: anArray! !

!JSObject class methodsFor: 'private'!
fromHandle: aHandle epoch: anEpoch

	^ self basicNew initializeHandle: aHandle epoch: anEpoch register: aHandle > 0! !

!JSObject class methodsFor: 'private'!
globalHandle: anEpoch

	^ self basicNew initializeHandle: 0 epoch: anEpoch register: false! !

!JSObject methodsFor: 'initialization'!
initializeHandle: aHandle epoch: anEpoch register: aBoolean

	handle := aHandle.
	epoch := anEpoch.
	aBoolean ifTrue: [
		finalizer := WebJSFinalizer new handle: aHandle epoch: anEpoch.
		FinalizationRegistry default add: self finalizer: finalizer ]! !

!JSObject methodsFor: 'accessing'!
handle

	^ handle! !

!JSObject methodsFor: 'accessing'!
epoch

	^ epoch! !

!JSObject methodsFor: 'testing'!
isReleased

	^ handle isNil or: [ handle < 0 ]! !

!JSObject methodsFor: 'lifecycle'!
release
	"Release this handle explicitly before garbage collection.  Idempotent; global (0) is a no-op."

	| h e f |
	h := handle.
	e := epoch.
	f := finalizer.
	(h isNil or: [ h <= 0 ]) ifTrue: [ ^ false ].
	handle := -1.
	finalizer := nil.
	f ifNotNil: [ f cancel ].
	^ WebJS primRelease: h epoch: e! !

!JSObject methodsFor: 'lifecycle'!
dispose

	^ self release! !

!JSObject methodsFor: 'private'!
activeHandle

	self isReleased ifTrue: [
		WebJSHandleError signal: 'JSObject handle has already been released' name: 'WebJSHandleError' ].
	^ handle! !

!JSObject methodsFor: 'private'!
activeHandleForEpoch: activeEpoch

	self isReleased ifTrue: [
		WebJSHandleError signal: 'JSObject handle has already been released' name: 'WebJSHandleError' ].
	(handle > 0 and: [ epoch ~= activeEpoch ]) ifTrue: [
		WebJSHandleError signal: 'Stale JSObject handle from an earlier session' name: 'WebJSHandleError' ].
	^ handle! !

!JSObject methodsFor: 'properties'!
at: aPropertyName

	^ WebJS invokeOp: 1 targetObject: self with: [ :s |
		WebJS writeValue: aPropertyName on: s depth: 0 ]! !

!JSObject methodsFor: 'properties'!
at: aPropertyName put: aValue

	WebJS invokeOp: 2 targetObject: self with: [ :s |
		WebJS writeValue: aPropertyName on: s depth: 0.
		WebJS writeValue: aValue on: s depth: 0 ].
	^ aValue! !

!JSObject methodsFor: 'properties'!
deleteProperty: aPropertyName

	^ WebJS invokeOp: 3 targetObject: self with: [ :s |
		WebJS writeValue: aPropertyName on: s depth: 0 ]! !

!JSObject methodsFor: 'properties'!
removeKey: aPropertyName

	^ self deleteProperty: aPropertyName! !

!JSObject methodsFor: 'properties'!
hasProperty: aPropertyName

	^ WebJS invokeOp: 4 targetObject: self with: [ :s |
		WebJS writeValue: aPropertyName on: s depth: 0 ]! !

!JSObject methodsFor: 'properties'!
includesKey: aPropertyName

	^ self hasProperty: aPropertyName! !

!JSObject methodsFor: 'properties'!
keys

	^ WebJS invokeOp: 12 targetObject: self with: [ :s | ]! !

!JSObject methodsFor: 'calling'!
call: aMethodName

	^ self call: aMethodName withArguments: #()! !

!JSObject methodsFor: 'calling'!
call: aMethodName with: anArg

	^ self call: aMethodName withArguments: { anArg }! !

!JSObject methodsFor: 'calling'!
call: aMethodName with: arg1 with: arg2

	^ self call: aMethodName withArguments: { arg1. arg2 }! !

!JSObject methodsFor: 'calling'!
call: aMethodName withArguments: anArray

	^ WebJS invokeOp: 5 targetObject: self with: [ :s |
		WebJS writeString: aMethodName asString on: s.
		WebJS writeUint32: anArray size on: s.
		anArray do: [ :arg | WebJS writeValue: arg on: s depth: 0 ] ]! !

!JSObject methodsFor: 'calling'!
applyThis: aReceiver withArguments: anArray

	^ WebJS invokeOp: 6 targetObject: self with: [ :s |
		WebJS writeValue: aReceiver on: s depth: 0.
		WebJS writeUint32: anArray size on: s.
		anArray do: [ :arg | WebJS writeValue: arg on: s depth: 0 ] ]! !

!JSObject methodsFor: 'calling'!
value

	^ self applyThis: WebJS undefined withArguments: #()! !

!JSObject methodsFor: 'calling'!
value: anArg

	^ self applyThis: WebJS undefined withArguments: { anArg }! !

!JSObject methodsFor: 'calling'!
value: arg1 value: arg2

	^ self applyThis: WebJS undefined withArguments: { arg1. arg2 }! !

!JSObject methodsFor: 'calling'!
valueWithArguments: anArray

	^ self applyThis: WebJS undefined withArguments: anArray! !

!JSObject methodsFor: 'calling'!
new

	^ self newWithArguments: #()! !

!JSObject methodsFor: 'calling'!
newWithArguments: anArray

	^ WebJS invokeOp: 7 targetObject: self with: [ :s |
		WebJS writeUint32: anArray size on: s.
		anArray do: [ :arg | WebJS writeValue: arg on: s depth: 0 ] ]! !

!JSObject methodsFor: 'reflective operations'!
doesNotUnderstand: aMessage
	"Unary selector -> property get (document body, el textContent).
	 Single-keyword selector -> call method if JS property is a function, else property set
	   (document getElementById: 'x' calls; el textContent: 'hi' sets).
	 Multi-keyword selector -> method call named by the first keyword
	   (el setAttribute: 'id' with: 'btn' calls el.setAttribute('id', 'btn'))."

	| selector args count name colon |
	selector := aMessage selector asString.
	args := aMessage arguments.
	count := args size.
	count = 0 ifTrue: [ ^ self at: selector ].
	count = 1 ifTrue: [
		name := (selector endsWith: ':')
			ifTrue: [ selector copyFrom: 1 to: selector size - 1 ]
			ifFalse: [ selector ].
		^ WebJS invokeOp: 13 targetObject: self with: [ :s |
			WebJS writeString: name on: s.
			WebJS writeValue: args first on: s depth: 0 ] ].
	colon := selector indexOf: $:.
	name := colon > 1 ifTrue: [ selector copyFrom: 1 to: colon - 1 ] ifFalse: [ selector ].
	^ self call: name withArguments: args! !

!JSObject methodsFor: 'events'!
addEventListener: anEventType do: aBlock

	^ self addEventListener: anEventType do: aBlock options: nil! !

!JSObject methodsFor: 'events'!
addEventListener: anEventType do: aBlock options: aDictionaryOrNil

	^ WebJS registerListenerOn: self type: anEventType block: aBlock options: aDictionaryOrNil! !

!JSObject methodsFor: 'events'!
on: anEventType do: aBlock

	^ self addEventListener: anEventType do: aBlock options: nil! !

!JSObject methodsFor: 'events'!
on: anEventType do: aBlock options: aDictionaryOrNil

	^ self addEventListener: anEventType do: aBlock options: aDictionaryOrNil! !

!JSObject methodsFor: 'events'!
removeEventListener: aListener

	aListener ifNil: [ ^ false ].
	^ aListener remove! !

!JSObject methodsFor: 'comparing'!
= anObject

	| activeEpoch |
	self == anObject ifTrue: [ ^ true ].
	(anObject isKindOf: JSObject) ifFalse: [ ^ false ].
	(self isReleased or: [ anObject isReleased ]) ifTrue: [ ^ false ].
	activeEpoch := WebJS currentEpoch ifNil: [ ^ false ].
	(handle > 0 and: [ epoch ~= activeEpoch ]) ifTrue: [ ^ false ].
	(anObject handle > 0 and: [ anObject epoch ~= activeEpoch ]) ifTrue: [ ^ false ].
	^ WebJS invokeOp: 9 targetObject: self with: [ :s |
		WebJS writeUint32: (anObject activeHandleForEpoch: activeEpoch) on: s ]! !

!JSObject methodsFor: 'comparing'!
hash
	"Constant across all JSObject proxies so a = b => a hash = b hash holds even when
	 distinct handles wrap the same JS object (or globalThis === window) and after release."

	^ self class identityHash! !

!JSObject methodsFor: 'inspecting'!
jsTypeOf

	^ WebJS invokeOp: 10 targetObject: self with: [ :s | ]! !

!JSObject methodsFor: 'inspecting'!
isInstanceOf: aConstructorJSObject

	(aConstructorJSObject isKindOf: JSObject) ifFalse: [ ^ false ].
	^ WebJS invokeOp: 11 targetObject: self with: [ :s |
		WebJS writeUint32: (aConstructorJSObject activeHandleForEpoch: WebJS currentEpoch) on: s ]! !

!JSObject methodsFor: 'converting'!
asJSString

	^ WebJS invokeOp: 14 targetObject: self with: [ :s | ]! !

!JSObject methodsFor: 'converting'!
asByteArray

	^ WebJS invokeOp: 15 targetObject: self with: [ :s | ]! !

!JSObject methodsFor: 'printing'!
printOn: aStream

	aStream nextPutAll: 'a JSObject('.
	self isReleased
		ifTrue: [ aStream nextPutAll: 'released' ]
		ifFalse: [
			handle = 0
				ifTrue: [ aStream nextPutAll: 'globalThis' ]
				ifFalse: [
					aStream nextPutAll: '#'; print: handle ] ].
	aStream nextPut: $)! !

!WebJS class methodsFor: 'testing'!
isAvailable

	^ self primIsAvailable! !

!WebJS class methodsFor: 'running'!
start
	"Open the JS bridge for this session and start the DOM event dispatcher.
	 Clears any listeners from an earlier session.  Answers whether the bridge is available."

	| semaphore index epoch old |
	self retire.
	Epoch := nil.
	OpenSession := nil.
	Listeners ifNotNil: [ :dict | dict valuesDo: [ :l | l markRemoved ] ].
	Listeners := Dictionary new.
	NextListenerId := 0.
	self registerStartUp.
	self primIsAvailable ifFalse: [ ^ false ].
	old := EventSemaphore.
	EventSemaphore := nil.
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
	EventSemaphore := semaphore.
	Epoch := epoch.
	OpenSession := Smalltalk session.
	self spawnDispatcherOn: semaphore.
	^ true! !

!WebJS class methodsFor: 'running'!
boot

	(OpenSession == Smalltalk session and: [ EventSemaphore notNil and: [ Epoch notNil ] ])
		ifTrue: [
			self spawnDispatcherOn: EventSemaphore.
			^ true ].
	^ self start! !

!WebJS class methodsFor: 'running'!
stop

	self close! !

!WebJS class methodsFor: 'running'!
close

	self retire.
	Epoch := nil.
	OpenSession := nil.
	Listeners ifNotNil: [ :dict | dict valuesDo: [ :l | l markRemoved ] ].
	Listeners := Dictionary new.
	EventSemaphore ifNotNil: [ :old |
		EventSemaphore := nil.
		self primOpen: 0.
		Smalltalk unregisterExternalObject: old ]! !

!WebJS class methodsFor: 'running'!
retire

	| dispatcher |
	dispatcher := Dispatcher.
	Dispatcher := nil.
	(dispatcher notNil and: [ dispatcher ~~ Processor activeProcess ]) ifTrue: [
		dispatcher terminate ]! !

!WebJS class methodsFor: 'running'!
spawnDispatcherOn: aSemaphore

	| old |
	old := Dispatcher.
	Dispatcher := [ self dispatchOn: aSemaphore ] newProcess.
	Dispatcher
		priority: Processor userSchedulingPriority + 1;
		name: 'WebJS events'.
	(old notNil and: [ old ~~ Processor activeProcess ]) ifTrue: [ old terminate ].
	Dispatcher resume! !

!WebJS class methodsFor: 'running'!
ownsProcess: aProcess

	aProcess ifNil: [ ^ false ].
	^ aProcess == Dispatcher! !

!WebJS class methodsFor: 'system startup'!
registerStartUp

	(SessionManager default hasRegistered: self name) ifFalse: [
		SessionManager default registerUserClassNamed: self name ]! !

!WebJS class methodsFor: 'system startup'!
startUp: isImageStarting

	isImageStarting ifTrue: [ self start ]! !

!WebJS class methodsFor: 'system startup'!
shutDown: quitting! !

!WebJS class methodsFor: 'loading'!
load: aPath
	"Quiet stamp-check loader (matching WebChannel): returns true when the image already has
	 this version of web-js.st and only needs WebJS boot; false when it must be filed in."

	| bytes |
	bytes := [ self bytesOfFile: aPath ] on: Error do: [ :error | error return: nil ].
	bytes ifNil: [ ^ true ].
	(self isStamped: bytes) ifFalse: [ ^ false ].
	[ self boot ] on: Error do: [ :error | self reportError: error ].
	^ true! !

!WebJS class methodsFor: 'loading'!
stampFile: aPath

	self stamp: (self bytesOfFile: aPath)! !

!WebJS class methodsFor: 'loading'!
stamp: aByteArray

	Stamp := self stampOf: aByteArray! !

!WebJS class methodsFor: 'loading'!
isStamped: aByteArray

	^ Stamp notNil and: [ Stamp = (self stampOf: aByteArray) ]! !

!WebJS class methodsFor: 'loading'!
stampOf: aByteArray

	^ aByteArray size printString , '-' , aByteArray asByteArray hash printString! !

!WebJS class methodsFor: 'loading'!
bytesOfFile: aPath

	^ aPath asFileReference binaryReadStreamDo: [ :stream | stream upToEnd ]! !

!WebJS class methodsFor: 'security'!
currentEpoch

	(OpenSession == Smalltalk session and: [ Epoch notNil ]) ifFalse: [ ^ nil ].
	^ Epoch! !

!WebJS class methodsFor: 'security'!
checkAccess
	"Enforce trust boundary and availability; answer the active epoch."

	| channel |
	channel := Smalltalk at: #WebChannel ifAbsent: [ nil ].
	(channel notNil and: [ (channel respondsTo: #isVMOriginCall) and: [ channel isVMOriginCall ] ])
		ifTrue: [
			WebJSSecurityError
				signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
				name: 'WebJSSecurityError' ].
	self primIsAvailable ifFalse: [
		WebJSUnavailableError
			signal: 'The JavaScript/DOM bridge is only available in main-thread embedded mode'
			name: 'WebJSUnavailableError' ].
	(OpenSession == Smalltalk session and: [ Epoch notNil ]) ifFalse: [ self start ].
	Epoch ifNil: [
		WebJSUnavailableError
			signal: 'The JavaScript/DOM bridge could not be opened'
			name: 'WebJSUnavailableError' ].
	^ Epoch! !

!WebJS class methodsFor: 'accessing'!
global

	^ JSObject globalHandle: self checkAccess! !

!WebJS class methodsFor: 'accessing'!
window

	^ self global at: 'window'! !

!WebJS class methodsFor: 'accessing'!
document

	^ self global at: 'document'! !

!WebJS class methodsFor: 'accessing'!
undefined

	^ WebJSUndefined uniqueInstance! !

!WebJS class methodsFor: 'evaluating'!
eval: aJSString

	^ self invokeOp: 8 target: 0 with: [ :s |
		self writeString: aJSString asString on: s ]! !

!WebJS class methodsFor: 'instance creation'!
new: aConstructorName

	^ self new: aConstructorName withArguments: #()! !

!WebJS class methodsFor: 'instance creation'!
new: aConstructorName withArguments: anArray

	| ctor |
	ctor := self global at: aConstructorName asString.
	(ctor isKindOf: JSObject) ifFalse: [
		WebJSError signal: aConstructorName asString , ' is not a JS constructor' name: 'TypeError' ].
	^ [ ctor newWithArguments: anArray ] ensure: [ ctor release ]! !

!WebJS class methodsFor: 'diagnostics'!
stats
	"Answer a Dictionary with live JS bridge counters (handles, listeners, queuedEvents, allocated, released, epoch)."

	| raw |
	raw := self invokeOp: 18 target: 0 with: [ :s | ].
	^ Dictionary new
		at: 'handles' put: (raw at: 1);
		at: 'listeners' put: (raw at: 2);
		at: 'queuedEvents' put: (raw at: 3);
		at: 'allocated' put: (raw at: 4);
		at: 'released' put: (raw at: 5);
		at: 'epoch' put: (raw at: 6);
		yourself! !

!WebJS class methodsFor: 'diagnostics'!
handleCount

	^ (self invokeOp: 18 target: 0 with: [ :s | ]) at: 1! !

!WebJS class methodsFor: 'diagnostics'!
listenerCount

	^ (self invokeOp: 18 target: 0 with: [ :s | ]) at: 2! !

!WebJS class methodsFor: 'events'!
onCallbackError: aBlockOrNil
	"Optional hook [ :error :listener | ... ] called when a Smalltalk DOM event callback raises an Error."

	CallbackErrorHandler := aBlockOrNil! !

!WebJS class methodsFor: 'events'!
registerListenerOn: aJSObject type: anEventType block: aBlock options: aDictionaryOrNil

	| epoch targetHandle id flags capture prevent stop once listener |
	epoch := self checkAccess.
	targetHandle := aJSObject activeHandleForEpoch: epoch.
	capture := false.
	prevent := false.
	stop := false.
	once := false.
	aDictionaryOrNil ifNotNil: [ :opts |
		capture := (opts at: 'capture' ifAbsent: [ opts at: #capture ifAbsent: [ false ] ]) == true.
		prevent := (opts at: 'preventDefault' ifAbsent: [ opts at: #preventDefault ifAbsent: [ false ] ]) == true.
		stop := (opts at: 'stopPropagation' ifAbsent: [ opts at: #stopPropagation ifAbsent: [ false ] ]) == true.
		once := (opts at: 'once' ifAbsent: [ opts at: #once ifAbsent: [ false ] ]) == true ].
	flags := (capture ifTrue: [ 1 ] ifFalse: [ 0 ])
		+ (prevent ifTrue: [ 2 ] ifFalse: [ 0 ])
		+ (stop ifTrue: [ 4 ] ifFalse: [ 0 ])
		+ (once ifTrue: [ 8 ] ifFalse: [ 0 ]).
	NextListenerId := (NextListenerId ifNil: [ 0 ]) + 1.
	id := NextListenerId.
	listener := WebJSListener new
		id: id
		epoch: epoch
		eventType: anEventType asString
		block: aBlock
		once: once.
	(Listeners ifNil: [ Listeners := Dictionary new ]) at: id put: listener.
	[ self invokeOp: 16 target: targetHandle with: [ :s |
		self writeUint32: id on: s.
		s nextPut: flags.
		self writeString: anEventType asString on: s ] ]
		on: Error
		do: [ :err |
			Listeners removeKey: id ifAbsent: [ nil ].
			listener markRemoved.
			err pass ].
	^ listener! !

!WebJS class methodsFor: 'events'!
unregisterListener: aListener

	| id removed |
	aListener isRemoved ifTrue: [ ^ false ].
	id := aListener id.
	aListener markRemoved.
	Listeners ifNotNil: [ :dict | dict removeKey: id ifAbsent: [ nil ] ].
	(OpenSession == Smalltalk session and: [ Epoch notNil and: [ aListener epoch = Epoch and: [ self primIsAvailable ] ] ])
		ifFalse: [ ^ false ].
	removed := [ self invokeOp: 17 target: 0 with: [ :s |
		self writeUint32: id on: s ] ] on: Error do: [ :e | e return: false ].
	^ removed == true! !

!WebJS class methodsFor: 'events'!
dispatchOn: aSemaphore

	| me |
	me := Processor activeProcess.
	[ [ Dispatcher == me ] whileTrue: [
		self drainEvents: me.
		Dispatcher == me ifTrue: [ aSemaphore wait ] ] ]
		ensure: [
			Dispatcher == me ifTrue: [
				Dispatcher := nil.
				EventSemaphore ifNotNil: [ :sem | self spawnDispatcherOn: sem ] ] ]! !

!WebJS class methodsFor: 'events'!
drainEvents: me

	| record |
	[ Dispatcher == me and: [ (record := self primNextEvent: false) notNil ] ] whileTrue: [
		record == #retry ifFalse: [
			[ self deliverEventRecord: record ]
				on: Error
				do: [ :error | self reportError: error ] ] ]! !

!WebJS class methodsFor: 'events'!
deliverEventRecord: aByteArray

	| listenerId eventHandle recEpoch onceFired listener block event |
	aByteArray size < 13 ifTrue: [ ^ self ].
	listenerId := self readUint32From: aByteArray at: 1.
	eventHandle := self readUint32From: aByteArray at: 5.
	recEpoch := self readUint32From: aByteArray at: 9.
	onceFired := (aByteArray at: 13) ~= 0.
	(Epoch notNil and: [ recEpoch = Epoch ]) ifFalse: [
		self primRelease: eventHandle epoch: recEpoch.
		^ self ].
	listener := Listeners ifNil: [ nil ] ifNotNil: [ :dict | dict at: listenerId ifAbsent: [ nil ] ].
	(listener isNil or: [ listener isRemoved ]) ifTrue: [
		self primRelease: eventHandle epoch: recEpoch.
		^ self ].
	block := listener block.
	onceFired ifTrue: [
		Listeners removeKey: listenerId ifAbsent: [ nil ].
		listener markRemoved ].
	block ifNil: [
		self primRelease: eventHandle epoch: recEpoch.
		^ self ].
	event := JSObject fromHandle: eventHandle epoch: recEpoch.
	[ self runCallback: block with: event listener: listener ]
		forkAt: Processor userSchedulingPriority
		named: 'WebJS event ' , listener eventType! !

!WebJS class methodsFor: 'events'!
runCallback: aBlock with: anEvent listener: aListener

	[ aBlock cull: anEvent ]
		on: Exception
		do: [ :exception |
			(exception isKindOf: Notification)
				ifTrue: [ exception pass ]
				ifFalse: [
					self reportCallbackError: exception listener: aListener.
					exception return: nil ] ]! !

!WebJS class methodsFor: 'events'!
reportCallbackError: anException listener: aListener

	CallbackErrorHandler ifNotNil: [ :handler |
		[ handler cull: anException cull: aListener ]
			on: Error
			do: [ :e | self reportError: e ] ].
	self reportError: anException! !

!WebJS class methodsFor: 'events'!
reportError: anException

	[ Stdio stderr
		nextPutAll: 'WebJS: ';
		nextPutAll: anException description asString;
		lf;
		flush ] on: Error do: [ :e | e return: nil ]! !

!WebJS class methodsFor: 'protocol'!
invokeOp: opCode targetObject: aJSObject with: bodyBlock

	| epoch targetHandle stream req reply |
	epoch := self checkAccess.
	targetHandle := aJSObject activeHandleForEpoch: epoch.
	stream := WriteStream on: (ByteArray new: 64).
	stream nextPut: opCode.
	self writeUint32: epoch on: stream.
	self writeUint32: targetHandle on: stream.
	bodyBlock value: stream.
	req := stream contents.
	reply := self primInvoke: req.
	^ self decodeReply: reply! !

!WebJS class methodsFor: 'protocol'!
invokeOp: opCode target: targetHandle with: bodyBlock

	| epoch stream req reply |
	epoch := self checkAccess.
	stream := WriteStream on: (ByteArray new: 64).
	stream nextPut: opCode.
	self writeUint32: epoch on: stream.
	self writeUint32: targetHandle on: stream.
	bodyBlock value: stream.
	req := stream contents.
	reply := self primInvoke: req.
	^ self decodeReply: reply! !

!WebJS class methodsFor: 'protocol'!
writeUint32: anInteger on: aStream

	aStream
		nextPut: (anInteger bitAnd: 255);
		nextPut: ((anInteger bitShift: -8) bitAnd: 255);
		nextPut: ((anInteger bitShift: -16) bitAnd: 255);
		nextPut: ((anInteger bitShift: -24) bitAnd: 255)! !

!WebJS class methodsFor: 'protocol'!
writeInt32: anInteger on: aStream

	| u |
	u := anInteger < 0 ifTrue: [ anInteger + 4294967296 ] ifFalse: [ anInteger ].
	self writeUint32: u on: aStream! !

!WebJS class methodsFor: 'protocol'!
writeInt64: anInteger on: aStream

	| u |
	u := anInteger < 0 ifTrue: [ anInteger + 18446744073709551616 ] ifFalse: [ anInteger ].
	0 to: 7 do: [ :i |
		aStream nextPut: ((u bitShift: i * -8) bitAnd: 255) ]! !

!WebJS class methodsFor: 'protocol'!
writeFloat64: aFloat on: aStream

	| buf |
	buf := ByteArray new: 8.
	buf doubleAt: 1 put: aFloat asFloat bigEndian: false.
	aStream nextPutAll: buf! !

!WebJS class methodsFor: 'protocol'!
writeString: aString on: aStream

	| bytes |
	bytes := aString utf8Encoded.
	aStream nextPut: 6.
	self writeUint32: bytes size on: aStream.
	aStream nextPutAll: bytes! !

!WebJS class methodsFor: 'protocol'!
writeValue: anObject on: aStream depth: depth

	depth > 32 ifTrue: [
		WebJSError signal: 'Value nesting too deep when marshaling to JavaScript' name: 'RangeError' ].
	anObject ifNil: [ ^ aStream nextPut: 0 ].
	anObject == WebJSUndefined uniqueInstance ifTrue: [ ^ aStream nextPut: 1 ].
	anObject == false ifTrue: [ ^ aStream nextPut: 2 ].
	anObject == true ifTrue: [ ^ aStream nextPut: 3 ].
	anObject isInteger ifTrue: [
		(anObject between: -2147483648 and: 2147483647) ifTrue: [
			aStream nextPut: 4.
			^ self writeInt32: anObject on: aStream ].
		(anObject between: -9007199254740991 and: 9007199254740991) ifTrue: [
			aStream nextPut: 10.
			^ self writeInt64: anObject on: aStream ].
		aStream nextPut: 5.
		^ self writeFloat64: anObject asFloat on: aStream ].
	anObject isFloat ifTrue: [
		aStream nextPut: 5.
		^ self writeFloat64: anObject on: aStream ].
	anObject isString ifTrue: [
		^ self writeString: anObject on: aStream ].
	(anObject isKindOf: JSObject) ifTrue: [
		aStream nextPut: 7.
		self writeUint32: anObject activeHandle on: aStream.
		^ self writeUint32: anObject epoch on: aStream ].
	(anObject isKindOf: ByteArray) ifTrue: [
		aStream nextPut: 9.
		self writeUint32: anObject size on: aStream.
		^ aStream nextPutAll: anObject ].
	(anObject isKindOf: Dictionary) ifTrue: [
		aStream nextPut: 11.
		self writeUint32: anObject size on: aStream.
		anObject keysAndValuesDo: [ :k :v |
			self writeString: k asString on: aStream.
			self writeValue: v on: aStream depth: depth + 1 ].
		^ self ].
	((anObject isKindOf: Array) or: [ anObject isKindOf: OrderedCollection ]) ifTrue: [
		aStream nextPut: 8.
		self writeUint32: anObject size on: aStream.
		anObject do: [ :each | self writeValue: each on: aStream depth: depth + 1 ].
		^ self ].
	WebJSError
		signal: 'Cannot marshal Smalltalk object of class ' , anObject class name , ' to JavaScript'
		name: 'TypeError'! !

!WebJS class methodsFor: 'protocol'!
decodeReply: aByteArray

	| status cursor name message |
	(aByteArray isNil or: [ aByteArray isEmpty ]) ifTrue: [
		WebJSError signal: 'Empty reply from JavaScript bridge' name: 'WebJSError' ].
	status := aByteArray at: 1.
	cursor := { 2 }.
	status = 0 ifTrue: [ ^ self readValueFrom: aByteArray cursor: cursor ].
	name := self readValueFrom: aByteArray cursor: cursor.
	message := self readValueFrom: aByteArray cursor: cursor.
	status = 2 ifTrue: [
		name = 'WebJSHandleError' ifTrue: [ WebJSHandleError signal: message name: name ].
		name = 'WebJSUnavailableError' ifTrue: [ WebJSUnavailableError signal: message name: name ] ].
	WebJSError signal: name , ': ' , message name: name! !

!WebJS class methodsFor: 'protocol'!
readUint32From: bytes at: idx

	^ (bytes at: idx)
		+ ((bytes at: idx + 1) bitShift: 8)
		+ ((bytes at: idx + 2) bitShift: 16)
		+ ((bytes at: idx + 3) bitShift: 24)! !

!WebJS class methodsFor: 'protocol'!
readInt32From: bytes at: idx

	| u |
	u := self readUint32From: bytes at: idx.
	^ u >= 2147483648 ifTrue: [ u - 4294967296 ] ifFalse: [ u ]! !

!WebJS class methodsFor: 'protocol'!
readInt64From: bytes at: idx

	| u |
	u := 0.
	0 to: 7 do: [ :i |
		u := u + ((bytes at: idx + i) bitShift: i * 8) ].
	^ u >= 9223372036854775808 ifTrue: [ u - 18446744073709551616 ] ifFalse: [ u ]! !

!WebJS class methodsFor: 'protocol'!
readValueFrom: bytes cursor: cursor

	| pos tag len out h e |
	pos := cursor at: 1.
	tag := bytes at: pos.
	pos := pos + 1.
	tag = 0 ifTrue: [ cursor at: 1 put: pos. ^ nil ].
	tag = 1 ifTrue: [ cursor at: 1 put: pos. ^ nil ].
	tag = 2 ifTrue: [ cursor at: 1 put: pos. ^ false ].
	tag = 3 ifTrue: [ cursor at: 1 put: pos. ^ true ].
	tag = 4 ifTrue: [
		cursor at: 1 put: pos + 4.
		^ self readInt32From: bytes at: pos ].
	tag = 5 ifTrue: [
		cursor at: 1 put: pos + 8.
		^ bytes doubleAt: pos bigEndian: false ].
	tag = 6 ifTrue: [
		len := self readUint32From: bytes at: pos.
		pos := pos + 4.
		cursor at: 1 put: pos + len.
		len = 0 ifTrue: [ ^ '' ].
		^ (bytes copyFrom: pos to: pos + len - 1) utf8Decoded ].
	tag = 7 ifTrue: [
		h := self readUint32From: bytes at: pos.
		e := self readUint32From: bytes at: pos + 4.
		cursor at: 1 put: pos + 8.
		^ JSObject fromHandle: h epoch: e ].
	tag = 8 ifTrue: [
		len := self readUint32From: bytes at: pos.
		cursor at: 1 put: pos + 4.
		out := Array new: len.
		1 to: len do: [ :i |
			out at: i put: (self readValueFrom: bytes cursor: cursor) ].
		^ out ].
	tag = 9 ifTrue: [
		len := self readUint32From: bytes at: pos.
		pos := pos + 4.
		cursor at: 1 put: pos + len.
		len = 0 ifTrue: [ ^ ByteArray new ].
		^ bytes copyFrom: pos to: pos + len - 1 ].
	tag = 10 ifTrue: [
		cursor at: 1 put: pos + 8.
		^ self readInt64From: bytes at: pos ].
	WebJSError signal: 'Unknown value tag from JavaScript bridge: ' , tag printString name: 'WebJSProtocolError'! !

!WebJS class methodsFor: 'primitives'!
primIsAvailable

	<primitive: #primitiveJSIsAvailable module: #WebJSPlugin>
	^ false! !

!WebJS class methodsFor: 'primitives'!
primOpen: semaphoreIndex

	<primitive: #primitiveJSOpen module: #WebJSPlugin>
	^ false! !

!WebJS class methodsFor: 'primitives'!
primInvoke: aByteArray

	<primitive: #primitiveJSInvoke module: #WebJSPlugin error: ec>
	ec == #'unsupported operation' ifTrue: [
		WebJSUnavailableError
			signal: 'The JavaScript/DOM bridge is only available in main-thread embedded mode'
			name: 'WebJSUnavailableError' ].
	ec == #'insufficient object memory' ifTrue: [
		WebJSError
			signal: 'Insufficient object memory for JavaScript bridge reply'
			name: 'RangeError' ].
	WebJSError signal: 'WebJS primitive failed: ' , ec printString name: 'WebJSError'! !

!WebJS class methodsFor: 'primitives'!
primRelease: aHandle epoch: anEpoch

	<primitive: #primitiveJSRelease module: #WebJSPlugin>
	^ false! !

!WebJS class methodsFor: 'primitives'!
primNextEvent: dropIfNoMemory

	<primitive: #primitiveJSNextEvent module: #WebJSPlugin error: ec>
	ec == #'insufficient object memory' ifTrue: [
		dropIfNoMemory ifTrue: [ ^ #retry ].
		Smalltalk garbageCollect.
		^ self primNextEvent: true ].
	ec == #'inappropriate operation' ifTrue: [ ^ #retry ].
	^ nil! !

[ WebJS boot ] on: Error do: [ :error | WebJS reportError: error ]!
