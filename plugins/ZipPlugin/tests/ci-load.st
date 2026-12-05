"Load the ZipPlugin of the VM, as the CI jobs do with the VMMaker image (a Pharo 14, whose
Compression package calls the plugin): this file compiles its own primitive methods too.  Checks
known answers:
- primitiveUpdateGZipCrc32: the CRC-32 of '123456789', 16rCBF43926 (its check value);
- primitiveUpdateAdler32: the Adler-32 of '123456789', 16r091E01DE;
- a GZipWriteStream / GZipReadStream round trip of 40381 bytes (the squares of 1 to 5000), which
  goes through primitiveDeflateBlock, primitiveDeflateUpdateHashTable, primitiveZipSendBlock and
  primitiveInflateDecompressBlock;
- Smalltalk vm listLoadedModules has the ZipPlugin then.
Prints

	ZipPlugin native ok

and exits 0; else prints 'ZipPlugin FAILED ...' or 'ZipPlugin did not load' (which the jobs'
grep of 'ZipPlugin native' does not match) and exits 1."

| lineEnd fail digits crc adler data gz |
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

data := (String new: 40381 streamContents: [ :s | 1 to: 5000 do: [ :i | s print: i * i; space ] ]) asByteArray.
gz := ByteArray new: 1000 streamContents: [ :s | (GZipWriteStream on: s) nextPutAll: data; close ].
(gz size < data size and: [ (GZipReadStream on: gz) upToEnd asByteArray = data ])
	ifFalse: [ fail value: 'the gzip round trip of ' , data size printString , ' bytes' ].
(Smalltalk vm listLoadedModules anySatisfy: [ :each | each beginsWith: 'ZipPlugin' ])
	ifFalse: [ fail value: 'not in listLoadedModules: ' , Smalltalk vm listLoadedModules printString ].

Stdio stdout nextPutAll: 'ZipPlugin native ok'; nextPutAll: lineEnd; flush.
Smalltalk snapshot: false andQuit: true.
