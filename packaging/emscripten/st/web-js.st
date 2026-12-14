"Synchronous JavaScript and DOM bridge for main-thread Pharo embedding (experimental).

 This package provides WebJS and JSObject for interacting directly with the host page's
 JavaScript runtime and DOM when the WebAssembly VM runs on the main thread (PharoEmbed).

 Security boundary:
 - In Web Worker modes (Console, World, Notebook) and the node CLI, Module.webJS is not
   attached by the host (and host/web-js.js is not loaded): WebJS isAvailable answers false
   and every operation signals WebJSUnavailableError.
 - Command channel calls arriving from origin #vm (another VM) are refused #ui mode by
   WebChannel, and refused bridge access with WebJSSecurityError on the executing #fork/#now
   call process (and its cancel unwind terminator) via a C-owned, GC-rooted process table
   in WebJSPlugin.c (as well as WebJS checkOrigin).
 - Honest limit: because Pharo runs a single shared image without per-process capabilities,
   #vm-origin tracking is a best-effort guard on the tracked process and does not propagate
   to blocks handed to another process (fork, UIManager default defer:, WorldState
   addDeferredUIMessage:, timers, or DOM listener blocks).  The real security boundary is
   which handlers accept origin #vm.

 Handle and listener lifecycle:
 - Each non-primitive JavaScript value reaches Smalltalk as a JSObject holding a unique
   handle id and session epoch.
 - Handles are released automatically when their JSObject is garbage collected via
   FinalizationRegistry default (using WebJSFinalizer, registered inside an ensure: unwind
   block so Process>>#terminate cannot corrupt the registry), or earlier via JSObject>>#release.
 - A session restart opens a fresh epoch so handles saved in an image can never alias
   objects in a later VM session.
 - DOM listeners hold their target weakly on the JS side (WeakRef + FinalizationRegistry):
   a listener stays alive as long as its target is reachable in JS (whether attached to the
   live DOM or held offscreen / temporarily detached by page code), and is cleaned up on
   both JS and Smalltalk sides once JS garbage-collects an unreachable target.
 - Avoid capturing a target JSObject inside its own listener block (that forms a cross-heap
   cycle that neither GC can break): callbacks receive the snapshotted currentTarget as a
   second argument ([ :event :target | ... ], via cull:cull:) and event at: 'currentTarget'
   also returns the snapshotted target.  When a block must capture handles, call
   listener remove, el removeAllListeners, WebJS removeListenersIn: container, or group
   listeners in WebJS newScope and call scope release before removing the DOM subtree.

 DOM events:
 - addEventListener:do: registers a DOM listener in host/web-js.js.  When the event fires,
   optional synchronous flags (preventDefault, stopPropagation) run immediately in JS, the
   event object is wrapped in a handle and queued, and the host signals EventSemaphore.
 - A dispatcher process at userSchedulingPriority + 1 drains the queue at the next slice
   (never re-entering interpret() unsafely) with per-listener backpressure (plus a generous
   global safety cap) so one blocked listener cannot starve other listeners.
 - Each listener's callbacks run serially in FIFO order in a per-listener worker process
   with error isolation so Smalltalk exceptions never crash the host page.  Only
   per-listener FIFO order is guaranteed (callbacks of different listeners may interleave if
   a callback yields or blocks); a callback must not wait for a later event of its own
   listener.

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

(Smalltalk hasClassNamed: #WebJSProtocolError)
	ifFalse: [
		(WebJSError << #WebJSProtocolError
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
slots := #(#id #epoch #eventType #block #once #removed #queue #worker #lock #pendingCount #paused).
((Smalltalk hasClassNamed: #WebJSListener) and: [ (Smalltalk at: #WebJSListener) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #WebJSListener
			slots: slots;
			package: 'WebJS') install ]!

| slots |
slots := #(#listeners).
((Smalltalk hasClassNamed: #WebJSListenerScope) and: [ (Smalltalk at: #WebJSListenerScope) instVarNames asArray = slots ])
	ifFalse: [
		(Object << #WebJSListenerScope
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
shared := { #EventSemaphore. #Dispatcher. #Epoch. #OpenSession. #Listeners. #NextListenerId. #Stamp. #CallbackErrorHandler. #PendingLock. #PendingEventCount. #MaxPendingEvents. #MaxPendingPerListener. #Backpressured. #VMOriginSynced. #ChannelClass. #FinalizerQueue. #FinalizerSemaphore. #FinalizerRegistrar. #FinalizerFlushSemaphore. #FinalizerFlusher. #FinalizerFlushSignalled. #FinalizerPending. #SyncFullGCLastAt. #SyncFullGCBackoffMs. #SyncFullGCBackedOff. #BootWaiter. #BootDeferredSession. #BootPendingSession. #BootLock }.
((Smalltalk hasClassNamed: #WebJS) and: [ shared allSatisfy: [ :each | (Smalltalk at: #WebJS) classVarNames includes: each ] ])
	ifFalse: [
		(Object << #WebJS
			sharedVariables: ((Smalltalk hasClassNamed: #WebJS)
				ifTrue: [ ((Smalltalk at: #WebJS) classVarNames asSet addAll: shared; yourself) asArray ]
				ifFalse: [ shared ]);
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
		WebJS primitiveRelease: h epoch: e ]! !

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
	removed := false.
	queue := OrderedCollection new.
	worker := nil.
	lock := Semaphore forMutualExclusion.
	pendingCount := 0.
	paused := false! !

!WebJSListener methodsFor: 'private'!
lock

	^ lock ifNil: [ lock := Semaphore forMutualExclusion ]! !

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

!WebJSListener methodsFor: 'accessing'!
pendingCount

	^ pendingCount ifNil: [ 0 ]! !

!WebJSListener methodsFor: 'testing'!
isOnce

	^ once == true! !

!WebJSListener methodsFor: 'testing'!
isRemoved

	^ removed == true! !

!WebJSListener methodsFor: 'testing'!
isPaused

	^ paused == true! !

!WebJSListener methodsFor: 'lifecycle'!
markOnceFired

	self lock critical: [
		removed := true.
		block := nil ]! !

!WebJSListener methodsFor: 'lifecycle'!
markRemoved

	| dropped |
	WebJS checkOrigin.
	dropped := self lock critical: [
		| items |
		removed := true.
		block := nil.
		paused == true ifTrue: [
			paused := false.
			WebJS setListenerPaused: id paused: false ].
		queue
			ifNil: [ #() ]
			ifNotNil: [
				items := queue asArray.
				queue removeAll.
				pendingCount := ((pendingCount ifNil: [ 0 ]) - items size) max: 0.
				items ] ].
	dropped isEmpty ifFalse: [
		WebJS releasePendingCount: dropped size.
		dropped do: [ :item |
			item second release.
			(item size >= 3 and: [ (item at: 3) notNil ]) ifTrue: [ (item at: 3) release ] ] ]! !

!WebJSListener methodsFor: 'lifecycle'!
terminateWorker

	| w |
	WebJS checkOrigin.
	w := self lock critical: [
		| cur |
		cur := worker.
		worker := nil.
		cur ].
	(w notNil and: [ w ~~ Processor activeProcess ]) ifTrue: [ w terminate ]! !

!WebJSListener methodsFor: 'dispatching'!
enqueueBlock: aBlock event: anEvent

	^ self enqueueBlock: aBlock event: anEvent target: nil onEnqueued: [ ]! !

!WebJSListener methodsFor: 'dispatching'!
enqueueBlock: aBlock event: anEvent onEnqueued: aZeroArgBlock

	^ self enqueueBlock: aBlock event: anEvent target: nil onEnqueued: aZeroArgBlock! !

!WebJSListener methodsFor: 'dispatching'!
enqueueBlock: aBlock event: anEvent target: aTarget onEnqueued: aZeroArgBlock

	| proc limit |
	limit := WebJS maxPendingPerListener.
	proc := self lock critical: [
		(queue ifNil: [ queue := OrderedCollection new ]) addLast: { aBlock. anEvent. aTarget }.
		aZeroArgBlock value.
		pendingCount := (pendingCount ifNil: [ 0 ]) + 1.
		(paused ~= true and: [ pendingCount >= limit ]) ifTrue: [
			paused := true.
			WebJS setListenerPaused: id paused: true ].
		(worker isNil or: [ worker isTerminated ]) ifTrue: [
			worker := [ WebJS runListenerLoop: self ] newProcess.
			worker
				priority: Processor userSchedulingPriority;
				name: 'WebJS event ' , eventType.
			worker ] ifFalse: [ nil ] ].
	proc ifNotNil: [ proc resume ]! !

!WebJSListener methodsFor: 'dispatching'!
finishOne

	| lowWater |
	lowWater := (WebJS maxPendingPerListener // 2) max: 0.
	self lock critical: [
		pendingCount := ((pendingCount ifNil: [ 0 ]) - 1) max: 0.
		(paused == true and: [ pendingCount <= lowWater ]) ifTrue: [
			paused := false.
			WebJS setListenerPaused: id paused: false ] ]! !

!WebJSListener methodsFor: 'dispatching'!
workerExited: aProcess

	| proc |
	proc := self lock critical: [
		(worker == aProcess or: [ worker notNil and: [ worker isTerminated ] ]) ifTrue: [
			worker := nil.
			(removed ~= true and: [ queue notNil and: [ queue isEmpty not ] ]) ifTrue: [
				worker := [ WebJS runListenerLoop: self ] newProcess.
				worker
					priority: Processor userSchedulingPriority;
					name: 'WebJS event ' , eventType.
				worker ] ifFalse: [ nil ] ] ifFalse: [ nil ] ].
	proc ifNotNil: [ proc resume ]! !

!WebJSListener methodsFor: 'dispatching'!
dequeueOrClearWorker

	^ self lock critical: [
		(queue isNil or: [ queue isEmpty ])
			ifTrue: [
				worker := nil.
				nil ]
			ifFalse: [ queue removeFirst ] ]! !

!WebJSListener methodsFor: 'lifecycle'!
remove

	removed == true ifTrue: [ ^ false ].
	^ WebJS unregisterListener: self! !

!WebJSListener methodsFor: 'lifecycle'!
dispose

	^ self remove! !

!WebJSListenerScope methodsFor: 'initialization'!
initialize

	super initialize.
	listeners := OrderedCollection new! !

!WebJSListenerScope methodsFor: 'accessing'!
size

	^ listeners
		ifNil: [ 0 ]
		ifNotNil: [ :c | c count: [ :each | each notNil and: [ each isRemoved not ] ] ]! !

!WebJSListenerScope methodsFor: 'registration'!
add: aListener

	| n |
	listeners
		ifNil: [ listeners := OrderedCollection new ]
		ifNotNil: [ :c |
			n := c size.
			(n > 0 and: [ n <= 16 or: [ (n bitAnd: n - 1) = 0 ] ]) ifTrue: [
				listeners := c select: [ :each | each notNil and: [ each isRemoved not ] ] ] ].
	(aListener notNil and: [ aListener isRemoved not ]) ifTrue: [
		listeners add: aListener ].
	^ aListener! !

!WebJSListenerScope methodsFor: 'registration'!
on: aJSObject event: anEventType do: aBlock

	^ self add: (aJSObject on: anEventType do: aBlock)! !

!WebJSListenerScope methodsFor: 'registration'!
on: aJSObject event: anEventType do: aBlock options: aDictionaryOrNil

	^ self add: (aJSObject on: anEventType do: aBlock options: aDictionaryOrNil)! !

!WebJSListenerScope methodsFor: 'lifecycle'!
removeAll
	"Remove all listeners tracked by this scope and clear it.  Answers the count removed."

	| items count |
	items := listeners ifNil: [ ^ 0 ].
	listeners := OrderedCollection new.
	count := 0.
	items do: [ :l |
		(l notNil and: [ l remove ]) ifTrue: [ count := count + 1 ] ].
	^ count! !

!WebJSListenerScope methodsFor: 'lifecycle'!
release

	^ self removeAll! !

!WebJSListenerScope methodsFor: 'lifecycle'!
dispose

	^ self removeAll! !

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
	aBoolean ifTrue: [ self registerFinalizer ]! !

!JSObject methodsFor: 'private'!
registerFinalizer
	"Queue finalizer registration on WebJS's dedicated FinalizerRegistrar process so
	 caller/dispatcher processes never hold FinalizationRegistry default's lock when
	 terminated or suspended."

	(handle notNil and: [ handle > 0 and: [ finalizer isNil ] ]) ifFalse: [ ^ self ].
	[ ] ensure: [
		(handle notNil and: [ handle > 0 and: [ finalizer isNil ] ]) ifTrue: [
			Processor activeProcess isTerminating
				ifTrue: [ self release ]
				ifFalse: [ WebJS enqueueFinalizerObject: self ] ] ]! !

!JSObject methodsFor: 'private'!
registerFinalizerUnchecked
	"Must only be called from inside an active ensure: unwind block (typically in FinalizerRegistrar)."

	| h e f |
	h := handle.
	e := epoch.
	(h notNil and: [ h > 0 and: [ finalizer isNil ] ]) ifTrue: [
		f := WebJSFinalizer new handle: h epoch: e.
		finalizer := f.
		(handle notNil and: [ handle > 0 ])
			ifTrue: [ FinalizationRegistry default add: self finalizer: f ]
			ifFalse: [
				finalizer := nil.
				f cancel ] ]! !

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
	WebJS checkOrigin.
	h := handle.
	e := epoch.
	f := finalizer.
	(h isNil or: [ h <= 0 ]) ifTrue: [ ^ false ].
	handle := -1.
	finalizer := nil.
	f ifNotNil: [ f cancel ].
	^ WebJS primitiveRelease: h epoch: e! !

!JSObject methodsFor: 'private'!
cancelFinalizer
	"Detach finalizer without calling the host release primitive (used when primitiveDropReply: already freed the handle)."

	| f |
	f := finalizer.
	handle := -1.
	finalizer := nil.
	f ifNotNil: [ f cancel ]! !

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
jsCall
	"Invoke this JS function with no arguments and undefined receiver."

	^ self applyThis: WebJS undefined withArguments: #()! !

!JSObject methodsFor: 'calling'!
jsCallWith: anArg
	"Invoke this JS function with one argument and undefined receiver."

	^ self applyThis: WebJS undefined withArguments: { anArg }! !

!JSObject methodsFor: 'calling'!
jsCallWith: arg1 with: arg2
	"Invoke this JS function with two arguments and undefined receiver."

	^ self applyThis: WebJS undefined withArguments: { arg1. arg2 }! !

!JSObject methodsFor: 'calling'!
jsCallWithArguments: anArray
	"Invoke this JS function with anArray of arguments and undefined receiver."

	^ self applyThis: WebJS undefined withArguments: anArray! !

!JSObject methodsFor: 'calling'!
value
	"If this JSObject is a function, invoke it with no arguments; otherwise invoke its 'value' property if it is a function, else get its 'value' property (e.g. input value)."

	^ WebJS invokeOp: 20 targetObject: self with: [ :s | s nextPut: 0 ]! !

!JSObject methodsFor: 'calling'!
value: anArg
	"If this JSObject is a function, invoke it with anArg; otherwise call/set its 'value' property (e.g. input value: 'x')."

	^ WebJS invokeOp: 20 targetObject: self with: [ :s |
		s nextPut: 1.
		WebJS writeValue: anArg on: s depth: 0 ]! !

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
	"Unary selector -> if the JS property is a function, call it with no arguments
	   (el remove, el click, el focus, arr pop, date getTime); otherwise property get
	   (document body, el textContent).  Use at: to fetch a function or constructor
	   reference without calling it (e.g. (JSObject global at: 'Date') new).
	 Single-keyword selector -> call method if JS property is a function, else property set
	   (document getElementById: 'x' calls; el textContent: 'hi' sets).
	 Multi-keyword selector -> method call named by the first keyword
	   (el setAttribute: 'id' with: 'btn' calls el.setAttribute('id', 'btn'))."

	| selector args count name colon |
	selector := aMessage selector asString.
	args := aMessage arguments.
	count := args size.
	count = 0 ifTrue: [
		^ WebJS invokeOp: 23 targetObject: self with: [ :s |
			WebJS writeString: selector on: s ] ].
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

!JSObject methodsFor: 'events'!
removeAllListeners
	"Remove all DOM event listeners registered directly on this target.  Answers the count removed."

	^ WebJS removeListenersOn: self! !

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
	self checkOrigin.
	self retireBootWaiter.
	self retire.
	Epoch := nil.
	OpenSession := nil.
	VMOriginSynced := false.
	ChannelClass := nil.
	Listeners ifNotNil: [ :dict |
		dict valuesDo: [ :l |
			l markRemoved.
			l terminateWorker ] ].
	Listeners := nil.
	NextListenerId := 0.
	PendingEventCount := 0.
	Backpressured := false.
	FinalizerFlushSignalled := false.
	FinalizerPending := 0.
	SyncFullGCLastAt := nil.
	SyncFullGCBackoffMs := 250.
	SyncFullGCBackedOff := false.
	MaxPendingEvents ifNil: [ MaxPendingEvents := 1024 ].
	MaxPendingPerListener ifNil: [ MaxPendingPerListener := 32 ].
	self registerStartUp.
	self primIsAvailable ifFalse: [
		self retireFinalizerRegistrar.
		^ false ].
	Listeners := Dictionary new.
	PendingLock ifNil: [ PendingLock := Semaphore forMutualExclusion ].
	old := EventSemaphore.
	EventSemaphore := nil.
	semaphore := Semaphore new.
	index := Smalltalk registerExternalObject: semaphore.
	epoch := self primitiveOpen: index.
	(epoch isInteger and: [ epoch > 0 ]) ifFalse: [
		Smalltalk unregisterExternalObject: semaphore.
		old ifNotNil: [
			self primitiveOpen: 0.
			Smalltalk unregisterExternalObject: old ].
		^ false ].
	old ifNotNil: [ Smalltalk unregisterExternalObject: old ].
	EventSemaphore := semaphore.
	Epoch := epoch.
	OpenSession := Smalltalk session.
	self ensureFinalizerRegistrar.
	self spawnDispatcherOn: semaphore.
	^ true! !

!WebJS class methodsFor: 'running'!
boot

	self checkOrigin.
	self shouldDeferBoot ifTrue: [
		self deferBootAfter: Processor activeProcess.
		^ true ].
	^ self bootNow! !

!WebJS class methodsFor: 'running'!
bootNow

	self checkOrigin.
	(OpenSession == Smalltalk session and: [ EventSemaphore notNil and: [ Epoch notNil ] ])
		ifTrue: [
			self ensureFinalizerRegistrar.
			self spawnDispatcherOn: EventSemaphore.
			^ true ].
	^ self start! !

!WebJS class methodsFor: 'running'!
isCommandLineBootProcess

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

!WebJS class methodsFor: 'running'!
shouldDeferBoot
	"Defer opening until the command-line boot process finishes evaluating its st files, once
	 per session, when PHARO_WEB_JS_BOOT_WAIT is set."

	BootDeferredSession == Smalltalk session ifTrue: [ ^ false ].
	([ OSEnvironment current at: 'PHARO_WEB_JS_BOOT_WAIT' ifAbsent: [ nil ] ]
		on: Error
		do: [ :e | e return: nil ]) ifNil: [ ^ false ].
	^ self isCommandLineBootProcess! !

!WebJS class methodsFor: 'running'!
retireBootWaiter

	| old |
	old := BootWaiter.
	BootWaiter := nil.
	(old notNil and: [ old ~~ Processor activeProcess ]) ifTrue: [ old terminate ]! !

!WebJS class methodsFor: 'running'!
deferBootAfter: bootProcess
	"Wait for bootProcess to terminate (all boot st files finished) before opening the bridge."

	| session old |
	session := Smalltalk session.
	BootDeferredSession := session.
	BootPendingSession := session.
	BootLock := Semaphore forMutualExclusion.
	old := BootWaiter.
	BootWaiter := [
		| me |
		me := Processor activeProcess.
		[
			[ BootWaiter == me and: [ session == Smalltalk session and: [ bootProcess isTerminated not ] ] ]
				whileTrue: [ (Delay forMilliseconds: 2) wait ].
			(BootWaiter == me and: [ session == Smalltalk session ]) ifTrue: [
				self finishDeferredBoot ] ]
			ensure: [ BootWaiter == me ifTrue: [ BootWaiter := nil ] ] ] newProcess.
	BootWaiter
		priority: Processor userSchedulingPriority;
		name: 'WebJS boot'.
	(old notNil and: [ old ~~ Processor activeProcess ]) ifTrue: [ old terminate ].
	BootWaiter resume! !

!WebJS class methodsFor: 'running'!
finishDeferredBoot
	"Complete a deferred boot synchronously and atomically so WebChannel can guarantee
	 WebJS is open before the command channel reports open.  No-op unless WebJS deferred
	 its boot in the current session."

	| lock |
	BootPendingSession == Smalltalk session ifFalse: [ ^ false ].
	lock := BootLock ifNil: [ ^ false ].
	^ lock critical: [
		BootPendingSession == Smalltalk session
			ifTrue: [
				| old |
				old := BootWaiter.
				BootWaiter := nil.
				(old notNil and: [ old ~~ Processor activeProcess ]) ifTrue: [ old terminate ].
				[ [ self bootNow ] on: Error do: [ :error | self reportError: error ] ]
					ensure: [ BootPendingSession := nil ].
				true ]
			ifFalse: [ false ] ]! !

!WebJS class methodsFor: 'running'!
stop

	self checkOrigin.
	self close! !

!WebJS class methodsFor: 'running'!
close

	self checkOrigin.
	self retireBootWaiter.
	BootPendingSession := nil.
	BootLock := nil.
	self retire.
	Epoch := nil.
	OpenSession := nil.
	Listeners ifNotNil: [ :dict |
		dict valuesDo: [ :l |
			l markRemoved.
			l terminateWorker ] ].
	Listeners := Dictionary new.
	PendingEventCount := 0.
	Backpressured := false.
	SyncFullGCLastAt := nil.
	SyncFullGCBackoffMs := 250.
	SyncFullGCBackedOff := false.
	EventSemaphore ifNotNil: [ :old |
		EventSemaphore := nil.
		self primitiveOpen: 0.
		Smalltalk unregisterExternalObject: old ].
	self retireFinalizerRegistrar! !

!WebJS class methodsFor: 'running'!
retireFinalizerRegistrar

	| reg flusher |
	reg := FinalizerRegistrar.
	FinalizerRegistrar := nil.
	flusher := FinalizerFlusher.
	FinalizerFlusher := nil.
	FinalizerFlushSignalled := false.
	(flusher notNil and: [ flusher ~~ Processor activeProcess ]) ifTrue: [
		flusher terminate ].
	(reg notNil and: [ reg ~~ Processor activeProcess ]) ifTrue: [
		reg terminate ].
	self drainFinalizerQueue.
	FinalizerPending := 0! !

!WebJS class methodsFor: 'running'!
retire

	| dispatcher |
	self checkOrigin.
	dispatcher := Dispatcher.
	Dispatcher := nil.
	(dispatcher notNil and: [ dispatcher ~~ Processor activeProcess ]) ifTrue: [
		dispatcher terminate ]! !

!WebJS class methodsFor: 'running'!
spawnDispatcherOn: aSemaphore

	| old |
	self checkOrigin.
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
	^ aProcess == Dispatcher
		or: [ aProcess == FinalizerRegistrar
		or: [ aProcess == FinalizerFlusher
		or: [ aProcess == BootWaiter ] ] ]! !

!WebJS class methodsFor: 'running'!
ensureFinalizerRegistrar

	FinalizerQueue ifNil: [ FinalizerQueue := WaitfreeQueue new ].
	FinalizerSemaphore ifNil: [ FinalizerSemaphore := Semaphore new ].
	FinalizerFlushSemaphore ifNil: [ FinalizerFlushSemaphore := Semaphore new ].
	FinalizerPending ifNil: [ FinalizerPending := 0 ].
	(FinalizerRegistrar isNil or: [ FinalizerRegistrar isTerminated ]) ifTrue: [
		FinalizerRegistrar := [ self runFinalizerRegistrar ] newProcess.
		FinalizerRegistrar
			priority: Processor userInterruptPriority - 1;
			name: 'WebJS finalizer registrar'.
		FinalizerRegistrar resume ].
	(FinalizerFlusher isNil or: [ FinalizerFlusher isTerminated ]) ifTrue: [
		FinalizerFlushSignalled := false.
		FinalizerFlusher := [ self runFinalizerFlusher ] newProcess.
		FinalizerFlusher
			priority: Processor userSchedulingPriority;
			name: 'WebJS finalizer flusher'.
		FinalizerFlusher resume ]! !

!WebJS class methodsFor: 'running'!
isFinalizerRegistrarActive

	| reg state |
	(FinalizerQueue notNil and: [ FinalizerSemaphore notNil ]) ifFalse: [ ^ false ].
	reg := FinalizerRegistrar.
	(reg isNil or: [ (state := reg state) == #terminated ]) ifTrue: [
		(OpenSession == Smalltalk session and: [ EventSemaphore notNil ]) ifFalse: [ ^ false ].
		self ensureFinalizerRegistrar.
		reg := FinalizerRegistrar.
		reg ifNil: [ ^ false ].
		state := reg state ].
	^ state ~~ #terminated and: [ state ~~ #suspended ]! !

!WebJS class methodsFor: 'running'!
isFinalizerFlusherActive

	| flusher state |
	FinalizerFlushSemaphore ifNil: [ ^ false ].
	flusher := FinalizerFlusher.
	(flusher isNil or: [ (state := flusher state) == #terminated ]) ifTrue: [
		(OpenSession == Smalltalk session and: [ EventSemaphore notNil ]) ifFalse: [ ^ false ].
		self ensureFinalizerRegistrar.
		flusher := FinalizerFlusher.
		flusher ifNil: [ ^ false ].
		state := flusher state ].
	^ state ~~ #terminated and: [ state ~~ #suspended ]! !

!WebJS class methodsFor: 'running'!
runFinalizerRegistrar

	| me |
	me := Processor activeProcess.
	[ [ FinalizerRegistrar == me ] whileTrue: [
		FinalizerSemaphore consumeAllSignals.
		FinalizerFlushSignalled := false.
		self drainFinalizerQueue.
		FinalizerRegistrar == me ifTrue: [ FinalizerSemaphore wait ] ] ]
		ensure: [
			FinalizerFlushSignalled := false.
			self drainFinalizerQueue.
			FinalizerRegistrar == me ifTrue: [
				FinalizerRegistrar := nil.
				(OpenSession == Smalltalk session and: [ EventSemaphore notNil ]) ifTrue: [
					self ensureFinalizerRegistrar ] ] ]! !

!WebJS class methodsFor: 'running'!
runFinalizerFlusher

	| me |
	me := Processor activeProcess.
	[ [ FinalizerFlusher == me ] whileTrue: [
		FinalizerFlushSemaphore consumeAllSignals.
		FinalizerFlushSignalled := false.
		(FinalizerQueue notNil and: [ FinalizerQueue isEmpty not ]) ifTrue: [
			self isFinalizerRegistrarActive
				ifTrue: [ FinalizerSemaphore signal ]
				ifFalse: [ self drainFinalizerQueue ] ].
		(FinalizerFlusher == me and: [ FinalizerFlushSignalled ~= true ]) ifTrue: [
			FinalizerFlushSemaphore wait ] ] ]
		ensure: [
			FinalizerFlushSignalled := false.
			FinalizerFlusher == me ifTrue: [
				FinalizerFlusher := nil.
				(OpenSession == Smalltalk session and: [ EventSemaphore notNil ]) ifTrue: [
					self ensureFinalizerRegistrar ] ] ]! !

!WebJS class methodsFor: 'running'!
drainFinalizerQueue

	FinalizerQueue ifNil: [ ^ self ].
	[
		| batch |
		FinalizerPending := 0.
		[ ] ensure: [
			batch := FinalizerQueue nextOrNil.
			batch ifNotNil: [
				[
					batch isArray
						ifTrue: [ batch do: [ :each | each registerFinalizerUnchecked ] ]
						ifFalse: [ batch registerFinalizerUnchecked ] ]
					on: Error
					do: [ :e | self reportError: e ] ] ].
		batch notNil ] whileTrue! !

!WebJS class methodsFor: 'running'!
enqueueFinalizerObject: aJSObject

	FinalizerFlushSignalled == true ifTrue: [
		FinalizerQueue nextPut: aJSObject.
		FinalizerPending := (FinalizerPending ifNil: [ 0 ]) + 1.
		(FinalizerPending >= 64 or: [ FinalizerFlusher isNil or: [ FinalizerFlusher isSuspended ] ]) ifTrue: [
			FinalizerFlushSignalled := false.
			self isFinalizerRegistrarActive
				ifTrue: [ FinalizerSemaphore signal ]
				ifFalse: [ self drainFinalizerQueue ] ].
		^ self ].
	self isFinalizerRegistrarActive
		ifTrue: [
			FinalizerQueue nextPut: aJSObject.
			FinalizerPending := (FinalizerPending ifNil: [ 0 ]) + 1.
			FinalizerPending >= 64
				ifTrue: [ FinalizerSemaphore signal ]
				ifFalse: [
					self isFinalizerFlusherActive
						ifTrue: [
							FinalizerFlushSignalled := true.
							FinalizerFlushSemaphore signal ]
						ifFalse: [ FinalizerSemaphore signal ] ] ]
		ifFalse: [ aJSObject registerFinalizerUnchecked ]! !

!WebJS class methodsFor: 'running'!
enqueueFinalizerBatch: aCollection

	| n arr |
	n := aCollection size.
	n = 0 ifTrue: [ ^ self ].
	n = 1 ifTrue: [ ^ self enqueueFinalizerObject: aCollection first ].
	arr := aCollection asArray.
	FinalizerFlushSignalled == true ifTrue: [
		FinalizerQueue nextPut: arr.
		FinalizerPending := (FinalizerPending ifNil: [ 0 ]) + n.
		(FinalizerPending >= 64 or: [ FinalizerFlusher isNil or: [ FinalizerFlusher isSuspended ] ]) ifTrue: [
			FinalizerFlushSignalled := false.
			self isFinalizerRegistrarActive
				ifTrue: [ FinalizerSemaphore signal ]
				ifFalse: [ self drainFinalizerQueue ] ].
		^ self ].
	self isFinalizerRegistrarActive
		ifTrue: [
			FinalizerQueue nextPut: arr.
			FinalizerPending := (FinalizerPending ifNil: [ 0 ]) + n.
			FinalizerPending >= 64
				ifTrue: [ FinalizerSemaphore signal ]
				ifFalse: [
					self isFinalizerFlusherActive
						ifTrue: [
							FinalizerFlushSignalled := true.
							FinalizerFlushSemaphore signal ]
						ifFalse: [ FinalizerSemaphore signal ] ] ]
		ifFalse: [ arr do: [ :each | each registerFinalizerUnchecked ] ]! !

!WebJS class methodsFor: 'system startup'!
registerStartUp

	(SessionManager default hasRegistered: self name) ifFalse: [
		SessionManager default registerUserClassNamed: self name ]! !

!WebJS class methodsFor: 'system startup'!
resetSessionState
	"Clear transient bridge state without allocating when no bridge session should start yet
	 (worker/CLI mode, or main-thread startup deferred to PHARO_WEB_JS_BOOT)."

	Epoch := nil.
	OpenSession := nil.
	self retireBootWaiter.
	BootPendingSession := nil.
	BootLock := nil.
	Dispatcher ifNotNil: [ self retire ].
	(FinalizerRegistrar notNil or: [ FinalizerFlusher notNil ]) ifTrue: [
		self retireFinalizerRegistrar ].
	EventSemaphore ifNotNil: [ :old |
		EventSemaphore := nil.
		Smalltalk unregisterExternalObject: old ].
	Listeners ifNotNil: [ :dict |
		dict isEmpty ifFalse: [
			dict valuesDo: [ :l |
				l markRemoved.
				l terminateWorker ] ].
		Listeners := nil ].
	PendingEventCount := 0.
	Backpressured := false.
	SyncFullGCLastAt := nil.
	SyncFullGCBackoffMs := 250.
	SyncFullGCBackedOff := false! !

!WebJS class methodsFor: 'system startup'!
startUp: isImageStarting

	isImageStarting ifFalse: [ ^ self ].
	self primIsAvailable ifFalse: [
		self resetSessionState.
		^ self ].
	self checkOrigin.
	([ OSEnvironment current at: 'PHARO_WEB_JS_BOOT' ifAbsent: [ nil ] ]
		on: Error
		do: [ :e | e return: nil ])
		ifNotNil: [
			self resetSessionState.
			^ self ].
	self start! !

!WebJS class methodsFor: 'system startup'!
shutDown: quitting! !

!WebJS class methodsFor: 'loading'!
load: aPath
	"Quiet stamp-check loader (matching WebChannel): returns true when the image already has
	 this version of web-js.st and only needs WebJS boot; false when it must be filed in.
	 If aPath cannot be read, report the error and still boot the version already in the image."

	| bytes |
	bytes := [ self bytesOfFile: aPath ]
		on: Error
		do: [ :error |
			self reportError: error.
			error return: nil ].
	bytes ifNotNil: [
		(self isStamped: bytes) ifFalse: [ ^ false ] ].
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
checkOrigin
	"Refuse access from active #vm-origin command channel calls.  Checks the C-owned
	 process table in WebJSPlugin.c first (unaffected by Smalltalk class-variable writes),
	 with WebChannel>>#isVMOriginCall as fallback.  Best-effort on the tracked call process
	 and its cancel terminator; not a confinement sandbox against forked/deferred blocks."

	| channel |
	self primitiveIsVMOrigin ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	channel := ChannelClass ifNil: [
		| c |
		c := Smalltalk at: #WebChannel ifAbsent: [ nil ].
		(c notNil and: [ c respondsTo: #isVMOriginCall ]) ifTrue: [ ChannelClass := c ].
		c ].
	(channel notNil and: [ channel isVMOriginCall ])
		ifTrue: [
			WebJSSecurityError
				signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
				name: 'WebJSSecurityError' ]! !

!WebJS class methodsFor: 'security'!
checkAccess
	"Enforce trust boundary and availability; answer the active epoch."

	self checkOrigin.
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
	"Answer a Dictionary with live JS bridge counters (handles, listeners, queuedEvents, allocated, released, epoch, droppedEvents)."

	| raw |
	raw := self invokeOp: 18 target: 0 with: [ :s | ].
	^ Dictionary new
		at: 'handles' put: (raw at: 1);
		at: 'listeners' put: (raw at: 2);
		at: 'queuedEvents' put: (raw at: 3);
		at: 'allocated' put: (raw at: 4);
		at: 'released' put: (raw at: 5);
		at: 'epoch' put: (raw at: 6);
		at: 'droppedEvents' put: (raw size >= 7 ifTrue: [ raw at: 7 ] ifFalse: [ 0 ]);
		yourself! !

!WebJS class methodsFor: 'diagnostics'!
handleCount

	^ (self invokeOp: 18 target: 0 with: [ :s | ]) at: 1! !

!WebJS class methodsFor: 'diagnostics'!
listenerCount

	^ (self invokeOp: 18 target: 0 with: [ :s | ]) at: 2! !

!WebJS class methodsFor: 'diagnostics'!
droppedEventCount

	| raw |
	raw := self invokeOp: 18 target: 0 with: [ :s | ].
	^ raw size >= 7 ifTrue: [ raw at: 7 ] ifFalse: [ 0 ]! !

!WebJS class methodsFor: 'events'!
newScope
	"Create a WebJSListenerScope that removes all listeners added to it when released."

	self checkOrigin.
	^ WebJSListenerScope new! !

!WebJS class methodsFor: 'events'!
pendingLock

	^ PendingLock ifNil: [ PendingLock := Semaphore forMutualExclusion ]! !

!WebJS class methodsFor: 'events'!
maxPendingEvents
	"Generous global safety cap on in-flight Smalltalk DOM events across all listeners."

	^ MaxPendingEvents ifNil: [ MaxPendingEvents := 1024 ]! !

!WebJS class methodsFor: 'events'!
maxPendingEvents: anInteger

	self checkOrigin.
	MaxPendingEvents := anInteger max: 1! !

!WebJS class methodsFor: 'events'!
maxPendingPerListener
	"Per-listener backpressure cap so one slow or blocked listener cannot starve other listeners."

	^ MaxPendingPerListener ifNil: [ MaxPendingPerListener := 32 ]! !

!WebJS class methodsFor: 'events'!
maxPendingPerListener: anInteger

	self checkOrigin.
	MaxPendingPerListener := anInteger max: 1! !

!WebJS class methodsFor: 'events'!
setListenerPaused: listenerId paused: aBoolean

	(OpenSession == Smalltalk session and: [ Epoch notNil and: [ self primIsAvailable ] ])
		ifTrue: [ self primitiveSetListenerPaused: listenerId paused: aBoolean ]! !

!WebJS class methodsFor: 'events'!
onCallbackError: aBlockOrNil
	"Optional hook [ :error :listener | ... ] called when a Smalltalk DOM event callback raises an Error."

	self checkOrigin.
	CallbackErrorHandler := aBlockOrNil! !

!WebJS class methodsFor: 'events'!
registerListenerOn: aJSObject type: anEventType block: aBlock options: aDictionaryOrNil

	| epoch targetHandle id flags capture prevent stop once wantsTarget listener |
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
	wantsTarget := [ aBlock numArgs >= 2 ] on: Error do: [ :e | e return: true ].
	flags := (capture ifTrue: [ 1 ] ifFalse: [ 0 ])
		+ (prevent ifTrue: [ 2 ] ifFalse: [ 0 ])
		+ (stop ifTrue: [ 4 ] ifFalse: [ 0 ])
		+ (once ifTrue: [ 8 ] ifFalse: [ 0 ])
		+ (wantsTarget ifTrue: [ 0 ] ifFalse: [ 16 ]).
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
	self checkOrigin.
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
removeListenersOn: aJSObject
	"Remove all DOM event listeners registered directly on aJSObject.  Answers the count removed."

	^ self removeListenersOn: aJSObject includeDescendants: false! !

!WebJS class methodsFor: 'events'!
removeListenersIn: aContainerJSObject
	"Remove all DOM event listeners registered on aContainerJSObject or any of its DOM descendants.
	 Useful before clearing or replacing a DOM subtree.  Answers the count removed."

	^ self removeListenersOn: aContainerJSObject includeDescendants: true! !

!WebJS class methodsFor: 'events'!
removeListenersOn: aJSObject includeDescendants: aBoolean

	| ids |
	ids := self invokeOp: 19 targetObject: aJSObject with: [ :s |
		s nextPut: (aBoolean ifTrue: [ 1 ] ifFalse: [ 0 ]) ].
	Listeners ifNotNil: [ :dict |
		ids do: [ :id |
			(dict removeKey: id ifAbsent: [ nil ]) ifNotNil: [ :l | l markRemoved ] ] ].
	^ ids size! !

!WebJS class methodsFor: 'events'!
incrementPendingCount

	self pendingLock critical: [
		PendingEventCount := (PendingEventCount ifNil: [ 0 ]) + 1 ]! !

!WebJS class methodsFor: 'events'!
releasePendingCount: aCount

	| needWake |
	aCount <= 0 ifTrue: [ ^ self ].
	needWake := self pendingLock critical: [
		PendingEventCount := ((PendingEventCount ifNil: [ 0 ]) - aCount) max: 0.
		(Backpressured == true and: [ PendingEventCount < self maxPendingEvents ])
			ifTrue: [ Backpressured := false. true ]
			ifFalse: [ false ] ].
	needWake ifTrue: [ EventSemaphore ifNotNil: [ :sem | sem signal ] ]! !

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

	| buf controlOnly len |
	buf := ByteArray new: 20.
	[ Dispatcher == me ] whileTrue: [
		controlOnly := (PendingEventCount ifNil: [ 0 ]) >= self maxPendingEvents.
		controlOnly ifTrue: [
			controlOnly := self pendingLock critical: [
				(PendingEventCount ifNil: [ 0 ]) >= self maxPendingEvents
					ifTrue: [ Backpressured := true. true ]
					ifFalse: [ false ] ] ].
		len := self primitiveNextEvent: buf controlOnly: controlOnly.
		len ifNil: [ ^ self ].
		[ self deliverEventBuffer: buf size: len ]
			on: Error
			do: [ :error | self reportError: error ] ]! !

!WebJS class methodsFor: 'events'!
deliverEventBuffer: aByteArray size: aSize

	| listenerId eventHandle recEpoch flags targetHandle listener block event target |
	aSize < 13 ifTrue: [ ^ self ].
	listenerId := self readUint32From: aByteArray at: 1.
	eventHandle := self readUint32From: aByteArray at: 5.
	recEpoch := self readUint32From: aByteArray at: 9.
	flags := aByteArray at: 13.
	targetHandle := aSize >= 17 ifTrue: [ self readUint32From: aByteArray at: 14 ] ifFalse: [ 0 ].
	(flags bitAnd: 2) ~= 0 ifTrue: [
		(Epoch notNil and: [ recEpoch = Epoch ]) ifTrue: [
			Listeners ifNotNil: [ :dict |
				(dict removeKey: listenerId ifAbsent: [ nil ]) ifNotNil: [ :l | l markRemoved ] ] ].
		^ self ].
	(flags bitAnd: 12) ~= 0 ifTrue: [
		(Epoch notNil and: [ recEpoch = Epoch ]) ifTrue: [
			(flags bitAnd: 8) ~= 0
				ifTrue: [
					self shouldRunSyncFullGC
						ifTrue: [ self runThrottledSyncFullGC ]
						ifFalse: [
							self drainFinalizerQueue.
							Smalltalk garbageCollectMost ] ]
				ifFalse: [
					self drainFinalizerQueue.
					Smalltalk garbageCollectMost ].
			Processor yield ].
		^ self ].
	(Epoch notNil and: [ recEpoch = Epoch ]) ifFalse: [
		self primitiveRelease: eventHandle epoch: recEpoch.
		targetHandle > 0 ifTrue: [ self primitiveRelease: targetHandle epoch: recEpoch ].
		^ self ].
	listener := Listeners ifNil: [ nil ] ifNotNil: [ :dict | dict at: listenerId ifAbsent: [ nil ] ].
	(listener isNil or: [ listener isRemoved ]) ifTrue: [
		self primitiveRelease: eventHandle epoch: recEpoch.
		targetHandle > 0 ifTrue: [ self primitiveRelease: targetHandle epoch: recEpoch ].
		^ self ].
	block := listener block.
	(flags bitAnd: 1) ~= 0 ifTrue: [
		Listeners removeKey: listenerId ifAbsent: [ nil ].
		listener markOnceFired ].
	block ifNil: [
		self primitiveRelease: eventHandle epoch: recEpoch.
		targetHandle > 0 ifTrue: [ self primitiveRelease: targetHandle epoch: recEpoch ].
		^ self ].
	[
		| counted enqueued |
		counted := false.
		enqueued := false.
		[
			event := JSObject basicNew initializeHandle: eventHandle epoch: recEpoch register: false.
			target := targetHandle > 0
				ifTrue: [ JSObject basicNew initializeHandle: targetHandle epoch: recEpoch register: false ]
				ifFalse: [ nil ].
			[ ] ensure: [
				Processor activeProcess isTerminating
					ifTrue: [
						event release.
						target ifNotNil: [ target release ] ]
					ifFalse: [
						target
							ifNil: [ self enqueueFinalizerObject: event ]
							ifNotNil: [ self enqueueFinalizerBatch: { event. target } ] ] ].
			self incrementPendingCount.
			counted := true.
			listener enqueueBlock: block event: event target: target onEnqueued: [ enqueued := true ] ]
			ifCurtailed: [
				enqueued ifFalse: [
					counted ifTrue: [ self releasePendingCount: 1 ].
					event
						ifNil: [ self primitiveRelease: eventHandle epoch: recEpoch ]
						ifNotNil: [ event release ].
					target
						ifNil: [ targetHandle > 0 ifTrue: [ self primitiveRelease: targetHandle epoch: recEpoch ] ]
						ifNotNil: [ target release ] ] ] ] value! !

!WebJS class methodsFor: 'events'!
runListenerLoop: aListener

	| me item |
	me := Processor activeProcess.
	[
		[ (item := aListener dequeueOrClearWorker) notNil ] whileTrue: [
			[ self
				runCallback: item first
				with: item second
				target: (item size >= 3 ifTrue: [ item at: 3 ] ifFalse: [ nil ])
				listener: aListener ]
				ensure: [
					aListener finishOne.
					self releasePendingCount: 1 ] ] ]
		ensure: [ aListener workerExited: me ]! !

!WebJS class methodsFor: 'events'!
runCallback: aBlock with: anEvent listener: aListener

	^ self runCallback: aBlock with: anEvent target: nil listener: aListener! !

!WebJS class methodsFor: 'events'!
runCallback: aBlock with: anEvent target: aTarget listener: aListener

	[ aBlock cull: anEvent cull: aTarget ]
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

	| epoch targetHandle stream |
	epoch := self checkAccess.
	targetHandle := aJSObject activeHandleForEpoch: epoch.
	stream := WriteStream on: (ByteArray new: 64).
	stream nextPut: opCode.
	self writeUint32: epoch on: stream.
	self writeUint32: targetHandle on: stream.
	bodyBlock value: stream.
	^ self invokeRequestChecked: stream contents! !

!WebJS class methodsFor: 'protocol'!
invokeOp: opCode target: targetHandle with: bodyBlock

	| epoch stream |
	epoch := self checkAccess.
	stream := WriteStream on: (ByteArray new: 64).
	stream nextPut: opCode.
	self writeUint32: epoch on: stream.
	self writeUint32: targetHandle on: stream.
	bodyBlock value: stream.
	^ self invokeRequestChecked: stream contents! !

!WebJS class methodsFor: 'protocol'!
invokeRequest: aByteArray

	self checkOrigin.
	^ self invokeRequestChecked: aByteArray! !

!WebJS class methodsFor: 'protocol'!
shouldRunSyncFullGC
	"Throttle ineffective full GCs to wait ((gcMs * 10) max: 250) min: 1000 ms whenever
	 the previous full GC freed fewer than minDrop handles (<= ~10% of wall time while
	 a full GC takes <= 100 ms; capped at 1 s so recovery happens within ~1 s even if
	 a full GC is slower, e.g. ~50% for a 1 s GC)."

	| now elapsed backoff |
	SyncFullGCBackedOff == true ifFalse: [ ^ true ].
	SyncFullGCLastAt ifNil: [ ^ true ].
	backoff := SyncFullGCBackoffMs ifNil: [ 250 ].
	now := Time millisecondClockValue.
	elapsed := now >= SyncFullGCLastAt
		ifTrue: [ now - SyncFullGCLastAt ]
		ifFalse: [ backoff ].
	^ elapsed >= backoff! !

!WebJS class methodsFor: 'protocol'!
isHandleOverflowResult: aTuple

	^ aTuple first == #error
		and: [ (aTuple at: 2) = 2
		and: [ (aTuple at: 3) = 'WebJSHandleOverflow' ] ]! !

!WebJS class methodsFor: 'protocol'!
overflowTokenFrom: aTuple

	| msg idx |
	msg := aTuple at: 4.
	idx := msg indexOf: $:.
	idx > 1 ifFalse: [ ^ nil ].
	^ [ (msg copyFrom: 1 to: idx - 1) asInteger ] on: Error do: [ :e | e return: nil ]! !

!WebJS class methodsFor: 'protocol'!
finishOverflowToken: aToken final: aBoolean

	| epoch stream |
	epoch := self currentEpoch.
	epoch ifNil: [ ^ { #error. 2. 'WebJSHandleError'. 'JS bridge closed during overflow retry' } ].
	stream := WriteStream on: (ByteArray new: 16).
	stream nextPut: 21.
	self writeUint32: epoch on: stream.
	self writeUint32: 0 on: stream.
	self writeUint32: aToken on: stream.
	stream nextPut: (aBoolean ifTrue: [ 1 ] ifFalse: [ 0 ]).
	^ self invokeRequestOnce: stream contents! !

!WebJS class methodsFor: 'protocol'!
dropOverflowToken: aToken

	| epoch stream |
	aToken ifNil: [ ^ self ].
	epoch := self currentEpoch.
	epoch ifNil: [ ^ self ].
	[
		stream := WriteStream on: (ByteArray new: 16).
		stream nextPut: 22.
		self writeUint32: epoch on: stream.
		self writeUint32: 0 on: stream.
		self writeUint32: aToken on: stream.
		self invokeRequestOnce: stream contents ]
		on: Error
		do: [ :e | e return: nil ]! !

!WebJS class methodsFor: 'protocol'!
runThrottledSyncFullGC
	"Run a synchronous full GC and wait ((gcMs * 10) max: 250) min: 1000 ms before the
	 next ineffective full GC whenever fewer than minDrop handles were freed: <= ~10% of
	 wall time while a full GC takes <= 100 ms, capped at 1 s so recovery still happens
	 within about 1 s once handles become garbage (e.g. ~50% for a 1 s GC).
	 Answers the number of handles freed."

	| beforeHandles afterHandles freed minDrop t0 t1 gcMs |
	beforeHandles := self handleCount.
	t0 := Time millisecondClockValue.
	self drainFinalizerQueue.
	Smalltalk garbageCollect.
	Processor activeProcess priority >= Processor userInterruptPriority ifTrue: [
		Processor yield ].
	t1 := Time millisecondClockValue.
	gcMs := t1 >= t0
		ifTrue: [ t1 - t0 ]
		ifFalse: [ 50 ].
	afterHandles := self handleCount.
	freed := beforeHandles - afterHandles.
	minDrop := ((beforeHandles // 20) max: 4) min: ((beforeHandles // 2) max: 1).
	freed < minDrop
		ifTrue: [
			SyncFullGCLastAt := t1.
			SyncFullGCBackoffMs := ((gcMs * 10) max: 250) min: 1000.
			SyncFullGCBackedOff := true ]
		ifFalse: [
			SyncFullGCBackedOff := false.
			SyncFullGCBackoffMs := 250.
			SyncFullGCLastAt := nil ].
	^ freed! !

!WebJS class methodsFor: 'protocol'!
invokeRequestChecked: aByteArray
	"Execute a binary TLV request lock-free using host-side token-keyed pending replies.
	 If a reply needs a handle slot when maxHandles is full (WebJSHandleOverflow), the
	 host rolled back partial handles and stashed the post-execution JS return value so
	 we drain finalizer registrations, run a cheap scavenge (falling back to a throttled
	 full GC), and finish encoding via OP_FINISH_OVERFLOW without re-executing JS."

	| result |
	result := self invokeRequestOnce: aByteArray.
	(self isHandleOverflowResult: result) ifTrue: [
		| ovTok finished |
		ovTok := self overflowTokenFrom: result.
		ovTok ifNotNil: [
			finished := false.
			[
				| allowFull |
				self drainFinalizerQueue.
				Smalltalk garbageCollectMost.
				Processor activeProcess priority >= Processor userInterruptPriority ifTrue: [
					Processor yield ].
				allowFull := self shouldRunSyncFullGC.
				result := self finishOverflowToken: ovTok final: allowFull not.
				(self isHandleOverflowResult: result)
					ifTrue: [
						self runThrottledSyncFullGC.
						result := self finishOverflowToken: ovTok final: true.
						finished := true ]
					ifFalse: [ finished := true ] ]
				ensure: [
					finished ifFalse: [ self dropOverflowToken: ovTok ] ] ] ].
	^ self handleDecodedReply: result! !

!WebJS class methodsFor: 'protocol'!
invokeRequestOnce: aByteArray
	"Single lock-free two-phase invocation.  Zero Spur allocations occur inside
	 primitiveInvoke:meta:, so OutOfMemory cannot re-execute JS side effects.
	 Minted JSObjects are registered with FinalizationRegistry default ONLY inside an
	 ensure: unwind block after claiming the token so Process>>#terminate cannot leave
	 a nil link in FinalizationRegistry>>#add:finalizer:."

	| meta size token hasHandles reply claimed minted result |
	meta := Array new: 2.
	claimed := false.
	[
		size := self primitiveInvoke: aByteArray meta: meta.
		token := meta at: 1.
		hasHandles := meta at: 2.
		reply := ByteArray new: size.
		self primitiveCopyReply: reply token: token.
		hasHandles
			ifTrue: [
				minted := OrderedCollection new.
				result := self decodeReplyBytesChecked: reply minted: minted register: false.
				result first == #protocolError ifFalse: [
					[ ] ensure: [
						Processor activeProcess isTerminating ifFalse: [
							(self primitiveClaimReply: token)
								ifTrue: [
									claimed := true.
									[
										Processor activeProcess isTerminating
											ifTrue: [ minted do: [ :each | each release ] ]
											ifFalse: [ self enqueueFinalizerBatch: minted ] ]
										ifCurtailed: [
											minted do: [ :each | each release ] ] ]
								ifFalse: [
									minted do: [ :each | each cancelFinalizer ].
									result := { #error. 2. 'WebJSHandleError'. 'Pending JS reply expired or evicted (too many pending JS replies)' } ] ] ] ] ]
			ifFalse: [
				claimed := true.
				result := self decodeReplyBytesChecked: reply minted: nil register: false ]
	] ensure: [
		claimed ifFalse: [
			(meta at: 1) ifNotNil: [ :tok |
				(self primitiveDropReply: tok) ifTrue: [
					minted ifNotNil: [ :m | m do: [ :each | each cancelFinalizer ] ] ] ] ] ].
	^ result! !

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

	self checkOrigin.
	^ self handleDecodedReply: (self decodeReplyBytesChecked: aByteArray minted: OrderedCollection new)! !

!WebJS class methodsFor: 'protocol'!
decodeReplyBytes: aByteArray minted: minted

	self checkOrigin.
	^ self decodeReplyBytesChecked: aByteArray minted: minted! !

!WebJS class methodsFor: 'protocol'!
decodeReplyBytesChecked: aByteArray minted: minted

	^ self decodeReplyBytesChecked: aByteArray minted: minted register: true! !

!WebJS class methodsFor: 'protocol'!
decodeReplyBytesChecked: aByteArray minted: minted register: aBoolean

	| status cursor val name message |
	(aByteArray isNil or: [ (aByteArray isKindOf: ByteArray) not or: [ aByteArray isEmpty ] ]) ifTrue: [
		^ { #protocolError. 'Empty reply from JavaScript bridge' } ].
	^ [
		status := aByteArray at: 1.
		cursor := { 2 }.
		status = 0
			ifTrue: [
				val := self readValueFrom: aByteArray cursor: cursor minted: minted depth: 0 register: aBoolean.
				(cursor at: 1) = (aByteArray size + 1)
					ifFalse: [ { #protocolError. 'Trailing bytes in JavaScript bridge reply' } ]
					ifTrue: [ { #ok. val } ] ]
			ifFalse: [
				(status = 1 or: [ status = 2 ])
					ifFalse: [ { #protocolError. 'Unknown reply status from JavaScript bridge: ' , status printString } ]
					ifTrue: [
						name := self readValueFrom: aByteArray cursor: cursor minted: minted depth: 0 register: aBoolean.
						message := self readValueFrom: aByteArray cursor: cursor minted: minted depth: 0 register: aBoolean.
						(cursor at: 1) = (aByteArray size + 1)
							ifFalse: [ { #protocolError. 'Trailing bytes in JavaScript bridge error reply' } ]
							ifTrue: [ { #error. status. name asString. message asString } ] ] ] ]
		on: Error
		do: [ :e |
			(e isKindOf: OutOfMemory)
				ifTrue: [ e pass ]
				ifFalse: [
					(e isKindOf: WebJSProtocolError)
						ifTrue: [ e return: { #protocolError. e messageText } ]
						ifFalse: [ e return: { #protocolError. 'Malformed JavaScript bridge reply: ' , e description asString } ] ] ]! !

!WebJS class methodsFor: 'protocol'!
handleDecodedReply: aTuple

	| kind status name message |
	kind := aTuple first.
	kind == #ok ifTrue: [ ^ aTuple second ].
	kind == #protocolError ifTrue: [
		WebJSProtocolError signal: aTuple second name: 'WebJSProtocolError' ].
	status := aTuple second.
	name := aTuple third.
	message := aTuple fourth.
	status = 2 ifTrue: [
		(name = 'WebJSHandleError' or: [ name = 'WebJSHandleOverflow' ]) ifTrue: [
			| msg |
			msg := name = 'WebJSHandleOverflow'
				ifTrue: [
					| idx |
					idx := message indexOf: $:.
					idx > 0 ifTrue: [ message copyFrom: idx + 1 to: message size ] ifFalse: [ message ] ]
				ifFalse: [ message ].
			WebJSHandleError signal: msg name: 'WebJSHandleError' ].
		name = 'WebJSUnavailableError' ifTrue: [ WebJSUnavailableError signal: message name: name ].
		name = 'WebJSSecurityError' ifTrue: [ WebJSSecurityError signal: message name: name ].
		name = 'WebJSProtocolError' ifTrue: [ WebJSProtocolError signal: message name: name ] ].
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

	^ self readValueFrom: bytes cursor: cursor minted: nil depth: 0 register: true! !

!WebJS class methodsFor: 'protocol'!
readValueFrom: bytes cursor: cursor minted: minted depth: depth

	^ self readValueFrom: bytes cursor: cursor minted: minted depth: depth register: true! !

!WebJS class methodsFor: 'protocol'!
readValueFrom: bytes cursor: cursor minted: minted depth: depth register: registerFinalizer

	| size pos tag len out h e obj |
	depth > 64 ifTrue: [
		WebJSProtocolError signal: 'Reply nesting too deep from JavaScript bridge' name: 'WebJSProtocolError' ].
	size := bytes size.
	pos := cursor at: 1.
	pos > size ifTrue: [
		WebJSProtocolError signal: 'Truncated reply from JavaScript bridge' name: 'WebJSProtocolError' ].
	tag := bytes at: pos.
	pos := pos + 1.
	tag = 0 ifTrue: [ cursor at: 1 put: pos. ^ nil ].
	tag = 1 ifTrue: [ cursor at: 1 put: pos. ^ nil ].
	tag = 2 ifTrue: [ cursor at: 1 put: pos. ^ false ].
	tag = 3 ifTrue: [ cursor at: 1 put: pos. ^ true ].
	tag = 4 ifTrue: [
		pos + 3 > size ifTrue: [
			WebJSProtocolError signal: 'Truncated int32 in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		cursor at: 1 put: pos + 4.
		^ self readInt32From: bytes at: pos ].
	tag = 5 ifTrue: [
		pos + 7 > size ifTrue: [
			WebJSProtocolError signal: 'Truncated float64 in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		cursor at: 1 put: pos + 8.
		^ bytes doubleAt: pos bigEndian: false ].
	tag = 6 ifTrue: [
		pos + 3 > size ifTrue: [
			WebJSProtocolError signal: 'Truncated string header in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		len := self readUint32From: bytes at: pos.
		pos := pos + 4.
		(len > (size - pos + 1)) ifTrue: [
			WebJSProtocolError signal: 'Truncated string payload in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		cursor at: 1 put: pos + len.
		len = 0 ifTrue: [ ^ '' ].
		^ (bytes copyFrom: pos to: pos + len - 1) utf8Decoded ].
	tag = 7 ifTrue: [
		pos + 7 > size ifTrue: [
			WebJSProtocolError signal: 'Truncated handle in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		h := self readUint32From: bytes at: pos.
		e := self readUint32From: bytes at: pos + 4.
		cursor at: 1 put: pos + 8.
		obj := JSObject basicNew.
		(minted notNil and: [ h > 0 ]) ifTrue: [ minted add: obj ].
		obj initializeHandle: h epoch: e register: (registerFinalizer and: [ h > 0 ]).
		^ obj ].
	tag = 8 ifTrue: [
		pos + 3 > size ifTrue: [
			WebJSProtocolError signal: 'Truncated array header in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		len := self readUint32From: bytes at: pos.
		pos := pos + 4.
		(len > (size - pos + 1)) ifTrue: [
			WebJSProtocolError signal: 'Array length exceeds remaining reply bytes' name: 'WebJSProtocolError' ].
		cursor at: 1 put: pos.
		out := Array new: len.
		1 to: len do: [ :i |
			out at: i put: (self readValueFrom: bytes cursor: cursor minted: minted depth: depth + 1 register: registerFinalizer) ].
		^ out ].
	tag = 9 ifTrue: [
		pos + 3 > size ifTrue: [
			WebJSProtocolError signal: 'Truncated bytes header in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		len := self readUint32From: bytes at: pos.
		pos := pos + 4.
		(len > (size - pos + 1)) ifTrue: [
			WebJSProtocolError signal: 'Truncated bytes payload in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		cursor at: 1 put: pos + len.
		len = 0 ifTrue: [ ^ ByteArray new ].
		^ bytes copyFrom: pos to: pos + len - 1 ].
	tag = 10 ifTrue: [
		pos + 7 > size ifTrue: [
			WebJSProtocolError signal: 'Truncated int64 in JavaScript bridge reply' name: 'WebJSProtocolError' ].
		cursor at: 1 put: pos + 8.
		^ self readInt64From: bytes at: pos ].
	WebJSProtocolError signal: 'Unknown value tag from JavaScript bridge: ' , tag printString name: 'WebJSProtocolError'! !

!WebJS class methodsFor: 'primitives'!
primIsAvailable

	<primitive: #primitiveJSIsAvailable module: #WebJSPlugin>
	^ false! !

!WebJS class methodsFor: 'private-primitives'!
primitiveIsVMOrigin

	<primitive: #primitiveJSIsVMOrigin module: #WebJSPlugin>
	^ false! !

!WebJS class methodsFor: 'private-primitives'!
primitiveOpen: semaphoreIndex

	<primitive: #primitiveJSOpen module: #WebJSPlugin error: ec>
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	^ false! !

!WebJS class methodsFor: 'private-primitives'!
primitiveInvoke: aByteArray meta: metaArray

	<primitive: #primitiveJSInvoke module: #WebJSPlugin error: ec>
	ec == #'unsupported operation' ifTrue: [
		WebJSUnavailableError
			signal: 'The JavaScript/DOM bridge is only available in main-thread embedded mode'
			name: 'WebJSUnavailableError' ].
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	ec == #'limit exceeded' ifTrue: [
		WebJSHandleError
			signal: 'Too many pending JS replies'
			name: 'WebJSHandleError' ].
	WebJSError signal: 'WebJS primitive failed: ' , ec printString name: 'WebJSError'! !

!WebJS class methodsFor: 'private-primitives'!
primitiveCopyReply: aByteArray token: aToken

	<primitive: #primitiveJSCopyReply module: #WebJSPlugin error: ec>
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	ec == #'not found' ifTrue: [
		WebJSHandleError
			signal: 'Pending JS reply expired or evicted (too many pending JS replies)'
			name: 'WebJSHandleError' ].
	WebJSError signal: 'WebJS copyReply primitive failed: ' , ec printString name: 'WebJSError'! !

!WebJS class methodsFor: 'private-primitives'!
primitiveClaimReply: aToken

	<primitive: #primitiveJSClaimReply module: #WebJSPlugin error: ec>
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	^ false! !

!WebJS class methodsFor: 'private-primitives'!
primitiveDropReply: aToken

	<primitive: #primitiveJSDropReply module: #WebJSPlugin error: ec>
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	^ false! !

!WebJS class methodsFor: 'private-primitives'!
primitiveRelease: aHandle epoch: anEpoch

	<primitive: #primitiveJSRelease module: #WebJSPlugin error: ec>
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	^ false! !

!WebJS class methodsFor: 'private-primitives'!
primitiveNextEvent: aByteArray controlOnly: aBoolean

	<primitive: #primitiveJSNextEvent module: #WebJSPlugin error: ec>
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	^ nil! !

!WebJS class methodsFor: 'private-primitives'!
primitiveSetListenerPaused: listenerId paused: aBoolean

	<primitive: #primitiveJSSetListenerPaused module: #WebJSPlugin error: ec>
	ec == #'no modification' ifTrue: [
		WebJSSecurityError
			signal: 'JavaScript bridge is not accessible from VM-origin channel calls'
			name: 'WebJSSecurityError' ].
	^ false! !

#(primOpen: primInvoke: primCopyReply: primClaimReply primDropReply primRelease:epoch: primNextEvent:controlOnly:
  basicPrimOpen: basicPrimInvoke: basicPrimCopyReply: basicPrimClaimReply basicPrimDropReply basicPrimRelease:epoch: basicPrimNextEvent:controlOnly:
  primitiveSetVMOriginBox: syncVMOriginBox isHandleFullResult:)
	do: [ :sel | (WebJS class includesSelector: sel) ifTrue: [ WebJS class removeSelector: sel ] ]!
(WebJSHandleError includesSelector: #isHandleTableFull) ifTrue: [ WebJSHandleError removeSelector: #isHandleTableFull ]!

([ OSEnvironment current at: 'PHARO_WEB_JS_BOOT' ifAbsent: [ nil ] ] on: Error do: [ :e | e return: nil ])
	ifNil: [ [ WebJS boot ] on: Error do: [ :error | WebJS reportError: error ] ]!
