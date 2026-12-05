"Load the ZstdPlugin of the VM, as the CI jobs do with the VMMaker image, which has no
zstd.st: this file compiles its own primitive methods.  Reads primitiveInfo and checks it
(protocol 1, 'ZstdPlugin 1.0', zstd 1.6.0 = 10600, the levels, the budget).  Prints

	ZstdPlugin 1.0 zstd 10600 workers <N> ok

(N: the most zstd workers a compressor may ask for, min(4, CPUs); 0 on Emscripten) and exits
0; else prints 'ZstdPlugin FAILED ...' or 'ZstdPlugin did not load' (which a grep of
'ZstdPlugin 1.0 zstd' does not match) and exits 1."

| lineEnd info ok line failure |
lineEnd := OSPlatform current lineEnding.
Object compile: 'zsInfo <primitive: ''primitiveInfo'' module: ''ZstdPlugin''> ^ nil' classified: 'probe'.

ok := false.
failure := ''.
info := nil zsInfo.
info ifNotNil: [
	(info isArray and: [ info size = 12 ]) ifFalse: [ failure := 'info ' , info printString ].
	failure isEmpty ifTrue: [
		(info first = 1 and: [ (info at: 2) = 'ZstdPlugin 1.0' and: [ (info at: 3) = 10600 ] ])
			ifFalse: [ failure := 'version ' , info printString ].
		((info at: 4) < 0 and: [ (info at: 5) = 22 and: [ (info at: 6) = 3 ] ])
			ifFalse: [ failure := failure , ' levels ' , info printString ].
		((info at: 7) between: 0 and: 4) ifFalse: [ failure := failure , ' workers ' , info printString ].
		((info at: 9) >= (256 * 1024 * 1024) and: [ (info at: 11) = (256 * 1024) ])
			ifFalse: [ failure := failure , ' limits ' , info printString ] ].
	ok := failure isEmpty ].
line := ok
	ifTrue: [ 'ZstdPlugin 1.0 zstd ' , (info at: 3) printString , ' workers ' , (info at: 7) printString , ' ok' ]
	ifFalse: [ info
		ifNil: [ 'ZstdPlugin did not load' ]
		ifNotNil: [ 'ZstdPlugin FAILED' , failure ] ].
Stdio stdout nextPutAll: line , lineEnd; flush.
Smalltalk exit: (ok ifTrue: [ 0 ] ifFalse: [ 1 ])
