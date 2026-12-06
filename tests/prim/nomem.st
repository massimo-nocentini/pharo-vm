"tests/prim/nomem.st (run by tests/prim/run.sh): a jitted method whose named primitive fails with
 PrimErrNoMemory.  The VM retries the primitive after a scavenge and then after a full GC, which
 move the young method, and CoInterpreter>>#ceActivateFailingPrimitiveMethod: then activates the
 method's fallback code.  Each round compiles a fresh (young) method, calls it 50 times with false
 (the primitive answers 42; the method gets jitted), then once with true.  Prints one line per
 failed round and a summary line."
| out cls ok rounds |
out := Stdio stdout.
cls := (Object << #NoMemProbe) package: 'NoMemProbe'; install.
cls class compile: 'calls <primitive: ''primitiveCalls'' module: ''NoMemProbePlugin''> ^ -1'.
ok := 0. rounds := 20.
1 to: rounds do: [ :round | | sel before r |
	sel := ('probe', round printString, ':') asSymbol.
	cls compile: sel, ' flag <primitive: ''primitiveNoMemoryIf'' module: ''NoMemProbePlugin''> ^ #fallback'.
	1 to: 50 do: [ :i | (cls new perform: sel with: false) = 42 ifFalse: [ out nextPutAll: 'round ', round printString, ': no 42'; lf ] ].
	before := cls calls.
	r := cls new perform: sel with: true.
	(r == #fallback and: [ cls calls - before = 3 ]) ifTrue: [ ok := ok + 1 ]
		ifFalse: [ out nextPutAll: 'round ', round printString, ' answered ', r printString, ' after ', (cls calls - before) printString, ' calls'; lf ] ].
out nextPutAll: 'nomem: fallback after 3 calls (first, after the scavenge, after the full GC): ', ok printString, ' of ', rounds printString; lf.
out flush.
Smalltalk quitPrimitive
