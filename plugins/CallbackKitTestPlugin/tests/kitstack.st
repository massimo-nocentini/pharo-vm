"WP-D1 (Phase 2 SPEC 4.2, 7): the callback kit on a real VM, through the
 CallbackKitTestPlugin.  A headless script for a Pharo 12-15 image on a VM
 with the plugin (run it on the release VM and on the assert VM: the proxy
 calls that run on an operation's stack, its allocations with scavenges and
 an old-space growth among them, must raise no assert); it saves nothing.
 It defines its own operation class with the slot layout and the run: loop
 of SPEC 4.3 (WP-D2 makes the real CallbackKitOperation in
 vm-plugins-primitives.st), runs the cases and prints one line each, then
 'RESULT <passed> passed <failed> failed'.
 Environment: KIT_QUICK=1 for smaller sizes."
| out env quick prims opClass newOp run check passed failed info r op values copy before after
  scavenges oldBefore oldMost wide nest maxLive caught live unloaded leaves |
out := Stdio stdout.
env := OSEnvironment current.
quick := (env at: 'KIT_QUICK' ifAbsent: [ '0' ]) = '1'.
passed := 0. failed := 0.

(Object << #CKTOperation)
	slots: { #id. #primitives. #buffers. #requestTag. #requestArgs. #requestSeq. #answer. #answerSeq. #wideProto. #registry. #session. #roomMade };
	package: 'CallbackKitTestPluginTests';
	install.
(Object << #CKTPrimitives) package: 'CallbackKitTestPluginTests'; install.
(Object << #CKTWholeArgs) slots: { #block }; package: 'CallbackKitTestPluginTests'; install.
"a registry entry that takes the request's values as one Array (a block takes 15 at most)"
#( 'block: aBlock
	block := aBlock'
'valueWithArguments: anArray
	^ block value: anArray' ) do: [ :s | (Smalltalk at: #CKTWholeArgs) compile: s ].
opClass := Smalltalk at: #CKTOperation.
#( 'initialize
	id := 0. requestSeq := 0. answerSeq := 0. wideProto := WideString new. roomMade := 0'
'registry: anArray
	registry := anArray'
'primitives: aClass
	primitives := aClass'
'id
	^ id'
'id: anInteger
	id := anInteger'
'buffers
	^ buffers'
'requestSeq
	^ requestSeq'
'requestArgs
	^ requestArgs'
'answerSeq: anInteger
	answerSeq := anInteger'
'wideProto: anObject
	wideProto := anObject'
'hasUnansweredRequest
	^ requestSeq ~= answerSeq'
'answerPendingRequest
	answer := (registry at: requestTag) valueWithArguments: requestArgs.
	answerSeq := requestSeq'
'close
	^ primitives primCallbackClose: self'
'run: aSendBlock
	"SPEC 4.3''s loop, and what WP-D2''s facade does when a request could not
	 be made on the operation''s stack (no room in object memory): the op is
	 answered with requestArgs the bytes the request needs (no Array) and
	 requestSeq unchanged; collect, grow memory if that freed too little (as
	 Behavior>>handleFailingBasicNew:), and send again"
	| result |
	^ [ [ self hasUnansweredRequest
	          ifTrue: [ self answerPendingRequest ]
	          ifFalse: [ requestArgs isInteger ifTrue: [
		          roomMade := roomMade + 1.
		          Smalltalk garbageCollect < requestArgs ifTrue: [ Smalltalk growMemoryByAtLeast: requestArgs ] ] ].
	      (result := aSendBlock value) == self ] whileTrue.
	    result ] ifCurtailed: [ self close ]'
'roomMade
	^ roomMade' ) do: [ :s | opClass compile: s ].
#( 'primCallN: n tag: tag op: op
	<primitive: ''primitiveCallN'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primCallArgs: case tag: tag accept: accept op: op
	<primitive: ''primitiveCallArgs'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primNest: depth fanout: k tag: tag op: op
	<primitive: ''primitiveNest'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primDepth: bytes tag: tag op: op
	<primitive: ''primitiveDepth'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primSink: n into: values tag: tag every: k bigBytes: b op: op
	<primitive: ''primitiveSink'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primWrongThread: tag op: op
	<primitive: ''primitiveWrongThread'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
'primProbeOpen: calls
	<primitive: ''primitiveProbeOpen'' module: ''CallbackKitTestPlugin'' error: ec>
	^ ec'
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
	^ ec' ) do: [ :s | (Smalltalk at: #CKTPrimitives) class compile: s ].
prims := Smalltalk at: #CKTPrimitives.

newOp := [ :blocks | opClass new registry: blocks; primitives: prims; yourself ].
"one operation: aBlock is the block of tag 1, sendBlock sends the primitive with the op"
run := [ :aBlock :sendBlock | | o | o := newOp value: { aBlock }. o run: [ sendBlock value: o ] ].
check := [ :label :aBlock | | ok |
	ok := [ aBlock value ] on: Error do: [ :e | out nextPutAll: '  (error: '; nextPutAll: e description; nextPutAll: ')'; lf. false ].
	ok == true
		ifTrue: [ passed := passed + 1. out nextPutAll: 'PASS ' ]
		ifFalse: [ failed := failed + 1. out nextPutAll: 'FAIL ' ].
	out nextPutAll: label; lf; flush ].
live := [ prims primCallbackInfo at: 2 ].

info := prims primCallbackInfo.
out nextPutAll: 'info: '; nextPutAll: info printString; lf; flush.
check value: 'info: the coroutine backend, 7 kinds, layout 1' value: [
	(info at: 1) = 'coroutine' and: [ (info at: 6) size = 7 and: [ (info at: 7) = 1 and: [ (info at: 3) = 64 ] ] ] ].

check value: 'callN 1000: sum 500500' value: [
	(run value: [ :i | i ] value: [ :o | prims primCallN: 1000 tag: 1 op: o ]) = 500500 ].

check value: 'callArgs case 0: every kind into objects' value: [ | bad e |
	bad := OrderedCollection new.
	r := run value: ((Smalltalk at: #CKTWholeArgs) new block: [ :args |
		e := {
			[ args size = 29 ].
			[ (args first: 4) = { nil. true. false. 42 } ].
			[ (args at: 5) = ((2 raisedTo: 63) - 1) and: [ (args at: 5) class == LargePositiveInteger ] ].
			[ (args at: 6) = (2 raisedTo: 63) negated and: [ (args at: 6) class == LargeNegativeInteger ] ].
			[ (args at: 7) = ((2 raisedTo: 60) - 1) and: [ (args at: 7) class == SmallInteger ] ].
			[ (args at: 8) = (2 raisedTo: 60) and: [ (args at: 8) class == LargePositiveInteger ] ].
			[ (args at: 9) = 1.5 ].
			[ (args at: 10) isNaN ].
			[ (args at: 11) = Float infinity and: [ (args at: 12) = Float negativeInfinity ] ].
			[ (args at: 13) = 0.0 and: [ (args at: 13) signBit = 1 ] ].
			[ (args at: 14) = 0.0 and: [ (args at: 14) signBit = 0 ] ].
			[ (args at: 15) = 1.0e300 and: [ (args at: 15) class == BoxedFloat64 ] ].
			[ (args at: 16) class == WideString and: [ ((args at: 16) asArray collect: [ :c | c asInteger ]) = #(16r68 16rE9 16r6C 16r6C 16r6F 16r20 16r20AC 16r20 16r1F600) ] ].
			[ (args at: 17) = 'ascii' and: [ (args at: 17) class == ByteString ] ].
			[ ((args at: 18) asArray collect: [ :c | c asInteger ]) = #(16r63 16r61 16r66 16rE9) and: [ (args at: 18) class == ByteString ] ].
			[ ((args at: 19) asArray collect: [ :c | c asInteger ]) = #(97 16rFFFD 16rFFFD 98 16rFFFD 16rFFFD 16rFFFD 16rFFFD 16rFFFD 16rFFFD 16rFFFD 16rFFFD 16rFFFD) ].
			[ (args at: 20) = '' and: [ (args at: 21) = (args at: 18) and: [ (args at: 22) = '' ] ] ].
			[ (args at: 23) class == WideString and: [ ((1 to: 5) collect: [ :k | (args at: 23) wordAt: k ]) = #(16r41 16r10FFFF 16r110000 16rFFFFFFFF 16rD800) ] ].
			[ ((args at: 24) asArray collect: [ :c | c asInteger ]) = #(16r41 16rE9) and: [ (args at: 25) = '' ] ].
			[ (args at: 26) = #[0 1 255] and: [ (args at: 27) = #[] ] ].
			[ (args at: 28) = { 0. -1. (2 raisedTo: 63) - 1. (2 raisedTo: 63) negated. (2 raisedTo: 60) - 1. (2 raisedTo: 60) negated. 2 raisedTo: 60 } and: [ (args at: 29) = #() ] ] }.
		e doWithIndex: [ :p :k | ([ p value ] on: Error do: [ :x | false ]) == true ifFalse: [ bad add: k ] ].
		bad isEmpty ifFalse: [ out nextPutAll: '  case 0: failing checks '; nextPutAll: bad asArray printString; lf ].
		7 ]) value: [ :o | prims primCallArgs: 0 tag: 1 accept: 1 << 2 op: o ].
	bad isEmpty and: [ r = #(2 7) ] ].

"answers into C values and back"
#( #(5 4 5) ) size.
{
	{ 'SmallInteger'. 5. 1 << 2. 5 }.
	{ 'Integer as FLOAT'. -5. 1 << 3. -5.0 }.
	{ 'int64 max'. (2 raisedTo: 63) - 1. 1 << 2. (2 raisedTo: 63) - 1 }.
	{ 'int64 min'. (2 raisedTo: 63) negated. 1 << 2. (2 raisedTo: 63) negated }.
	{ '-0.0'. Float negativeZero. 1 << 3. Float negativeZero }.
	{ 'infinity'. Float infinity. 1 << 3. Float infinity }.
	{ 'nil'. nil. 1 << 0. nil }.
	{ 'true'. true. 1 << 1. true }.
	{ 'ByteString as LATIN1'. 'caf', (String with: (Character value: 16rE9)). 1 << 5. 'caf', (String with: (Character value: 16rE9)) }.
	{ 'ByteString as UTF8'. 'caf', (String with: (Character value: 16rE9)). 1 << 4. 'caf', (String with: (Character value: 16rE9)) }.
	{ 'ByteSymbol'. #abc. 1 << 5. 'abc' }.
	{ 'WideString as UCS4'. 'a', (String with: (Character value: 16r3B1)). 1 << 6. 'a', (String with: (Character value: 16r3B1)) }.
	{ 'WideString as UTF8'. 'a', (String with: (Character value: 16r3B1)). 1 << 4. 'a', (String with: (Character value: 16r3B1)) }.
	{ 'ByteArray'. #[0 1 2]. 1 << 7. #[0 1 2] }.
	{ 'Array of Integers as INTS'. { 1. (2 raisedTo: 62). -3 }. 1 << 8. { 1. (2 raisedTo: 62). -3 } }
} do: [ :c |
	check value: 'answer ', c first value: [
		r := run value: [ c second ] value: [ :o | prims primCallArgs: 1 tag: 1 accept: (c at: 3) op: o ].
		r isArray and: [ (r at: 2) = (c at: 4) and: [ ((r at: 2) isFloat and: [ (r at: 2) isZero ]) not or: [ (r at: 2) signBit = (c at: 4) signBit ] ] ] ] ].
check value: 'answer NaN' value: [
	r := run value: [ Float nan ] value: [ :o | prims primCallArgs: 1 tag: 1 accept: 1 << 3 op: o ].
	(r at: 2) isNaN ].
{
	{ 'an Integer above int64'. 2 raisedTo: 64. 1 << 2 | (1 << 3) }.
	{ 'a Float for an INT'. 2.5. 1 << 2 }.
	{ 'nil for an INT'. nil. 1 << 2 }.
	{ 'an Object'. Object new. 511 }.
	{ 'a Character'. $a. 511 }.
	{ 'an Array with a non-Integer'. #(1 nil). 1 << 8 }
} do: [ :c |
	check value: 'bad answer refused (#''callback error''), the op still pending, its close aborts: ', c first value: [ | o |
		o := newOp value: { [ c second ] }.
		r := o run: [ prims primCallArgs: 1 tag: 1 accept: c third op: o ].
		r = #'callback error' and: [ o id ~= 0 and: [ live value = 1 and: [ o close = 1 and: [ live value = 0 ] ] ] ] ] ].

check value: 'nest 12 levels, fanout 2: 4096 leaves, 13 live ops at most' value: [
	| n |
	leaves := 0. maxLive := 0.
	nest := nil.
	nest := [ :depth :j |
		maxLive := maxLive max: live value.
		depth = 0
			ifTrue: [ leaves := leaves + 1. 1 ]
			ifFalse: [ run value: nest value: [ :o | prims primNest: depth - 1 fanout: 2 tag: 1 op: o ] ] ].
	n := quick ifTrue: [ 6 ] ifFalse: [ 12 ].
	r := run value: nest value: [ :o | prims primNest: n fanout: 2 tag: 1 op: o ].
	r = (2 raisedTo: n + 1) and: [ leaves = (2 raisedTo: n + 1) and: [ maxLive = (n + 1) and: [ live value = 0 ] ] ] ].

check value: 'depth: 200 KiB of the 256 KiB stack, proxy calls at the bottom' value: [
	r := run value: [ :bytes | Array new: 1000. bytes ] value: [ :o | prims primDepth: 200 * 1024 tag: 1 op: o ].
	out nextPutAll: '  depth: '; nextPutAll: r printString; lf.
	r first = (200 * 1024) and: [ (r at: 2) >= (200 * 1024) and: [ (r at: 2) <= (r at: 3) ] ] ].

check value: 'wrong thread: CBK_WRONG_THREAD (3), the op untouched' value: [
	r := run value: [ :x | x ] value: [ :o | prims primWrongThread: 1 op: o ].
	r = #(3 2) ].

check value: 'sink on the kit stack, scavenges in the block, a tenured destination (remembered set)' value: [
	| n ok |
	n := quick ifTrue: [ 20000 ] ifFalse: [ 200000 ].
	values := Array new: n.
	Smalltalk garbageCollect.	"values is old: young elements stored into it go into the remembered set"
	scavenges := Smalltalk vm parameterAt: 9.
	r := run value: [ :i :bytes | 1 to: 20 do: [ :k | Array new: 2000 ]. i ]
		value: [ :o | prims primSink: n into: values tag: 1 every: 100 bigBytes: 0 op: o ].
	scavenges := (Smalltalk vm parameterAt: 9) - scavenges.
	Smalltalk garbageCollectMost.
	ok := true.
	1 to: n do: [ :i | | e |
		e := values at: i.
		ok := ok and: [ i \\ 4 = 1
			ifTrue: [ e = ((2 raisedTo: 62) + i) ]
			ifFalse: [ i \\ 4 = 2
				ifTrue: [ e class == BoxedFloat64 and: [ e = (i asFloat * 1.0e-300) ] ]
				ifFalse: [ i \\ 4 = 3
					ifTrue: [ e = ('s', i printString) ]
					ifFalse: [ e = { i } ] ] ] ] ].
	out nextPutAll: '  sink: '; print: n; nextPutAll: ' elements, '; print: scavenges; nextPutAll: ' scavenges'; lf.
	r = n and: [ ok and: [ scavenges > (quick ifTrue: [ 2 ] ifFalse: [ 10 ]) ] ] ].

check value: 'requests of 32 MiB made on the kit stack: without room, retried after the image grew old space' value: [
	| zeroOk n kept o |
	n := quick ifTrue: [ 4 ] ifFalse: [ 16 ].
	values := Array new: n * 10.
	Smalltalk garbageCollect.
	oldBefore := Smalltalk vm parameterAt: 1.
	oldMost := oldBefore.
	zeroOk := true.
	kept := OrderedCollection new.	"each request's 32 MiB kept: old space must grow"
	o := newOp value: { [ :i :bytes |
			kept add: bytes.
			oldMost := oldMost max: (Smalltalk vm parameterAt: 1).
			zeroOk := zeroOk and: [ bytes size = (32 * 1024 * 1024) and: [ (bytes at: 1) = 0 and: [ (bytes at: bytes size) = 0 ] ] ].
			i ] }.
	r := o run: [ prims primSink: n * 10 into: values tag: 1 every: 10 bigBytes: 32 * 1024 * 1024 op: o ].
	out nextPutAll: '  old space: '; print: oldBefore // 1048576; nextPutAll: ' MiB before, '; print: oldMost // 1048576;
		nextPutAll: ' MiB at most, '; print: o roomMade; nextPutAll: ' requests retried after a collection or a growth'; lf.
	kept := nil.
	Smalltalk garbageCollect.
	r = (n * 10) and: [ zeroOk and: [ o roomMade >= 1 and: [ oldMost > (oldBefore + (n - 1 * 32 * 1024 * 1024)) ] ] ] ].

check value: 'allocation on the kit stack into old space grown in a callback (growMemoryByAtLeast:)' value: [
	| n grown |
	n := quick ifTrue: [ 2000 ] ifFalse: [ 20000 ].
	values := Array new: n.
	grown := 0.
	r := run value: [ :i :bytes |
			i \\ 1000 = 0 ifTrue: [ Smalltalk growMemoryByAtLeast: 16 * 1024 * 1024. grown := grown + 1 ].
			1 to: 10 do: [ :k | Array new: 2000 ].
			i ]
		value: [ :o | prims primSink: n into: values tag: 1 every: 100 bigBytes: 1024 * 1024 op: o ].
	r = n and: [ grown = (n // 1000) and: [ (values at: n) = { n } ] ] ].

check value: 'a destination forwarded during a callback (becomeForward:): followed, the sink goes on' value: [
	| n ok |
	n := 1000.
	values := Array new: n.
	r := run value: [ :i :bytes |
			i = 500 ifTrue: [ values becomeForward: values copy ].
			i ]
		value: [ :o | prims primSink: n into: values tag: 1 every: 100 bigBytes: 0 op: o ].
	ok := (1 to: n) allSatisfy: [ :i | (values at: i) notNil ].
	r = n and: [ ok ] ].

check value: 'an error in the block: the caller''s handler sees it, ifCurtailed: closes the op' value: [
	caught := [ run value: [ :i | i = 5 ifTrue: [ 1 / 0 ]. i ] value: [ :o | prims primCallN: 10 tag: 1 op: o ] ]
		on: ZeroDivide do: [ :e | e class ].
	caught == ZeroDivide and: [ live value = 0 ] ].

check value: 'a resumable Warning resumed in the block' value: [
	r := [ run value: [ :i | (Warning signal: 'w') ifNil: [ i ] ifNotNil: [ :x | x ] ] value: [ :o | prims primCallN: 3 tag: 1 op: o ] ]
		on: Warning do: [ :e | e resume: nil ].
	r = 6 ].

check value: 'a non-local return from the block closes the op' value: [
	r := [ :k | run value: [ :i | i = 3 ifTrue: [ k value: #out ]. i ] value: [ :o | prims primCallN: 10 tag: 1 op: o ] ]
		value: [ :x | x ].
	live value = 0 ].

check value: '64 live ops, then #''resource limit exceeded'' (CallbackKitTooDeep); the unwind closes all' value: [
	| deep |
	maxLive := 0.
	deep := nil.
	deep := [ :i | | res |
		maxLive := maxLive max: live value.
		res := run value: deep value: [ :o | prims primCallN: 1 tag: 1 op: o ].
		res isSymbol ifTrue: [ Error signal: res ].
		res ].
	caught := [ run value: deep value: [ :o | prims primCallN: 1 tag: 1 op: o ] ] on: Error do: [ :e | e messageText ].
	out nextPutAll: '  '; nextPutAll: caught printString; nextPutAll: ', at most '; print: maxLive; nextPutAll: ' live'; lf.
	caught = 'resource limit exceeded' and: [ maxLive = 64 and: [ live value = 0 ] ] ].

check value: 'a stale id: #''not found''' value: [
	op := newOp value: { [ :i | i ] }.
	op id: (1 bitShift: 56) + 12345.
	(prims primCallN: 3 tag: 1 op: op) = #'not found' ].

check value: 'a mismatched answer number: #''inappropriate operation''; close; close again nil; a send then #''not found''' value: [
	op := newOp value: { [ :i | i ] }.
	r := prims primCallN: 3 tag: 1 op: op.
	op answerSeq: op requestSeq + 1.
	(r == op)
		and: [ (prims primCallN: 3 tag: 1 op: op) = #'inappropriate operation'
		and: [ op close = 1
		and: [ op close isNil
		and: [ (prims primCallN: 3 tag: 1 op: op) = #'not found' and: [ live value = 0 ] ] ] ] ] ].

check value: 'the probe step of WP-D0 on the kit: 101, header, busy statement, -4 for a wrong answer' value: [
	| h lim hdr ok |
	lim := WordArray new: 8. hdr := WordArray new: 10. values := Array new: 1.
	h := prims primProbeOpen: 3.
	ok := (prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: WideString new op: nil) = 101.
	r := run value: [ :i | i ] value: [ :o | prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: WideString new op: o ].
	ok := ok and: [ r = 101 and: [ (hdr at: 1) = 3 ] ].
	r := run value: [ :i | i + 1 ] value: [ :o | prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: WideString new op: o ].
	ok := ok and: [ r = -4 ].
	op := newOp value: { [ :i | i ] }.
	r := prims primProbeStep: h into: values max: 1 limits: lim header: hdr wide: WideString new op: op.
	ok := ok and: [ r == op and: [ (prims primProbeClose: h) = #'inappropriate operation' ] ].
	ok := ok and: [ op close = -3 and: [ (prims primProbeClose: h) = 0 ] ].
	ok ].

check value: 'unload refused while an op is live; after its close the plugin unloads, reloads with another nonce: the old id is stale' value: [
	| staleId again |
	op := newOp value: { [ :i | i ] }.
	r := prims primCallN: 3 tag: 1 op: op.
	unloaded := [ Smalltalk vm unloadModule: 'CallbackKitTestPlugin' ] on: Error do: [ :e | #failed ].
	again := live value.	"still loaded: the op lives"
	staleId := op id.
	op close.
	Smalltalk vm unloadModule: 'CallbackKitTestPlugin'.
	op := newOp value: { [ :i | i ] }.
	op id: staleId.
	out nextPutAll: '  unload with a live op answered '; nextPutAll: unloaded printString; nextPutAll: ', live after it '; print: again; lf.
	r := prims primCallN: 3 tag: 1 op: op.
	again = 1 and: [ r = #'not found' and: [ (run value: [ :i | i ] value: [ :o | prims primCallN: 3 tag: 1 op: o ]) = 6 ] ] ].

check value: '300,000 calls with scavenges in the block' value: [
	(run value: [ :i | (Array new: 100) size + i - 100 ] value: [ :o | prims primCallN: (quick ifTrue: [ 30000 ] ifFalse: [ 300000 ]) tag: 1 op: o ])
		= ((quick ifTrue: [ 30000 ] ifFalse: [ 300000 ]) * ((quick ifTrue: [ 30000 ] ifFalse: [ 300000 ]) + 1) / 2) ].

out nextPutAll: 'info: '; nextPutAll: prims primCallbackInfo printString; lf.
out nextPutAll: 'RESULT '; print: passed; nextPutAll: ' passed '; print: failed; nextPutAll: ' failed'; lf; flush.
Smalltalk quitPrimitive
