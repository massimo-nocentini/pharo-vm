"tests/prim/meta.st (run by tests/prim/run.sh): the meta primitives 118 (tryPrimitive:withArgs:) and
 218 (tryNamedPrimitiveIn:for:withArgs:).  Prints one line per check, 'meta: ok <check>' or
 'meta: FAIL <check> ...', and 'meta: done'."
| out check cls m args r big blockResult simulated obj shared w fresh inner innerNew outer junk spray |
out := Stdio stdout.
check := [ :name :ok :detail |
	out nextPutAll: 'meta: '; nextPutAll: (ok ifTrue: [ 'ok ' ] ifFalse: [ 'FAIL ' ]); nextPutAll: name.
	ok ifFalse: [ out nextPutAll: ' '; nextPutAll: detail value ].
	out lf; flush ].
cls := (Object << #MetaPrimProbe) package: 'MetaPrimProbe'; install.
cls compile: 'dig: x <primitive: ''primDigitAdd'' module: ''LargeIntegers''> ^ #fallback'.
cls compile: 'try: primIndex withArgs: argumentArray <primitive: 118 error: code> ^ { code. argumentArray }'.
m := cls >> #dig:.

"118 runs 218, whose named primitive fails: the fallback of 118 gets its own argument array"
1 to: 3 do: [ :round |
	args := { m. nil. { nil } }.
	r := cls new try: 218 withArgs: args.
	check value: '118 runs a failing 218, round ', round printString, ': the fallback sees its own array'
		value: (r at: 2) == args
		value: [ 'got ', (r at: 2) printString ] ].
1 to: 2000 do: [ :i | cls new try: 218 withArgs: { m. nil. { nil } } ].
args := { m. nil. { nil } }.
r := cls new try: 218 withArgs: args.
check value: '118 runs a failing 218, jitted: the fallback sees its own array' value: (r at: 2) == args value: [ 'got ', (r at: 2) printString ].

"118 runs perform: (83), which activates the method and, in the Cog VM, leaves the C frame of 118
 for good, 10,000 times: 118 and 218 still run (the entries it leaves are dropped)"
1 to: 10000 do: [ :i | 3 tryPrimitive: 83 withArgs: #(#yourself) ].
r := 3 tryPrimitive: 1 withArgs: #(4).
check value: '118 after 10,000 performs through 118' value: r = 7 value: [ 'got ', r printString ].
args := { m. nil. { nil } }.
r := cls new try: 218 withArgs: args.
check value: '118 runs a failing 218 after 10,000 performs through 118' value: (r at: 2) == args value: [ 'got ', (r at: 2) printString ].

"118 runs 118 (and 218) directly"
r := 3 tryPrimitive: 118 withArgs: #(1 #(4)).
check value: '118 runs 118' value: r = 7 value: [ 'got ', r printString ].
args := { 118. { 218. { m. nil. { nil } } } }.
r := cls new try: 118 withArgs: args.
check value: '118 runs 118 runs a failing 218: the outer fallback sees its own array' value: (r at: 2) == args value: [ 'got ', (r at: 2) printString ].
big := 2 raisedTo: 100.
r := thisContext tryNamedPrimitiveIn: (cls >> #dig:) for: big withArgs: { big }.
check value: '218 runs a named primitive' value: r = (big + big) value: [ 'got ', r printString ].

"the debugger's simulation runs every primitive through 118 (and named ones through 218)"
blockResult := [ | a s | a := (1 to: 100) asArray collect: [ :x | x * x ]. s := 0. a do: [ :x | s := s + x ].
	{ s. (2 raisedTo: 80) + (3 raisedTo: 60). ('abc' , 'def') asSymbol. (Array new: 3) size. 7 \\ 3 } ].
simulated := Context runSimulated: blockResult.
check value: 'Context runSimulated: answers what the block answers' value: simulated = blockResult value value: [ simulated printString, ' vs ', blockResult value printString ].
"Activations of 118 that never return: perform: (83) run by 118 from machine code activates the
 method and leaves the C frame of 118 for good, and so does every later entry of machine code or of
 the executive.  Their entries go, all of them and only them (pharo-12-fixes 88264b094 guessed which
 were gone: a flat or nested 118 then failed with -15, the arrays stayed GC roots, and a live entry
 could be dropped and the dead ones resurrected as stale roots: SIGSEGV in the next full GC)."
cls compile: 'noop ^ #ok'.
cls compile: 'noop: a ^ a'.
cls compile: 'try118: p args: a <primitive: 118 error: ec> ^ { #FAILED. ec. a }'.
cls compile: 'try118Once: p args: a <primitive: 118 error: ec> ^ { #FAILED. ec. a }'.
cls compile: 'callOnceOn: target
	"sent once, so interpreted: the perform run by its 118 returns to that 118"
	^ target try118Once: 83 args: { #tryPrimitive:withArgs:. 130. #() }'.
obj := cls new.
1 to: 5 do: [ :i | obj tryPrimitive: 83 withArgs: { #noop } ].
1 tryPrimitive: 1 withArgs: #(2).
shared := Array new: 0.
1 to: 16 do: [ :i | obj tryPrimitive: 83 withArgs: { #noop:. shared } ].
r := [ obj tryPrimitive: 75 withArgs: shared ] on: Error do: [ :e | e messageText ].
check value: '118 after 16 performs through 118 whose last argument is its argument array'
	value: r = obj basicIdentityHash value: [ 'got ', r printString ].
w := WeakArray new: 15.
1 to: 15 do: [ :i | fresh := Array new: 1 withAll: #noop. w at: i put: fresh. obj tryPrimitive: 83 withArgs: fresh ].
fresh := nil.
Smalltalk garbageCollect.
check value: 'the argument arrays of 15 performs through 118 are garbage'
	value: (w count: [ :x | x isNil ]) >= 14 value: [ (w count: [ :x | x isNil ]) printString, ' of 15 collected' ].
r := obj try118: 118 args: { 75. Array new: 0 }.
check value: '118 runs 118 after 15 performs through 118' value: r = obj basicIdentityHash value: [ 'got ', r printString ].

"118 running perform: running 118, interpreted (the perform returns to the outer 118), after 15
 performs through 118, then a full GC on garbage that fills eden"
Smalltalk garbageCollect.
w := WeakArray new: 15.
1 to: 15 do: [ :i | fresh := Array new: 1 withAll: #noop. w at: i put: fresh. obj tryPrimitive: 83 withArgs: fresh ].
fresh := nil.
r := obj callOnceOn: obj.
check value: '118 runs perform: runs 118, interpreted, after 15 performs through 118' value: r isInteger value: [ 'got ', r printString ].
spray := [ junk := Array new: 200. 1 to: 200 do: [ :i | junk at: i put: (ByteArray new: 2048 withAll: 16rDD) ]. junk := nil ].
spray value.
Smalltalk garbageCollect.
check value: 'and a full GC then' value: true value: [ '' ].

"118 running 118 on a forwarded argument array (the inner one retries after following it), after 15
 performs through 118, then a full GC on garbage that fills eden"
inner := { 130. #() }.
Smalltalk garbageCollect.
innerNew := { 130. #() }.
outer := { 118. inner }.
inner becomeForward: innerNew.
w := WeakArray new: 15.
1 to: 15 do: [ :i | fresh := Array new: 1 withAll: #noop. w at: i put: fresh. obj tryPrimitive: 83 withArgs: fresh ].
fresh := nil.
r := obj try118: 118 args: outer.
check value: '118 runs 118 on a forwarded array after 15 performs through 118' value: r isInteger value: [ 'got ', r printString ].
spray value.
Smalltalk garbageCollect.
check value: 'and a full GC then' value: true value: [ '' ].
out nextPutAll: 'meta: done'; lf; flush.
Smalltalk quitPrimitive
