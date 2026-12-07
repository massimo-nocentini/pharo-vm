"Load the CallbackKitTestPlugin of the VM, as the CI jobs do with the VMMaker image, which has
no CallbackKit package: this file defines its own operation class (the slot layout and the
run: loop of the Phase 2 specification, 4.3, as tests/kitstack.st) and compiles its own
primitive methods.  Checks primitiveCallbackInfo (the backend, 64 live operations at most,
the operation layout 1), then runs one operation of 1000 callbacks of [ :i | i ] (500500), a
block that answers a value of the wrong kind (the bad-answer failure, the operation still
pending, then its close), and operations nested three deep (8 leaves); at the end no operation may be live.  Prints

	CallbackKitTestPlugin <backend> <switch> ok

(backend: 'coroutine' wherever the kit has a switch, which every native CI job must have;
switch: the name of the switch, such as asm-x86_64-sysv) and exits 0; else
prints 'CallbackKitTestPlugin FAILED ...', 'CallbackKitTestPlugin none ...' (no backend: on
WebAssembly, a 32-bit VM, a process with a shadow stack, or PHARO_CBK_BACKEND=none) or
'CallbackKitTestPlugin did not load', which the jobs' grep of
'^CallbackKitTestPlugin coroutine .* ok' does not match, and exits 1."

| lineEnd info ok failure line prims opClass newOp run live r nest |
lineEnd := OSPlatform current lineEnding.
(Object << #CKCIOperation)
	slots: { #id. #primitives. #buffers. #requestTag. #requestArgs. #requestSeq. #answer. #answerSeq. #wideProto. #registry. #session };
	package: 'CallbackKitCIProbe';
	install.
(Object << #CKCIPrimitives) package: 'CallbackKitCIProbe'; install.
opClass := Smalltalk at: #CKCIOperation.
#( 'initialize
	id := 0. requestSeq := 0. answerSeq := 0. wideProto := WideString new'
'registry: anArray
	registry := anArray'
'primitives: aClass
	primitives := aClass'
'hasUnansweredRequest
	^ requestSeq ~= answerSeq'
'answerPendingRequest
	answer := (registry at: requestTag) valueWithArguments: requestArgs.
	answerSeq := requestSeq'
'close
	^ primitives primCallbackClose: self'
'run: aSendBlock
	"the loop of the specification (4.3): while the primitive answers the operation, answer its
	 pending request and send it again; a request that found no room answers the bytes it needs"
	| result |
	^ [ [ self hasUnansweredRequest
	          ifTrue: [ self answerPendingRequest ]
	          ifFalse: [ requestArgs isInteger ifTrue: [
		          Smalltalk garbageCollect < requestArgs ifTrue: [ Smalltalk growMemoryByAtLeast: requestArgs ] ] ].
	      (result := aSendBlock value) == self ] whileTrue.
	    result ] ifCurtailed: [ self close ]' ) do: [ :s | opClass compile: s classified: 'probe' ].
#( 'primCallN: n tag: tag op: op
	<primitive: ''primitiveCallN'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primCallArgs: case tag: tag accept: accept op: op
	<primitive: ''primitiveCallArgs'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primNest: depth fanout: k tag: tag op: op
	<primitive: ''primitiveNest'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primCallbackClose: anOp
	<primitive: ''primitiveCallbackClose'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primCallbackInfo
	<primitive: ''primitiveCallbackInfo'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec' ) do: [ :s | (Smalltalk at: #CKCIPrimitives) class compile: s classified: 'probe' ].
prims := Smalltalk at: #CKCIPrimitives.
newOp := [ :blocks | opClass new registry: blocks; primitives: prims; yourself ].
run := [ :aBlock :sendBlock | | o | o := newOp value: { aBlock }. o run: [ sendBlock value: o ] ].
live := [ prims primCallbackInfo at: 2 ].

ok := false.
failure := ''.
info := prims primCallbackInfo.
info isArray ifTrue: [
	[
	((info at: 3) = 64 and: [ (info at: 7) = 1 ])
		ifFalse: [ failure := ' info ' , info printString ].
	(info at: 1) = 'coroutine' ifTrue: [
		r := run value: [ :i | i ] value: [ :o | prims primCallN: 1000 tag: 1 op: o ].
		r = 500500 ifFalse: [ failure := failure , ' callN ' , r printString ].
		"an answer of the wrong kind: the resend fails with #'callback error', the op stays pending, its close aborts it"
		r := (newOp value: { [ Object new ] }) in: [ :o |
			{ o run: [ prims primCallArgs: 1 tag: 1 accept: 511 op: o ]. live value. o close } ].
		r = { #'callback error'. 1. 1 } ifFalse: [ failure := failure , ' bad answer ' , r printString ].
		"nested operations: 2 levels below the first, two callbacks each, each block starting the next one's operation"
		nest := nil.
		nest := [ :depth :j | depth = 0
			ifTrue: [ 1 ]
			ifFalse: [ run value: nest value: [ :o | prims primNest: depth - 1 fanout: 2 tag: 1 op: o ] ] ].
		r := run value: nest value: [ :o | prims primNest: 2 fanout: 2 tag: 1 op: o ].
		r = 8 ifFalse: [ failure := failure , ' nest ' , r printString ].
		live value = 0 ifFalse: [ failure := failure , ' live ' , live value printString ] ].
	ok := failure isEmpty and: [ (info at: 1) = 'coroutine' ] ]
		on: Error
		do: [ :error | failure := failure , ' ' , error description ] ].
line := info isArray
	ifFalse: [ 'CallbackKitTestPlugin did not load (' , info printString , ')' ]
	ifTrue: [
		ok
			ifTrue: [ 'CallbackKitTestPlugin ' , (info at: 1) asString , ' ' , (info at: 8) asString , ' ok' ]
			ifFalse: [ (info at: 1) = 'coroutine'
				ifTrue: [ 'CallbackKitTestPlugin FAILED' , failure ]
				ifFalse: [ 'CallbackKitTestPlugin ' , (info at: 1) asString , ' (no backend)' , failure ] ] ].
Stdio stdout nextPutAll: line; nextPutAll: lineEnd; flush.
Smalltalk exit: (ok ifTrue: [ 0 ] ifFalse: [ 1 ])
