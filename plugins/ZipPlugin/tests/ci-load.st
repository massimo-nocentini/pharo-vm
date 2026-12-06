"Load the ZipPlugin of the VM, as the CI jobs do with the VMMaker image (a Pharo 14, whose
Compression package calls the plugin): this file compiles its own primitive methods too.  Checks
known answers:
- primitiveUpdateGZipCrc32: the CRC-32 of '123456789', 16rCBF43926 (its check value);
- primitiveUpdateAdler32: the Adler-32 of '123456789', 16r091E01DE;
- a gzip round trip of 129270 bytes (the squares of 1 to 15000) through subclasses of
  GZipWriteStream, ZipEncoder and GZipReadStream whose methods of primitiveDeflateBlock,
  primitiveDeflateUpdateHashTable, primitiveZipSendBlock and primitiveInflateDecompressBlock count
  their calls and their primitive's failures (each then runs Pharo's code, as Pharo's methods do):
  each primitive must have been called and never failed, so that a plugin whose deflate or
  inflate fails (Pharo's Smalltalk code would still give the right bytes) is not taken for a
  native one;
- Smalltalk vm listLoadedModules has the ZipPlugin then.
Prints

	ZipPlugin native ok

and exits 0; else prints 'ZipPlugin FAILED ...' or 'ZipPlugin did not load' (which the jobs'
grep of 'ZipPlugin native' does not match) and exits 1.  Nothing is saved."

| lineEnd fail digits crc adler data gz back counts writer encoder reader |
lineEnd := OSPlatform current lineEnding.
Object compile: 'zipCiCrc: crc from: start to: stop in: aCollection <primitive: ''primitiveUpdateGZipCrc32'' module: ''ZipPlugin''> ^ nil' classified: 'probe'.
Object compile: 'zipCiAdler: adler from: start to: stop in: aCollection <primitive: ''primitiveUpdateAdler32'' module: ''ZipPlugin''> ^ nil' classified: 'probe'.

fail := [ :message |
	Stdio stdout nextPutAll: 'ZipPlugin FAILED '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].

digits := '123456789' asByteArray.
crc := nil zipCiCrc: 16rFFFFFFFF from: 1 to: digits size in: digits.
crc ifNil: [
	Stdio stdout nextPutAll: 'ZipPlugin did not load'; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
(crc bitXor: 16rFFFFFFFF) = 16rCBF43926
	ifFalse: [ fail value: 'primitiveUpdateGZipCrc32: ' , (crc bitXor: 16rFFFFFFFF) printString ].
adler := nil zipCiAdler: 1 from: 1 to: digits size in: digits.
adler = 16r091E01DE
	ifFalse: [ fail value: 'primitiveUpdateAdler32: ' , adler printString ].

"The probes of the deflate and inflate primitives: a wrapper counts the calls, the method of the
primitive counts its failures and runs Pharo's code"
counts := Dictionary new.
Smalltalk globals at: #ZipCiCounts put: counts.
"(the classes are named only in the methods compiled below: this file is compiled as one doit)"
writer := (GZipWriteStream << #ZipCiWriteStream) package: 'ZipCi-Probes'; install.
encoder := (ZipEncoder << #ZipCiEncoder) package: 'ZipCi-Probes'; install.
reader := (GZipReadStream << #ZipCiReadStream) package: 'ZipCi-Probes'; install.
{
	writer -> #( 'deflateBlock: a chainLength: b goodMatch: c' 'deflateBlock: a chainLength: b goodMatch: c' 'primitiveDeflateBlock' '' ).
	writer -> #( 'updateHashTable: a delta: b' 'updateHashTable: a delta: b' 'primitiveDeflateUpdateHashTable' '' ).
	"(primitiveZipSendBlock reads the length codes from the literals of its method, which Pharo's
	privateSendBlock:with:with:with: has: the probe's must name MatchLengthCodes too)"
	encoder -> #( 'privateSendBlock: a with: b with: c with: d' 'privateSendBlock: a with: b with: c with: d' 'primitiveZipSendBlock' ' ZipCiCounts at: #codes put: MatchLengthCodes size.' ).
	reader -> #( 'decompressBlock: a with: b' 'decompressBlock: a with: b' 'primitiveInflateDecompressBlock' '' ) } do: [ :each |
	| pattern name probe |
	pattern := each value first.
	name := each value third.
	probe := 'zipCi' , pattern.
	each key compile: pattern , ' ZipCiCounts at: #' , name , ' put: (ZipCiCounts at: #' , name , ' ifAbsent: [ 0 ]) + 1. ^ self zipCi' , pattern
		classified: 'probe'.
	each key compile: probe , ' <primitive: ''' , name , ''' module: ''ZipPlugin''> ZipCiCounts at: #' , name , 'Failed put: (ZipCiCounts at: #' , name , 'Failed ifAbsent: [ 0 ]) + 1.' , each value fourth , ' ^ super ' , each value second
		classified: 'probe' ].
"the encoder that ZipWriteStream>>#on: makes, of the probe class (no instance variable of its own)"
writer compile: 'on: aCollectionOrStream super on: aCollectionOrStream. encoder primitiveChangeClassTo: ZipCiEncoder basicNew' classified: 'probe'.

data := (String new: 129270 streamContents: [ :s | 1 to: 15000 do: [ :i | s print: i * i; space ] ]) asByteArray.
gz := ByteArray new: 1000 streamContents: [ :s | (writer on: s) nextPutAll: data; close ].
back := (reader on: gz) upToEnd asByteArray.
(gz size < data size and: [ back = data ])
	ifFalse: [ fail value: 'the gzip round trip of ' , data size printString , ' bytes' ].
#( #primitiveDeflateBlock #primitiveDeflateUpdateHashTable #primitiveZipSendBlock #primitiveInflateDecompressBlock ) do: [ :name |
	(counts at: name ifAbsent: [ 0 ]) > 0
		ifFalse: [ fail value: name , ' was not called by the round trip' ].
	(counts at: (name , 'Failed') asSymbol ifAbsent: [ 0 ]) = 0
		ifFalse: [ fail value: name , ' failed ' , (counts at: (name , 'Failed') asSymbol) printString , ' of ' , (counts at: name) printString , ' calls' ] ].
(Smalltalk vm listLoadedModules anySatisfy: [ :each | each beginsWith: 'ZipPlugin' ])
	ifFalse: [ fail value: 'not in listLoadedModules: ' , Smalltalk vm listLoadedModules printString ].

Stdio stdout nextPutAll: 'ZipPlugin native ok ('; print: (counts associations sort: [ :a :b | a key <= b key ]); nextPutAll: ')'; nextPutAll: lineEnd; flush.
Smalltalk snapshot: false andQuit: true.
