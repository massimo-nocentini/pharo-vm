"smoke.st - the external semaphore table on a real VM (decision D7 of Phase 2: the smoke test
of pharo-12-fixes kept as a regression test).  The image grows the table with primitive 49
(maxExternalSemaphoresSilently:) to 512, 1024 ... 65535 while 20 processes wait on Delays,
fills it with live external objects, and signals the last one through the C table
(signalSemaphoreWithIndex, called by sb_signal of sembench.c through the FFI on the VM thread):
each growth must take, each signal be delivered within 2 s, and indices out of range (0, -1,
one past the end, 2^32 + 1, which an int would wrap to 1) be refused without a delivery.  Then
it runs the image's SemaphoreTest, DelayTest, MutexTest and ProcessTest (those it has), and
with SEM_SMOKE_NETWORK=1 SocketStreamTest, SocketTest, ZnClientTest and ZnServerTest too.
Prints 'SMOKE table <before> -> <after>, <n> external objects: ok' and one 'TESTS <class>
<result>' line per class, and exits 0 when the table part is ok and no test failed or
erred; else 1.  Environment: SEM_LIB, the path of libsembench.so (run.sh builds it)."
| out delays sems before ok sb lib classes network |
out := Stdio stdout.
lib := OSEnvironment current at: 'SEM_LIB' ifAbsent: [ 'libsembench.so' ].
network := (OSEnvironment current at: 'SEM_SMOKE_NETWORK' ifAbsent: [ '0' ]) = '1'.
(Object << #SemSmoke) package: 'SemSmoke'; install.
sb := Smalltalk globals at: #SemSmoke.
sb class compile: 'sbSignal: i ^ self ffiCall: #(long sb_signal(long i)) library: ''', lib, ''''.
ok := true.
before := Smalltalk vm maxExternalSemaphores.
delays := (1 to: 20) collect: [ :k | [ 200 timesRepeat: [ (Delay forMilliseconds: k) wait ] ] forkAt: Processor userInterruptPriority ].
sems := OrderedCollection new.
#(512 1024 2048 4096 8192 16384 32768 65535) do: [ :n | | s idx got |
	Smalltalk vm maxExternalSemaphoresSilently: n.
	(Smalltalk vm parameterAt: 49) >= n ifFalse: [ ok := false. out nextPutAll: 'SMOKE grow to ', n printString, ' FAILED'; lf ].
	"fill the image's table with live external objects, and signal the last one through the C table"
	[ sems size < (n * 3 // 4 min: 5000) ] whileTrue: [ sems add: Semaphore new. Smalltalk registerExternalObject: sems last ].
	s := Semaphore new. idx := Smalltalk registerExternalObject: s.
	(sb sbSignal: idx) = 1 ifFalse: [ ok := false. out nextPutAll: 'SMOKE signal of ', idx printString, ' refused'; lf ].
	got := s waitTimeoutMilliseconds: 2000.
	got ifTrue: [ ok := false. out nextPutAll: 'SMOKE signal of ', idx printString, ' not delivered'; lf ].
	Smalltalk unregisterExternalObject: s ].
"out-of-range indices are refused and deliver nothing (the index is a C long)"
{ 0. -1. (Smalltalk vm parameterAt: 49) + 1. (1 bitShift: 32) + 1 } do: [ :i |
	(sb sbSignal: i) = 0 ifFalse: [ ok := false. out nextPutAll: 'SMOKE index ', i printString, ' accepted'; lf ] ].
delays do: [ :p | [ p isTerminated ] whileFalse: [ (Delay forMilliseconds: 50) wait ] ].
sems do: [ :s | Smalltalk unregisterExternalObject: s ].
out nextPutAll: 'SMOKE table ', before printString, ' -> ', (Smalltalk vm parameterAt: 49) printString, ', ', sems size printString, ' external objects: ', (ok ifTrue: [ 'ok' ] ifFalse: [ 'FAILED' ]); lf; flush.
classes := #(SemaphoreTest DelayTest MutexTest ProcessTest) , (network ifTrue: [ #(SocketStreamTest SocketTest ZnClientTest ZnServerTest) ] ifFalse: [ #() ]).
classes := classes select: [ :c | Smalltalk globals includesKey: c ].
classes do: [ :c | | r |
	r := (Smalltalk globals at: c) suite run.
	out nextPutAll: 'TESTS ', c, ' ', r printString; lf; flush.
	(r failures , r errors) do: [ :t | ok := false. out nextPutAll: '  not passed: ', t printString; lf; flush ] ].
Smalltalk exit: (ok ifTrue: [ 0 ] ifFalse: [ 1 ])
