"zip-overrides.st - file-in of the VM-Plugins-Primitives-Overrides methods of the ZipPlugin (generated from the Tonel files by tonel2st.py)"!

!FastInflateStream methodsFor: '*VM-Plugins-Primitives-Overrides'!
decompressBlock: llTable with: dTable
	"Process the compressed data in the block.
	llTable is the huffman table for literal/length codes
	and dTable is the huffman table for distance codes."

	"Override of Pharo's method (VM-Plugins-Primitives-Overrides): the primitive of the ZipPlugin, which Pharo 12 to 14 call here and Pharo 15 no longer does. The code after it is Pharo's, the same in Pharo 12 to 15; it runs when the VM has no ZipPlugin, and when the primitive fails: on data it would not decode the same way (corrupt or truncated), where it raises its error"

	<primitive: 'primitiveInflateDecompressBlock' module: 'ZipPlugin'>
	| value extra length distance oldPos oldBits oldBitPos |
	[readLimit < collection size and:[sourcePos <= sourceLimit]] whileTrue:[
		"Back up stuff if we're running out of space"
		oldBits := bitBuf.
		oldBitPos := bitPos.
		oldPos := sourcePos.
		value := self decodeValueFrom: llTable.
		value < 256 ifTrue:[ "A literal"
			collection byteAt: (readLimit := readLimit + 1) put: value.
		] ifFalse:["length/distance or end of block"
			value = 256 ifTrue:["End of block"
				state := state bitAnd: StateNoMoreData.
				^self].
			"Compute the actual length value (including possible extra bits)"
			extra := (value bitShift: -16) - 1.
			length := value bitAnd: 16rFFFF.
			extra > 0 ifTrue:[length := length + (self nextBits: extra)].
			"Compute the distance value"
			value := self decodeValueFrom: dTable.
			extra := (value bitShift: -16).
			distance := value bitAnd: 16rFFFF.
			extra > 0 ifTrue:[distance := distance + (self nextBits: extra)].
			(readLimit + length >= collection size) ifTrue:[
				bitBuf := oldBits.
				bitPos := oldBitPos.
				sourcePos := oldPos.
				^self].
			collection
					replaceFrom: readLimit+1
					to: readLimit + length
					with: collection
					startingAt: readLimit - distance + 1.
			readLimit := readLimit + length.
		].
	]! !

!CRC class methodsFor: '*VM-Plugins-Primitives-Overrides'!
update: oldCrc from: start to: stop in: aCollection
	"Override of Pharo's method (VM-Plugins-Primitives-Overrides): the CRC-32 of the ZipPlugin, which Pharo 12 to 14 call here and Pharo 15 no longer does. The code after it is Pharo's, the same in Pharo 12 to 15; it runs when the VM has no ZipPlugin, and when the primitive fails (an empty range, a CRC of more than 32 bits, a collection that is not of bytes)"

	<primitive: 'primitiveUpdateGZipCrc32' module: 'ZipPlugin'>
	| newCrc |
	newCrc := oldCrc.
	start to: stop do: [ :i |
		newCrc := (self crc32Table at: ((newCrc bitXor: (aCollection byteAt: i))
				bitAnd: 255) + 1) bitXor: (newCrc bitShift: -8) ].
	^newCrc! !

!Adler32 class methodsFor: '*VM-Plugins-Primitives-Overrides'!
update: adler from: start to: stop in: aCollection
	"Update crc using the Adler32 checksum technique from RFC1950"
"
        unsigned long s1 = adler & 0xffff;
        unsigned long s2 = (adler >> 16) & 0xffff;
        int n;

        for (n = 0; n < len; n++) {
          s1 = (s1 + buf[n]) % BASE;
          s2 = (s2 + s1)     % BASE;
        }
        return (s2 << 16) + s1;
"

	"Override of Pharo's method (VM-Plugins-Primitives-Overrides): the Adler-32 of the ZipPlugin, which Pharo 12 to 14 call here and Pharo 15 no longer does. The code after it is Pharo's, the same in Pharo 12 to 15; it runs when the VM has no ZipPlugin, and when the primitive fails (an empty range, a sum of more than 32 bits, a collection that is not of bytes)"

	<primitive: 'primitiveUpdateAdler32' module: 'ZipPlugin'>
	| s1 s2 |
	s1 := adler bitAnd: 16rFFFF.
	s2 := (adler bitShift: -16) bitAnd: 16rFFFF.
	start to: stop do: [ :n | | b |
		b := aCollection byteAt: n.
		s1 := (s1 + b) \\ 65521.
		s2 := (s2 + s1) \\ 65521. ].
	^(s2 bitShift: 16) + s1! !

