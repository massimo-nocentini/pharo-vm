"WP-D0 (Phase 2 SPEC 4.6): the cost of one kit call on the coroutine
 (since WP-D1 on plugins/CallbackKit itself).
 A headless script for a Pharo 13-15 image on a VM with the
 CallbackKitTestPlugin; it saves nothing.  Defines the probe's own
 operation class (the slot layout and the loop of SPEC 4.3; WP-D2 makes
 the real CallbackKitOperation in vm-plugins-primitives.st), checks the
 protocol on a few cases, then times, best of 5 after a warm-up and
 garbageCollectMost:
   block     [ :i | i ] value: i                    (the block alone)
   step nil  the 7-argument probe step with op nil (today's primitive: its checks only)
   kit call  one op calling back N times with {i}, answered by [ :i | i ] through
             CallbackKitOperation>>run: (each callback: the switch out, a request
             Array made in C, the loop, valueWithArguments:, the 7-argument resend
             with every check, the answer read from the op, the switch in)
   op setup  1e5 ops of one callback each (open, run:, close of the op)
 Environment: PROBE_N (default 1000000)."
| out env n prims values lim hdr wide report best kit h op r e info |
out := Stdio stdout.
env := OSEnvironment current.
n := (env at: 'PROBE_N' ifAbsent: [ '1000000' ]) asNumber.

(Object << #CKProbeOperation)
	slots: { #id. #primitives. #buffers. #requestTag. #requestArgs. #requestSeq. #answer. #answerSeq. #wideProto. #registry. #session };
	package: 'CallbackKitProbe';
	install.
(Object << #CKProbePrimitives) package: 'CallbackKitProbe'; install.
#( 'initialize
	id := 0. requestSeq := 0. answerSeq := 0. wideProto := WideString new'
'registry: anArray
	registry := anArray'
'primitives: aClass
	primitives := aClass'
'id
	^ id'
'buffers
	^ buffers'
'requestSeq
	^ requestSeq'
'answerSeq: anInteger
	answerSeq := anInteger'
'hasUnansweredRequest
	^ requestSeq ~= answerSeq'
'answerPendingRequest
	answer := (registry at: requestTag) valueWithArguments: requestArgs.
	answerSeq := requestSeq'
'close
	^ primitives primCallbackClose: self'
'run: aSendBlock
	| result |
	^ [ [ self hasUnansweredRequest ifTrue: [ self answerPendingRequest ].
	      (result := aSendBlock value) == self ] whileTrue.
	    result ] ifCurtailed: [ self close ]' ) do: [ :s | (Smalltalk at: #CKProbeOperation) compile: s ].
#( 'primProbeOpen: calls
	<primitive: ''primitiveProbeOpen'' module: ''CallbackKitTestPlugin'' error: ec>
	^ self primitiveFailed: ec'
'primProbeClose: stmt
	<primitive: ''primitiveProbeClose'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primProbeStep: stmt into: values max: maxRows limits: limitsWords header: headerWords wide: wideProto op: anOpOrNil
	<primitive: ''primitiveProbeStep'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primCallbackClose: anOp
	<primitive: ''primitiveCallbackClose'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primCallbackInfo
	<primitive: ''primitiveCallbackInfo'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec' ) do: [ :s | (Smalltalk at: #CKProbePrimitives) class compile: s ].

prims := Smalltalk at: #CKProbePrimitives.
values := Array new: 1.
lim := WordArray new: 8.
hdr := WordArray new: 10.
wide := WideString new.
report := [ :label :value | out nextPutAll: label; nextPutAll: ': '; nextPutAll: value printString; lf; flush ].
kit := [ :calls :aBlock | | stmt o res |
	stmt := prims primProbeOpen: calls.
	o := (Smalltalk at: #CKProbeOperation) new registry: { aBlock }; primitives: prims; yourself.
	res := [ o run: [ prims primProbeStep: stmt into: values max: 1 limits: lim header: hdr wide: wide op: o ] ]
		ensure: [ o id = 0 ifFalse: [ o close ]. prims primProbeClose: stmt ].
	res ].

report value: 'info' value: prims primCallbackInfo.

"the protocol"
report value: 'nil op (101)' value: (prims primProbeStep: (h := prims primProbeOpen: 3) into: values max: 1 limits: lim header: hdr wide: wide op: nil).
prims primProbeClose: h.
report value: '3 calls (101)' value: (kit value: 3 value: [ :i | i ]).
report value: 'header calls (3)' value: (hdr at: 1).
report value: 'wrong answer (-4)' value: (kit value: 3 value: [ :i | i + 1 ]).
report value: 'non-integer answer (#''callback error'': the kit refuses it, the op is closed)' value: (kit value: 3 value: [ :i | 'x' ]).
report value: 'error in the block, caught by the caller' value: ([ kit value: 3 value: [ :i | i = 2 ifTrue: [ 1 / 0 ]. i ] ] on: ZeroDivide do: [ :ex | ex class name ]).
report value: 'live ops after the unwind (0)' value: (prims primCallbackInfo at: 2).
report value: 'resumable error, resumed (101)' value: ([ kit value: 3 value: [ :i | (Warning signal: 'w') ifNil: [ i ] ifNotNil: [ :x | x ] ] ] on: Warning do: [ :ex | ex resume: nil ]).
"a resend whose answer number is not the pending request's"
h := prims primProbeOpen: 2.
op := (Smalltalk at: #CKProbeOperation) new registry: { [ :i | i ] }; primitives: prims; yourself.
r := prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: wide op: op.
report value: 'first send answers the op' value: r == op.
op answerSeq: op requestSeq + 1.
report value: 'wrong answer number (#''inappropriate operation'')' value: (prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: wide op: op).
report value: 'statement busy: close refused' value: (prims primProbeClose: h).
report value: 'op close (-3 aborted)' value: op close.
report value: 'op close again (nil, idempotent)' value: op close.
report value: 'stale op id (#''not found'')' value: ([ | o2 | o2 := (Smalltalk at: #CKProbeOperation) new. o2 instVarNamed: 'id' put: (1 bitShift: 56) + 12345. o2 instVarNamed: 'wideProto' put: WideString new. prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: wide op: o2 ] value).
report value: 'statement closed (0)' value: (prims primProbeClose: h).
report value: 'GC-heavy block, 300000 calls (101)' value: (kit value: 300000 value: [ :i | (Array new: 100) size + i - 100 ]).
report value: 'info' value: prims primCallbackInfo.

"the timings"
best := [ :label :count :aBlock | | times |
	aBlock value.	"warm-up"
	times := (1 to: 5) collect: [ :k | | t0 |
		Smalltalk garbageCollectMost.
		t0 := Time microsecondClockValue.
		aBlock value.
		Time microsecondClockValue - t0 ].
	out nextPutAll: label; nextPutAll: ': best '; print: ((times min * 1000 / count) roundTo: 0.1);
		nextPutAll: ' ns per call; all (us total) '; nextPutAll: times asArray printString; lf; flush.
	times min * 1000 / count ].
e := Dictionary new.
e at: #block put: (best value: 'block' value: n value: [ | b s | b := [ :i | i ]. s := 0. 1 to: n do: [ :i | s := s + (b value: i) ]. s ]).
e at: #valueWithArguments put: (best value: 'block valueWithArguments: {i}' value: n value: [ | b s | b := [ :i | i ]. s := 0. 1 to: n do: [ :i | s := s + (b valueWithArguments: { i }) ]. s ]).
h := prims primProbeOpen: 0.
e at: #stepNil put: (best value: 'step nil (7 arguments, checks only)' value: n value: [ 1 to: n do: [ :i | prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: wide op: nil ] ]).
prims primProbeClose: h.
e at: #kit put: (best value: 'kit call' value: n value: [ (kit value: n value: [ :i | i ]) = 101 ifFalse: [ Error signal: 'kit' ] ]).
e at: #opSetup put: (best value: 'op setup (one callback per op)' value: n // 10 value: [ 1 to: n // 10 do: [ :i | kit value: 1 value: [ :x | x ] ] ]).
info := prims primCallbackInfo.
report value: 'info' value: info.
out nextPutAll: 'RESULT kit_us='; print: ((e at: #kit) / 1000 roundTo: 0.001);
	nextPutAll: ' stepNil_us='; print: ((e at: #stepNil) / 1000 roundTo: 0.001);
	nextPutAll: ' block_us='; print: ((e at: #block) / 1000 roundTo: 0.001); lf; flush.
Smalltalk quitPrimitive
