"Load the ZstdPlugin of the VM, as the CI jobs do with the VMMaker image, which has no
zstd.st: this file compiles its own primitive methods (and those of the AsyncJobsPlugin it
needs).  Checks primitiveInfo (protocol 1, 'ZstdPlugin 1.0', zstd 1.6.0 = 10600, the levels,
the limits), a synchronous round trip of 100,000 bytes at level 3 (and the declared content
size), then a streamed one: a compressor (with min(2, max workers) zstd workers) fed three
chunks as three jobs of its lane, its output taken, a decompressor with a cap fed that output
in two jobs, its output taken and compared; then a decompressor whose cap is one byte too small
fails its job with -2001 (the plugin's output limit), whose name primitiveErrorName answers;
the jobs are waited for by polling primitiveState (no external semaphore), and discarded.
Prints

	ZstdPlugin 1.0 zstd 10600 workers <N> ok

(N: the most zstd workers a compressor may ask for, min(4, CPUs); 0 on Emscripten) and exits
0; else prints 'ZstdPlugin FAILED ...' or 'ZstdPlugin did not load' (which a grep of
'ZstdPlugin 1.0 zstd' does not match) and exits 1."

| lineEnd info ok line failure data compressed n back c d ids waitFor taken handle bad |
lineEnd := OSPlatform current lineEnding.
Object compile: 'zsInfo <primitive: ''primitiveInfo'' module: ''ZstdPlugin''> ^ nil' classified: 'probe'.
Object compile: 'zsBound: n <primitive: ''primitiveCompressBound'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsCompress: s from: a to: b level: l into: d
	<primitive: ''primitiveCompress'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsDecompress: s from: a to: b into: d
	<primitive: ''primitiveDecompress'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsContentSize: s from: a to: b
	<primitive: ''primitiveContentSize'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsCompressor: l workers: w checksum: c pledged: p
	<primitive: ''primitiveCompressorNew'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsDecompressor: m window: w
	<primitive: ''primitiveDecompressorNew'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsSubmit: h input: s from: a to: b end: e key: k
	<primitive: ''primitiveStreamSubmit'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsOutputSize: h <primitive: ''primitiveStreamOutputSize'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsTake: h into: d at: i
	<primitive: ''primitiveStreamTake'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsFree: h <primitive: ''primitiveStreamFree'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsErrorName: c <primitive: ''primitiveErrorName'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajState: id into: a
	<primitive: ''primitiveState'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajDiscard: id
	<primitive: ''primitiveDiscard'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.

ok := false.
failure := ''.
"the state (2 done, 3 failed, 4 cancelled) and the value of a job, once it ended (10 s at most)"
waitFor := [ :id | | deadline values state |
	values := Array new: 2.
	deadline := Time millisecondClockValue + 10000.
	[ state := nil ajState: id into: values.
	  (state isInteger and: [ state < 2 ]) and: [ Time millisecondClockValue < deadline ] ]
		whileTrue: [ (Delay forMilliseconds: 1) wait ].
	nil ajDiscard: id.
	{ state. values first } ].
"everything a stream made"
taken := [ :h | | out |
	out := ByteArray new: (nil zsOutputSize: h).
	(nil zsTake: h into: out at: 1) = out size ifFalse: [ failure := failure , ' take' ].
	out ].
info := nil zsInfo.
info ifNotNil: [
	[
	(info isArray and: [ info size = 12 ]) ifFalse: [ failure := 'info ' , info printString ].
	failure isEmpty ifTrue: [
		(info first = 1 and: [ (info at: 2) = 'ZstdPlugin 1.0' and: [ (info at: 3) = 10600 ] ])
			ifFalse: [ failure := 'version ' , info printString ].
		((info at: 4) < 0 and: [ (info at: 5) = 22 and: [ (info at: 6) = 3 ] ])
			ifFalse: [ failure := failure , ' levels ' , info printString ].
		((info at: 7) between: 0 and: 4) ifFalse: [ failure := failure , ' workers ' , info printString ].
		((info at: 9) >= (256 * 1024 * 1024) and: [ (info at: 11) = (256 * 1024) ])
			ifFalse: [ failure := failure , ' limits ' , info printString ] ].
	"100,000 bytes of text that compresses about 5 times"
	data := ByteArray new: 100000.
	1 to: data size do: [ :i | data at: i put: (#(97 98 99 32 100 101 10 120) at: (i * i \\ 7919) \\ 8 + 1) ].
	"synchronous"
	compressed := ByteArray new: (nil zsBound: data size).
	n := nil zsCompress: data from: 1 to: data size level: 3 into: compressed.
	(n isInteger and: [ n > 0 and: [ n < data size ] ]) ifFalse: [ failure := failure , ' compress ' , n printString ].
	(nil zsContentSize: compressed from: 1 to: n) = data size ifFalse: [ failure := failure , ' content size' ].
	back := ByteArray new: data size.
	(nil zsDecompress: compressed from: 1 to: n into: back) = data size ifFalse: [ failure := failure , ' decompress' ].
	back = data ifFalse: [ failure := failure , ' round trip' ].
	(nil zsDecompress: compressed from: 1 to: n into: (ByteArray new: data size - 1)) = -2001
		ifFalse: [ failure := failure , ' small destination' ].
	"streamed: three jobs in the compressor's lane, then two in the decompressor's"
	c := nil zsCompressor: 3 workers: ((info at: 7) min: 2) checksum: true pledged: -1.
	c isInteger ifFalse: [ failure := failure , ' compressor ' , c printString ].
	ids := {
		nil zsSubmit: c input: data from: 1 to: 30000 end: false key: 1.
		nil zsSubmit: c input: data from: 30001 to: 70000 end: false key: 2.
		nil zsSubmit: c input: data from: 70001 to: data size end: true key: 3 }.
	(ids collect: [ :id | (waitFor value: id) first ]) = #(2 2 2) ifFalse: [ failure := failure , ' compress jobs' ].
	compressed := taken value: c.
	(nil zsFree: c) == true ifFalse: [ failure := failure , ' free' ].
	(nil zsFree: c) = #'not found' ifFalse: [ failure := failure , ' second free' ].
	d := nil zsDecompressor: data size window: 0.
	d isInteger ifFalse: [ failure := failure , ' decompressor ' , d printString ].
	ids := {
		nil zsSubmit: d input: compressed from: 1 to: compressed size // 2 end: false key: 4.
		nil zsSubmit: d input: compressed from: compressed size // 2 + 1 to: compressed size end: true key: 5 }.
	(ids collect: [ :id | waitFor value: id ]) last = { 2. data size } ifFalse: [ failure := failure , ' decompress jobs' ].
	(taken value: d) = data ifFalse: [ failure := failure , ' streamed round trip' ].
	nil zsFree: d.
	"a cap one byte too small"
	d := nil zsDecompressor: data size - 1 window: 0.
	bad := waitFor value: (nil zsSubmit: d input: compressed from: 1 to: compressed size end: true key: 6).
	bad = #(3 -2001) ifFalse: [ failure := failure , ' cap ' , bad printString ].
	(nil zsErrorName: -2001) = 'the decompressed data is larger than the limit' ifFalse: [ failure := failure , ' error name' ].
	nil zsFree: d.
	ok := failure isEmpty ]
		on: Error
		do: [ :error | failure := failure , ' ' , error description ] ].
line := ok
	ifTrue: [ 'ZstdPlugin 1.0 zstd ' , (info at: 3) printString , ' workers ' , (info at: 7) printString , ' ok' ]
	ifFalse: [ info
		ifNil: [ 'ZstdPlugin did not load' ]
		ifNotNil: [ 'ZstdPlugin FAILED' , failure ] ].
Stdio stdout nextPutAll: line , lineEnd; flush.
Smalltalk exit: (ok ifTrue: [ 0 ] ifFalse: [ 1 ])
