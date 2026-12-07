"tests/prim/meta.st (run by tests/prim/run.sh): the meta primitives 118 (tryPrimitive:withArgs:) and
 218 (tryNamedPrimitiveIn:for:withArgs:).  Prints one line per check, 'meta: ok <check>' or
 'meta: FAIL <check> ...', and 'meta: done'."
| out check cls m args r big blockResult simulated |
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
out nextPutAll: 'meta: done'; lf; flush.
Smalltalk quitPrimitive
