"Unload the ZstdPlugin while zstd's own workers compress (Linux, the native VM; critique finding
15).  Compiles its own primitive methods.  Reads the names of the VM's threads
(/proc/self/task/*/comm) before the plugin is loaded, starts a level-19 compressor with 4 zstd
workers (min(4, CPUs)) fed 6 MiB as 6 jobs, reads the names while they run, then
`Smalltalk vm unloadModule: 'ZstdPlugin'` (shutdownModule: the jobs cancelled, the streams freed,
zstd's thread pool freed, which joins its threads) and reads them again: the threads named like
the VM thread (zstd's threads take its name) must be as many as before the load, the pool's
threads (pharo-async-N) stay, and libZstdPlugin is no longer in /proc/self/maps; the jobs' ids
answer not found.  Then the plugin loads again (a synchronous round trip).  Prints

	ZstdPlugin unload ok (<details>)

and exits 0; else 'ZstdPlugin unload FAILED ...' and exits 1."

| lineEnd names vmName before during after asyncDuring asyncAfter data h ids states ok failure line mapped info compressed n back |
lineEnd := OSPlatform current lineEnding.
Object compile: 'zsInfo <primitive: ''primitiveInfo'' module: ''ZstdPlugin''> ^ nil' classified: 'probe'.
Object compile: 'zsCompressor: l workers: w checksum: c pledged: p
	<primitive: ''primitiveCompressorNew'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsSubmit: h input: s from: a to: b end: e key: k
	<primitive: ''primitiveStreamSubmit'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsCompress: s from: a to: b level: l into: d
	<primitive: ''primitiveCompress'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'zsDecompress: s from: a to: b into: d
	<primitive: ''primitiveDecompress'' module: ''ZstdPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ajState: id into: a
	<primitive: ''primitiveState'' module: ''AsyncJobsPlugin'' error: ec> ^ ec' classified: 'probe'.

"the names of the threads, as a Bag"
names := [ | bag |
	bag := Bag new.
	('/proc/self/task' asFileReference children) do: [ :task |
		[ bag add: ((task / 'comm') contents trimBoth) ] on: Error do: [ :e | "a thread that ended" ] ].
	bag ].
mapped := [ ('/proc/self/maps' asFileReference contents) includesSubstring: 'libZstdPlugin' ].
ok := false.
failure := ''.
[
vmName := ('/proc/self/comm' asFileReference contents) trimBoth.
before := names value occurrencesOf: vmName.
info := nil zsInfo.
info ifNil: [ failure := ' the plugin did not load' ].
data := ByteArray new: 1024 * 1024.
1 to: data size do: [ :i | data at: i put: (i * 2654435761 bitShift: -13) \\ 256 ].
h := nil zsCompressor: 19 workers: ((info at: 7) min: 4) checksum: true pledged: -1.
ids := (1 to: 6) collect: [ :k | nil zsSubmit: h input: data from: 1 to: data size end: k = 6 key: k ].
(ids allSatisfy: [ :id | id isInteger and: [ id > 0 ] ]) ifFalse: [ failure := failure , ' submit ' , ids printString ].
(Delay forMilliseconds: 300) wait.
during := names value occurrencesOf: vmName.
asyncDuring := (names value select: [ :each | each beginsWith: 'pharo-async-' ]) size.
(mapped value) ifFalse: [ failure := failure , ' not mapped while loaded' ].
Smalltalk vm unloadModule: 'ZstdPlugin'.
(Delay forMilliseconds: 300) wait.
after := names value occurrencesOf: vmName.
asyncAfter := (names value select: [ :each | each beginsWith: 'pharo-async-' ]) size.
states := ids collect: [ :id | nil ajState: id into: (Array new: 2) ].
((info at: 7) > 0 and: [ during <= before ]) ifTrue: [ failure := failure , ' no zstd thread while compressing' ].
after = before ifFalse: [ failure := failure , ' threads named ' , vmName , ' before/during/after ' , { before. during. after } printString ].
asyncAfter = asyncDuring ifFalse: [ failure := failure , ' pool threads ' , { asyncDuring. asyncAfter } printString ].
mapped value ifTrue: [ failure := failure , ' still mapped' ].
"the plugin again"
compressed := ByteArray new: 2 * data size.
n := nil zsCompress: data from: 1 to: 200000 level: 3 into: compressed.
back := ByteArray new: 200000.
((nil zsDecompress: compressed from: 1 to: n into: back) = 200000 and: [ back = (data copyFrom: 1 to: 200000) ])
	ifFalse: [ failure := failure , ' reload' ].
ok := failure isEmpty ]
	on: Error
	do: [ :error | failure := failure , ' ' , error description ].
line := ok
	ifTrue: [ 'ZstdPlugin unload ok (workers ' , ((info at: 7) min: 4) printString , '; threads named ' , vmName , ': '
		, before printString , ' before the load, ' , during printString , ' while zstd compresses, ' , after printString
		, ' after the unload; pharo-async-*: ' , asyncDuring printString , ', then ' , asyncAfter printString
		, '; job states after the unload ' , states printString , ')' ]
	ifFalse: [ 'ZstdPlugin unload FAILED' , failure ].
Stdio stdout nextPutAll: line , lineEnd; flush.
Smalltalk exit: (ok ifTrue: [ 0 ] ifFalse: [ 1 ])