!ZipWriteStream methodsFor: '*VM-Plugins-Primitives-Overrides'!
deflateBlock: lastIndex chainLength: chainLength goodMatch: goodMatch
	"^DeflatePlugin doPrimitive:#primitiveDeflateBlock"

	"Override of Pharo's method (VM-Plugins-Primitives-Overrides): the deflate of the ZipPlugin, which Pharo 12 to 14 call from this method and Pharo 15 no longer has. It writes the literals, distances and frequencies of the receiver as DeflateStream>>#deflateBlock:chainLength:goodMatch: and the encodeLiteral: and encodeMatch:distance: of ZipWriteStream do, for every compression level. That code runs when the VM has no ZipPlugin, and when the primitive fails, before it has changed anything"

	<primitive: 'primitiveDeflateBlock' module: 'ZipPlugin'>
	^super deflateBlock: lastIndex chainLength: chainLength goodMatch: goodMatch! !

!DeflateStream methodsFor: '*VM-Plugins-Primitives-Overrides'!
updateHashTable: table delta: delta
	"Override of Pharo's method (VM-Plugins-Primitives-Overrides): the primitive of the ZipPlugin, which Pharo 12 to 14 call here and Pharo 15 no longer does. The code after it is Pharo's, the same in Pharo 12 to 15; it runs when the VM has no ZipPlugin, and when the primitive fails (a table that is not a WordArray, a negative delta, a read-only table)"

	<primitive: 'primitiveDeflateUpdateHashTable' module: 'ZipPlugin'>
	| pos |
	1 to: table size do:[:i|
		"Discard entries that are out of range"
		(pos := table at: i) >= delta
			ifTrue:[table at: i put: pos - delta]
			ifFalse:[table at: i put: 0]]! !

!ZipEncoder methodsFor: '*VM-Plugins-Primitives-Overrides'!
privateSendBlock: literalStream with: distanceStream with: litTree with: distTree
	"Send the current block using the encodings from the given literal/length and distance tree"

	"Override of Pharo's method (VM-Plugins-Primitives-Overrides): the block encoder of the ZipPlugin, which Pharo 12 to 14 call here and Pharo 15 no longer does. The primitive stops when the receiver's buffer is full, and sendBlock:with:with:with: calls it again after commit. The code after it is Pharo's, the same in Pharo 12 to 15; it runs when the VM has no ZipPlugin, and when the primitive fails"

	<primitive: 'primitiveZipSendBlock' module: 'ZipPlugin'>
	| lit dist code extra sum |
	sum := 0.
	[ lit := literalStream next.
	  dist := distanceStream next.
	  lit isNil ] whileFalse:[
		dist = 0 ifTrue:["lit is a literal"
			sum := sum + 1.
			self nextBits: (litTree bitLengthAt: lit)
				put: (litTree codeAt: lit).
		] ifFalse:["lit is match length"
			sum := sum + lit + MinMatch.
			code := (MatchLengthCodes at: lit + 1).
			self nextBits: (litTree bitLengthAt: code)
				put: (litTree codeAt: code).
			extra := ExtraLengthBits at: code-NumLiterals.
			extra = 0 ifFalse:[
				lit := lit - (BaseLength at: code-NumLiterals).
				self nextBits: extra put: lit.
			].
			dist := dist - 1.
			code := dist < 256
				ifTrue:[ DistanceCodes at: dist + 1]
				ifFalse:[ DistanceCodes at: 257 + (dist bitShift: -7) ].
			"self assert:[code < MaxDistCodes]."
			self nextBits: (distTree bitLengthAt: code)
				put: (distTree codeAt: code).
			extra := ExtraDistanceBits at: code+1.
			extra = 0 ifFalse:[
				dist := dist - (BaseDistance at: code+1).
				self nextBits: extra put: dist.
			].
		].
	].
	^sum! !
