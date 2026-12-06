"
This adds Zip deflating support.
InflatePlugin should not be translated but this subclass should since it is incorporated within that class's translation process

The primitives answer what the Smalltalk code of the methods that call them answers (the same bytes
out of ZipWriteStream, the same CRC-32 and Adler-32), and they never read or write outside their
objects. Each primitive checks the variables of its receiver and arguments before it changes anything,
and fails on what that Smalltalk code would not do the same way, which then runs instead.

The layout of the receivers is found from their classes: WriteStream (the first class up the chain
with fewer than 7 instance variables), then DeflateStream or ZipEncoder below it. DeflateStream has
9 instance variables in Pharo 12 to 14 and 10 in Pharo 15, which added level after blockStart; the
variables of ZipWriteStream (literals, distances, literalFreq, distanceFreq, litCount, matchCount)
come right after those of DeflateStream.
"
Class {
	#name : 'DeflatePlugin',
	#superclass : 'InflatePlugin',
	#instVars : [
		'zipHashHead',
		'zipHashTail',
		'zipHashValue',
		'zipBlockPos',
		'zipLiterals',
		'zipDistances',
		'zipLiteralFreq',
		'zipDistanceFreq',
		'zipLiteralCount',
		'zipLiteralSize',
		'zipMatchCount',
		'zipMatchLengthCodes',
		'zipDistanceCodes',
		'zipCrcTable',
		'zipExtraLengthBits',
		'zipExtraDistanceBits',
		'zipBaseLength',
		'zipBaseDistance',
		'writeStreamInstSize',
		'deflateStreamInstSize'
	],
	#classVars : [
		'DeflateHashBits',
		'DeflateHashMask',
		'DeflateHashShift',
		'DeflateHashTableSize',
		'DeflateMaxDistance',
		'DeflateMaxDistanceCodes',
		'DeflateMaxLiteralCodes',
		'DeflateMaxMatch',
		'DeflateMinMatch',
		'DeflateWindowMask',
		'DeflateWindowSize'
	],
	#category : 'VMMaker-Plugins',
	#package : 'VMMaker',
	#tag : 'Plugins'
}

{ #category : 'translation' }
DeflatePlugin class >> crc32Table [
	"The 256 entries of the table of CRC-32 (gzip, PNG and zip: the polynomial 16r04C11DB7,
	 bits reflected, 16rEDB88320), computed here so that the translation does not depend
	 on a class of the image that runs it (GZipWriteStream class>>#crcTable is gone)"
	^(0 to: 255) collect: [:n | | c |
		c := n.
		8 timesRepeat:
			[c := (c bitAnd: 1) = 1
				ifTrue: [16rEDB88320 bitXor: (c bitShift: -1)]
				ifFalse: [c bitShift: -1]].
		c]
]

{ #category : 'translation' }
DeflatePlugin class >> declareCVarsIn: cg [
	super declareCVarsIn: cg. "Required since we share some instVars"
	cg var: #zipHashHead type: #'unsigned int*'.
	cg var: #zipHashTail type: #'unsigned int*'.
	cg var: #zipLiterals type: #'unsigned char*'.
	cg var: #zipDistances type: #'unsigned int*'.
	cg var: #zipLiteralFreq type: #'unsigned int*'.
	cg var: #zipDistanceFreq type: #'unsigned int*'.
	cg var: #zipMatchLengthCodes type: #'unsigned int' array: ZipWriteStream matchLengthCodes.
	cg var: #zipDistanceCodes type: #'unsigned int' array: ZipWriteStream distanceCodes.
	cg var: #zipCrcTable type: #'unsigned int' array: self crc32Table.
	cg var: #zipExtraLengthBits type: #'unsigned int' array: ZipWriteStream extraLengthBits.
	cg var: #zipExtraDistanceBits type: #'unsigned int' array: ZipWriteStream extraDistanceBits.
	cg var: #zipBaseLength type: #'unsigned int' array: ZipWriteStream baseLength.
	cg var: #zipBaseDistance type: #'unsigned int' array: ZipWriteStream baseDistance
]

{ #category : 'class initialization' }
DeflatePlugin class >> initialize [
	"DeflatePlugin initialize"
	DeflateWindowSize := 16r8000.
	DeflateWindowMask := DeflateWindowSize - 1.
	DeflateMinMatch := 3.
	DeflateMaxMatch := 258.
	DeflateMaxDistance := DeflateWindowSize.
	DeflateHashBits := 15.
	DeflateHashTableSize := 1 << DeflateHashBits.
	DeflateHashMask := DeflateHashTableSize - 1.
	DeflateHashShift := (DeflateHashBits + DeflateMinMatch - 1) // DeflateMinMatch.
	DeflateMaxLiteralCodes := ZipWriteStream maxLiteralCodes.
	DeflateMaxDistanceCodes := ZipWriteStream maxDistanceCodes.
]

{ #category : 'deflating' }
DeflatePlugin >> compare: here with: matchPos min: minLength [
	"Compare the two strings and return the length of matching characters.
	minLength is a lower bound for match lengths that will be accepted.
	Note: here and matchPos are zero based."
	| length |
	<inline: true>
	"First test if we can actually get longer than minLength"
	(zipCollection at: here+minLength) = (zipCollection at: matchPos+minLength)
		ifFalse:[^0].
	(zipCollection at: here+minLength-1) = (zipCollection at: matchPos+minLength-1)
		ifFalse:[^0].
	"Then test if we have an initial match at all"
	(zipCollection at: here) = (zipCollection at: matchPos)
		ifFalse:[^0].
	(zipCollection at: here+1) = (zipCollection at: matchPos+1)
		ifFalse:[^1].
	"Finally do the real comparison"
	length := 2.
	[length < DeflateMaxMatch and:[
		(zipCollection at: here+length) = (zipCollection at: matchPos+length)]]
			whileTrue:[length := length + 1].
	^length
]

{ #category : 'deflating' }
DeflatePlugin >> deflateBlock: lastIndex chainLength: chainLength goodMatch: goodMatch [
	"Continue deflating the receiver's collection from blockPosition to lastIndex.
	Note that lastIndex must be at least MaxMatch away from the end of collection.
	deflateStateIsValidUpTo:chainLength: has checked the variables this reads."
	| here matchResult flushNeeded hereMatch hereLength newMatch newLength hasMatch |
	<inline: false>
	zipBlockPos > lastIndex ifTrue:[^false]. "Nothing to deflate"
	hasMatch := false.
	here := zipBlockPos.
	[here <= lastIndex] whileTrue:[
		hasMatch ifFalse:[
			"Find the first match"
			matchResult := self findMatch: here
								lastLength: DeflateMinMatch-1
								lastMatch: here
								chainLength: chainLength
								goodMatch: goodMatch.
			self insertStringAt: here. "update hash table"
			hereMatch := matchResult bitAnd: 16rFFFF.
			hereLength := matchResult bitShift: -16].

		"Look ahead if there is a better match at the next position"
		matchResult := self findMatch: here+1
							lastLength: hereLength
							lastMatch: hereMatch
							chainLength: chainLength
							goodMatch: goodMatch.
		newMatch := matchResult bitAnd: 16rFFFF.
		newLength := matchResult bitShift: -16.

		"Now check if the next match is better than the current one.
		If not, output the current match (provided that the current match
		is at least MinMatch long)"
		(hereLength >= newLength and:[hereLength >= DeflateMinMatch]) ifTrue:[
			"Encode the current match"
			flushNeeded := self
				encodeMatch: hereLength
				distance: here - hereMatch.
			"Insert all strings up to the end of the current match.
			Note: The first string has already been inserted."
			1 to: hereLength-1 do:[:i| self insertStringAt: (here := here + 1)].
			hasMatch := false.
			here := here + 1.
		] ifFalse:[
			"Either the next match is better than the current one or we didn't
			have a good match after all (e.g., current match length < MinMatch).
			Output a single literal."
			flushNeeded := self encodeLiteral: (zipCollection at: here).
			here := here + 1.
			(here <= lastIndex and:[flushNeeded not]) ifTrue:[
				"Cache the results for the next round"
				self insertStringAt: here.
				hasMatch := true.
				hereMatch := newMatch.
				hereLength := newLength].
		].
		flushNeeded ifTrue:[zipBlockPos := here. ^true].
	].
	zipBlockPos := here.
	^false
]

{ #category : 'primitive support' }
DeflatePlugin >> deflateStateIsValidUpTo: lastIndex chainLength: chainLength [
	"Answer whether deflateBlock: lastIndex chainLength: chainLength goodMatch: stays inside its
	 objects and computes what DeflateStream>>#deflateBlock:chainLength:goodMatch: computes, so that
	 the primitive fails before it changes anything rather than halfway.
	 - The Smalltalk code passes position - 1 at most as lastIndex, and stops MaxMatch + 2 bytes before
	   writeLimit (the size of the collection): the bytes read are those up to lastIndex + MaxMatch + 1.
	 - findMatch: answers a position in 16 bits: the collection has 2 * WindowSize bytes.
	 - The hash tables hold positions before blockPosition (or 0, which is never a match): the strings
	   inserted so far. Then every match is before the position it is compared with.
	 - A chain is followed chainLength times at most: the levels of Pharo 15 use 4096 at most;
	   longer ones are left to the Smalltalk code, which can be interrupted.
	 The tables are checked without an early exit, so that the C compiler makes vector code of the
	 loops: with an exit at the first bad entry, the scan of their 64K entries took 23 us per call,
	 more than the Smalltalk code takes to gzip 100 bytes. Every entry is 0 or below blockPosition
	 exactly when the largest one is below blockPosition (or is 0, when blockPosition is 0). The
	 bitwise or of the entries is at least the largest one: when it is below already, as in the
	 first block of every stream (whose tables are all 0), one pass of the cheapest code suffices."
	| bits maxEntry |
	<inline: false>
	<var: #bits type: #'unsigned int'>
	<var: #maxEntry type: #'unsigned int'>
	(zipHashValue >= 0 and: [zipHashValue <= DeflateHashMask]) ifFalse: [^false].
	(zipLiteralCount >= 0 and: [zipLiteralCount < zipLiteralSize]) ifFalse: [^false].
	(zipMatchCount >= 0 and: [zipMatchCount <= zipLiteralCount]) ifFalse: [^false].
	zipBlockPos >= 0 ifFalse: [^false].
	zipBlockPos > lastIndex ifTrue: [^true]. "Nothing to deflate: nothing is read"
	(lastIndex < zipPosition
	 and: [zipPosition <= zipCollectionSize
	 and: [lastIndex + DeflateMaxMatch + 2 <= zipCollectionSize
	 and: [zipCollectionSize <= (DeflateWindowSize * 2)
	 and: [chainLength <= DeflateWindowSize]]]]) ifFalse: [^false].
	bits := 0.
	0 to: DeflateHashTableSize - 1 do:
		[:i| bits := bits bitOr: (zipHashHead at: i)].
	0 to: DeflateWindowSize - 1 do:
		[:i| bits := bits bitOr: (zipHashTail at: i)].
	bits < (zipBlockPos max: 1) ifTrue: [^true].
	maxEntry := 0.
	0 to: DeflateHashTableSize - 1 do:
		[:i| maxEntry := maxEntry max: (zipHashHead at: i)].
	0 to: DeflateWindowSize - 1 do:
		[:i| maxEntry := maxEntry max: (zipHashTail at: i)].
	^maxEntry < (zipBlockPos max: 1)
]

{ #category : 'primitive support' }
DeflatePlugin >> determineSizeOfWriteStream: rcvr [
	"Determine the inst size of the class above DeflateStream or ZipEncoder (WriteStream)
	 by looking for the first class whose inst size is less than 7, and that of the class
	 just below it (DeflateStream or ZipEncoder): DeflateStream has 9 instance variables in
	 Pharo 12 to 14 and 10 in Pharo 15 (level, after blockStart), and the variables of
	 ZipWriteStream follow them. Both are computed for each receiver: sizes remembered
	 from an earlier receiver would be wrong for a receiver of another layout."
	| class subclass |
	class := interpreterProxy fetchClassOf: rcvr.
	subclass := interpreterProxy nilObject.
	[class ~= interpreterProxy nilObject
	 and: [(interpreterProxy instanceSizeOf: class) >= 7]] whileTrue:
		[subclass := class.
		 class := interpreterProxy superclassOf: class].
	(class = interpreterProxy nilObject
	 or: [subclass = interpreterProxy nilObject]) ifTrue:
		[^false].
	writeStreamInstSize := interpreterProxy instanceSizeOf: class.
	deflateStreamInstSize := interpreterProxy instanceSizeOf: subclass.
	^true
]

{ #category : 'encoding' }
DeflatePlugin >> encodeLiteral: lit [
	"Encode the given literal"
	<inline: true>
	zipLiterals at: zipLiteralCount put: lit.
	zipDistances at: zipLiteralCount put: 0.
	zipLiteralFreq at: lit put: (zipLiteralFreq at: lit) + 1.
	zipLiteralCount := zipLiteralCount + 1.
	^zipLiteralCount = zipLiteralSize "We *must* flush"
		or:[(zipLiteralCount bitAnd: 16rFFF) = 0 "Only check every N kbytes"
			and:[self shouldFlush]]
]

{ #category : 'encoding' }
DeflatePlugin >> encodeMatch: length distance: dist [
	"Encode the given match of length length starting at dist bytes ahead"
	| literal distance |
	<inline: true>
	zipLiterals at: zipLiteralCount put: length - DeflateMinMatch.
	zipDistances at: zipLiteralCount put: dist.
	literal := (zipMatchLengthCodes at: length - DeflateMinMatch).
	zipLiteralFreq at: literal put: (zipLiteralFreq at: literal) + 1.
	dist < 257
		ifTrue:[distance := zipDistanceCodes at: dist - 1]
		ifFalse:[distance := zipDistanceCodes at: 256 + (dist - 1 bitShift: -7)].
	zipDistanceFreq at: distance put: (zipDistanceFreq at: distance) + 1.
	zipLiteralCount := zipLiteralCount + 1.
	zipMatchCount := zipMatchCount + 1.
	^zipLiteralCount = zipLiteralSize "We *must* flush"
		or:[(zipLiteralCount bitAnd: 16rFFF) = 0 "Only check every N kbytes"
			and:[self shouldFlush]]
]

{ #category : 'primitive support' }
DeflatePlugin >> encodeMatchMethodOf: rcvr [
	"Answer the method encodeMatch:distance: that the class of rcvr has or inherits
	 (that of ZipWriteStream), or nilObject. The method dictionary of a class is its
	 second variable, and keeps its methods in its second variable (array) and its
	 selectors from its third on, as the lookup of the VM finds them."
	| class dict methods key name |
	<inline: false>
	<var: #name type: #'char *'>
	name := 'encodeMatch:distance:'.
	class := interpreterProxy fetchClassOf: rcvr.
	[class ~= interpreterProxy nilObject] whileTrue:
		[dict := interpreterProxy fetchPointer: 1 ofObject: class.
		 ((interpreterProxy isPointers: dict)
		  and: [(interpreterProxy slotSizeOf: dict) > 2]) ifTrue:
			[methods := interpreterProxy fetchPointer: 1 ofObject: dict.
			 ((interpreterProxy isPointers: methods)
			  and: [(interpreterProxy slotSizeOf: methods) >= ((interpreterProxy slotSizeOf: dict) - 2)]) ifTrue:
				[2 to: (interpreterProxy slotSizeOf: dict) - 1 do:
					[:i| key := interpreterProxy fetchPointer: i ofObject: dict.
					 ((interpreterProxy isBytes: key)
					  and: [(interpreterProxy byteSizeOf: key) = 21
					  and: [(self strncmp: name _: (interpreterProxy firstIndexableField: key) _: 21) = 0]]) ifTrue:
						[^interpreterProxy fetchPointer: i - 2 ofObject: methods]]]].
		 class := interpreterProxy superclassOf: class].
	^interpreterProxy nilObject
]

{ #category : 'deflating' }
DeflatePlugin >> findMatch: here lastLength: lastLength lastMatch: lastMatch chainLength: maxChainLength goodMatch: goodMatch [
	"Find the longest match for the string starting at here.
	If there is no match longer than lastLength return lastMatch/lastLength.
	Traverse at most maxChainLength entries in the hash table.
	Stop if a match of at least goodMatch size has been found."
	| matchResult matchPos distance chainLength limit bestLength length |
	<inline: false>
	<var: #matchPos type: #sqInt>
	"Compute the default match result"
	matchResult := (lastLength bitShift: 16) bitOr: lastMatch.

	"There is no way to find a better match than MaxMatch"
	lastLength >= DeflateMaxMatch ifTrue:[^matchResult].

	"Start position for searches"
	matchPos := zipHashHead at: (self updateHashAt: here + DeflateMinMatch - 1).

	"Compute the distance to the (possible) match"
	distance := here - matchPos.

	"Note: It is required that 0 < distance < MaxDistance"
	(distance > 0 and:[distance < DeflateMaxDistance]) ifFalse:[^matchResult].

	chainLength := maxChainLength.	"Max. nr of match chain to search"
	here > DeflateMaxDistance	"Limit for matches that are too old"
		ifTrue:[limit := here - DeflateMaxDistance]
		ifFalse:[limit := 0].

	"Best match length so far (current match must be larger to take effect)"
	bestLength := lastLength.

	[true] whileTrue:[
		"Compare the current string with the string at match position"
		length := self compare: here with: matchPos min: bestLength.
		"Truncate accidental matches beyound stream position"
		(here + length > zipPosition) ifTrue:[length := zipPosition - here].
		"Ignore very small matches if they are too far away"
		(length = DeflateMinMatch and:[(here - matchPos) > (DeflateMaxDistance // 4)])
			ifTrue:[length := DeflateMinMatch - 1].
		length > bestLength ifTrue:["We have a new (better) match than before"
			"Compute the new match result"
			matchResult := (length bitShift: 16) bitOr: matchPos.
			bestLength := length.
			"There is no way to find a better match than MaxMatch"
			bestLength >= DeflateMaxMatch ifTrue:[^matchResult].
			"But we may have a good, fast match"
			bestLength > goodMatch ifTrue:[^matchResult].
		].
		(chainLength := chainLength - 1) > 0 ifFalse:[^matchResult].
		"Compare with previous entry in hash chain"
		matchPos := zipHashTail at: (matchPos bitAnd: DeflateWindowMask).
		matchPos <= limit ifTrue:[^matchResult]. "Match position is too old"
		"deflateStateIsValidUpTo:chainLength: checked that the tables hold no position at or
		 after here; stopping there keeps every read inside the collection anyway"
		matchPos >= here ifTrue:[^matchResult].
	].
	^matchResult
]

{ #category : 'initialize-release' }
DeflatePlugin >> initialize [
	writeStreamInstSize := 0.
	deflateStreamInstSize := 0.
	super initialize
]

{ #category : 'deflating' }
DeflatePlugin >> insertStringAt: here [
	"Insert the string at the given start position into the hash table.
	Note: The hash value is updated starting at MinMatch-1 since
	all strings before have already been inserted into the hash table
	(and the hash value is updated as well)."
	| prevEntry |
	<inline: true>
	zipHashValue := self updateHashAt: (here + DeflateMinMatch - 1).
	prevEntry := zipHashHead at: zipHashValue.
	zipHashHead at: zipHashValue put: here.
	zipHashTail at: (here bitAnd: DeflateWindowMask) put: prevEntry.
]

{ #category : 'primitive support' }
DeflatePlugin >> lengthCodeOf258In: table [
	"Answer the code that table, the MatchLengthCodes of ZipConstants, gives a match of
	 258 bytes, or 0 when table is not that one: a WordArray of 256 codes equal to
	 zipMatchLengthCodes but for its last, which is 284 in Pharo 12 to 14 (sent with 5 extra
	 bits of 31, which inflaters read as 258) and 285 in Pharo 15, as in RFC 1951"
	| codes code |
	<inline: false>
	<var: #codes type: #'unsigned int *'>
	((interpreterProxy isWords: table)
	 and: [(interpreterProxy slotSizeOf: table) = 256]) ifFalse:
		[^0].
	codes := interpreterProxy firstIndexableField: table.
	0 to: 254 do:
		[:i| (codes at: i) = (zipMatchLengthCodes at: i) ifFalse:
			[^0]].
	code := codes at: 255.
	(code = 284 or: [code = 285]) ifFalse:
		[^0].
	^code
]

{ #category : 'primitive support' }
DeflatePlugin >> loadDeflateStreamFrom: rcvr [
	"Load the variables of the ZipWriteStream rcvr: those of WriteStream, then hashHead,
	 hashTail, hashValue, blockPosition and blockStart from writeStreamInstSize on, then
	 literals, distances, literalFreq, distanceFreq, litCount and matchCount from
	 deflateStreamInstSize on. Answer 0, or the error code of the primitive's failure."
	| oop base hashHead hashTail literals distances literalFreq distanceFreq |
	<inline: false>
	(interpreterProxy isPointers: rcvr) ifFalse:
		[^PrimErrBadReceiver].
	(self determineSizeOfWriteStream: rcvr) ifFalse:
		[^PrimErrBadReceiver].
	base := deflateStreamInstSize.
	(base >= (writeStreamInstSize + 5)
	 and: [(interpreterProxy slotSizeOf: rcvr) >= (base + 6)]) ifFalse:
		[^PrimErrBadReceiver].
	oop := interpreterProxy fetchPointer: 0 ofObject: rcvr.
	(interpreterProxy isBytes: oop) ifFalse:
		[^PrimErrBadReceiver].
	zipCollection := interpreterProxy firstIndexableField: oop.
	zipCollectionSize := interpreterProxy byteSizeOf: oop.
	zipPosition := interpreterProxy fetchInteger: 1 ofObject: rcvr.

	hashHead := interpreterProxy fetchPointer: writeStreamInstSize + 0 ofObject: rcvr.
	((interpreterProxy isWords: hashHead)
	 and: [(interpreterProxy slotSizeOf: hashHead) = DeflateHashTableSize]) ifFalse:
		[^PrimErrBadReceiver].
	hashTail := interpreterProxy fetchPointer: writeStreamInstSize + 1 ofObject: rcvr.
	((interpreterProxy isWords: hashTail)
	 and: [(interpreterProxy slotSizeOf: hashTail) = DeflateWindowSize]) ifFalse:
		[^PrimErrBadReceiver].
	zipHashValue := interpreterProxy fetchInteger: writeStreamInstSize + 2 ofObject: rcvr.
	zipBlockPos := interpreterProxy fetchInteger: writeStreamInstSize + 3 ofObject: rcvr.
	"blockStart, at writeStreamInstSize + 4, is not used"

	literals := interpreterProxy fetchPointer: base + 0 ofObject: rcvr.
	(interpreterProxy isBytes: literals) ifFalse:
		[^PrimErrBadReceiver].
	zipLiteralSize := interpreterProxy byteSizeOf: literals.
	distances := interpreterProxy fetchPointer: base + 1 ofObject: rcvr.
	((interpreterProxy isWords: distances)
	 and: [(interpreterProxy slotSizeOf: distances) >= zipLiteralSize]) ifFalse:
		[^PrimErrBadReceiver].
	literalFreq := interpreterProxy fetchPointer: base + 2 ofObject: rcvr.
	((interpreterProxy isWords: literalFreq)
	 and: [(interpreterProxy slotSizeOf: literalFreq) = DeflateMaxLiteralCodes]) ifFalse:
		[^PrimErrBadReceiver].
	distanceFreq := interpreterProxy fetchPointer: base + 3 ofObject: rcvr.
	((interpreterProxy isWords: distanceFreq)
	 and: [(interpreterProxy slotSizeOf: distanceFreq) = DeflateMaxDistanceCodes]) ifFalse:
		[^PrimErrBadReceiver].
	zipLiteralCount := interpreterProxy fetchInteger: base + 4 ofObject: rcvr.
	zipMatchCount := interpreterProxy fetchInteger: base + 5 ofObject: rcvr.
	interpreterProxy failed ifTrue:
		[^PrimErrBadReceiver].

	"The primitive writes into the receiver, the hash tables, the literals, the distances and
	 the frequencies, and it follows the hash tables while it writes the distances"
	((interpreterProxy isOopImmutable: rcvr)
	 or: [(interpreterProxy isOopImmutable: hashHead)
	 or: [(interpreterProxy isOopImmutable: hashTail)
	 or: [(interpreterProxy isOopImmutable: literals)
	 or: [(interpreterProxy isOopImmutable: distances)
	 or: [(interpreterProxy isOopImmutable: literalFreq)
	 or: [interpreterProxy isOopImmutable: distanceFreq]]]]]]) ifTrue:
		[^PrimErrNoModification].
	(hashHead = hashTail
	 or: [distances = hashHead
	 or: [distances = hashTail]]) ifTrue:
		[^PrimErrBadReceiver].
	zipHashHead := interpreterProxy firstIndexableField: hashHead.
	zipHashTail := interpreterProxy firstIndexableField: hashTail.
	zipLiterals := interpreterProxy firstIndexableField: literals.
	zipDistances := interpreterProxy firstIndexableField: distances.
	zipLiteralFreq := interpreterProxy firstIndexableField: literalFreq.
	zipDistanceFreq := interpreterProxy firstIndexableField: distanceFreq.
	^0
]

{ #category : 'primitive support' }
DeflatePlugin >> loadZipEncoderFrom: rcvr [
	"Load the variables of the ZipEncoder rcvr: those of WriteStream, then bitBuffer and
	 bitPosition from writeStreamInstSize on. Answer 0, or the error code of the primitive's
	 failure. The bits not yet written are fewer than 57 (sendBlock:with:with:with: leaves 55 at
	 most), below 1 << bitPosition, as the Smalltalk code leaves them."
	| oop |
	<inline: false>
	(interpreterProxy isPointers: rcvr) ifFalse:
		[^PrimErrBadReceiver].
	(self determineSizeOfWriteStream: rcvr) ifFalse:
		[^PrimErrBadReceiver].
	(interpreterProxy slotSizeOf: rcvr) >= (writeStreamInstSize + 2) ifFalse:
		[^PrimErrBadReceiver].
	oop := interpreterProxy fetchPointer: 0 ofObject: rcvr.
	(interpreterProxy isBytes: oop) ifFalse:
		[^PrimErrBadReceiver].
	((interpreterProxy isOopImmutable: rcvr)
	 or: [interpreterProxy isOopImmutable: oop]) ifTrue:
		[^PrimErrNoModification].
	zipCollection := interpreterProxy firstIndexableField: oop.
	zipCollectionSize := interpreterProxy byteSizeOf: oop.

	zipPosition := interpreterProxy fetchInteger: 1 ofObject: rcvr.
	"zipWriteLimit := interpreterProxy fetchInteger: 3 ofObject: rcvr."
	zipBitBuf := interpreterProxy fetchInteger: writeStreamInstSize + 0 ofObject: rcvr.
	zipBitPos := interpreterProxy fetchInteger: writeStreamInstSize + 1 ofObject: rcvr.
	interpreterProxy failed ifTrue:
		[^PrimErrBadReceiver].
	(zipPosition >= 0
	 and: [zipPosition <= zipCollectionSize
	 and: [zipBitPos >= 0
	 and: [zipBitPos <= 56
	 and: [zipBitBuf >= 0
	 and: [(zipBitBuf >> zipBitPos) = 0]]]]]) ifFalse:
		[^PrimErrBadReceiver].
	^0
]

{ #category : 'encoding' }
DeflatePlugin >> nextZipBits: nBits put: value [
	"Require:
		zipCollection, zipCollectionSize, zipPosition,
		zipBitBuf, zipBitPos.
	 Answer false, having written nothing, when value does not fit in nBits bits (the
	 Smalltalk code would mix it with the next bits), when nBits is above 16 (no code of
	 deflate has more than 15 bits), or when the bits not yet written would pass 56: they
	 are 55 at most when sendBlock:with:with:with: stops because the collection is full."
	<inline: true>
	(value >= 0
	 and: [nBits >= 0
	 and: [nBits <= 16
	 and: [(1 << nBits) > value
	 and: [zipBitPos + nBits <= 56]]]])
		ifFalse:[^false].
	"in 64 bits: zipBitPos may be above 31"
	zipBitBuf := zipBitBuf bitOr: (self cCoerce: value to: #usqInt) << zipBitPos.
	zipBitPos := zipBitPos + nBits.
	[zipBitPos >= 8 and:[zipPosition < zipCollectionSize]] whileTrue:[
		zipCollection at: zipPosition put: (zipBitBuf bitAnd: 255).
		zipPosition := zipPosition + 1.
		zipBitBuf := zipBitBuf >> 8.
		zipBitPos := zipBitPos - 8].
	^true
]

{ #category : 'primitives' }
DeflatePlugin >> primitiveDeflateBlock [
	"Primitive. Deflate the current contents of the receiver."
	| goodMatch chainLength lastIndex rcvr result error |
	<export: true>
	<inline: false>
	interpreterProxy methodArgumentCount = 3
		ifFalse:[^interpreterProxy primitiveFail].
	goodMatch := interpreterProxy stackIntegerValue: 0.
	chainLength := interpreterProxy stackIntegerValue: 1.
	lastIndex := interpreterProxy stackIntegerValue: 2.
	rcvr := interpreterProxy stackObjectValue: 3.
	interpreterProxy failed ifTrue:[^nil].
	self cCode:'' inSmalltalk:[
		zipMatchLengthCodes := CArrayAccessor on: ZipWriteStream matchLengthCodes.
		zipDistanceCodes := CArrayAccessor on: ZipWriteStream distanceCodes].
	error := self loadDeflateStreamFrom: rcvr.
	error = 0 ifFalse:
		[^interpreterProxy primitiveFailFor: error].
	(self deflateStateIsValidUpTo: lastIndex chainLength: chainLength) ifFalse:
		[^interpreterProxy primitiveFail].
	"The literal frequencies count the codes of ZipWriteStream>>#encodeMatch:distance:"
	(self useLengthCodesReadBy: (self encodeMatchMethodOf: rcvr)) ifFalse:
		[^interpreterProxy primitiveFail].
	result := self deflateBlock: lastIndex chainLength: chainLength goodMatch: goodMatch.
	"Store back modified values"
	interpreterProxy storeInteger: writeStreamInstSize + 2 ofObject: rcvr withValue: zipHashValue.
	interpreterProxy storeInteger: writeStreamInstSize + 3 ofObject: rcvr withValue: zipBlockPos.
	interpreterProxy storeInteger: deflateStreamInstSize + 4 ofObject: rcvr withValue: zipLiteralCount.
	interpreterProxy storeInteger: deflateStreamInstSize + 5 ofObject: rcvr withValue: zipMatchCount.
	interpreterProxy failed ifFalse:[
		interpreterProxy pop: 4.
		interpreterProxy pushBool: result.
	].
]

{ #category : 'primitives' }
DeflatePlugin >> primitiveDeflateUpdateHashTable [
	"Primitive. Update the hash tables after data has been moved by delta."
	| delta table tableSize tablePtr entry |
	<export: true>
	<var: #tablePtr type: #'unsigned int *'>
	<var: #entry type: #sqInt>
	interpreterProxy methodArgumentCount = 2
		ifFalse:[^interpreterProxy primitiveFail].
	delta := interpreterProxy stackIntegerValue: 0.
	table := interpreterProxy stackObjectValue: 1.
	interpreterProxy failed ifTrue:[^nil].
	(interpreterProxy isWords: table)
		ifFalse:[^interpreterProxy primitiveFail].
	"A negative delta (which the Smalltalk code never passes) could need more than 32 bits"
	delta < 0
		ifTrue:[^interpreterProxy primitiveFail].
	(interpreterProxy isOopImmutable: table)
		ifTrue:[^interpreterProxy primitiveFailFor: PrimErrNoModification].
	tableSize := interpreterProxy slotSizeOf: table.
	tablePtr := interpreterProxy firstIndexableField: table.
	0 to: tableSize-1 do:[:i|
		entry := tablePtr at: i.
		entry >= delta
			ifTrue:[tablePtr at: i put: entry - delta]
			ifFalse:[tablePtr at: i put: 0]].
	interpreterProxy pop: 2. "Leave rcvr on stack"
]

{ #category : 'primitives' }
DeflatePlugin >> primitiveUpdateAdler32 [
	"Primitive. Update an Adler-32 checksum (RFC 1950)."
	| collection stopIndex startIndex length bytePtr s1 adler32 s2 b |
	<export: true>
	<var: #adler32 type:'unsigned int '>
	<var: #bytePtr type:'unsigned char *'>
	interpreterProxy methodArgumentCount = 4
		ifFalse:[^interpreterProxy primitiveFail].
	collection := interpreterProxy stackObjectValue: 0.
	stopIndex := interpreterProxy stackIntegerValue: 1.
	startIndex := interpreterProxy stackIntegerValue: 2.
	adler32 := interpreterProxy positive32BitValueOf: (interpreterProxy stackValue: 3).
	interpreterProxy failed ifTrue:[^0].
	"An empty range answers the sum unchanged, as the Smalltalk code does without reading the collection"
	stopIndex < startIndex ifTrue:
		[interpreterProxy pop: 5 thenPush: (interpreterProxy positive32BitIntegerFor: adler32).
		 ^0].
	((interpreterProxy isBytes: collection) and:[stopIndex >= startIndex and:[startIndex > 0]])
		ifFalse:[^interpreterProxy primitiveFail].
	length := interpreterProxy byteSizeOf: collection.
	(stopIndex <= length) ifFalse:[^interpreterProxy primitiveFail].
	bytePtr := interpreterProxy firstIndexableField: collection.
	startIndex := startIndex - 1.
	stopIndex := stopIndex - 1.
	s1 := adler32 bitAnd: 16rFFFF.
	s2 := (adler32 >> 16) bitAnd: 16rFFFF.
	startIndex to: stopIndex do:[:i|
		b := bytePtr at: i.
		s1 := (s1 + b) \\ 65521.
		s2 := (s2 + s1) \\ 65521.
	].
	adler32 := (s2 bitShift: 16) + s1.
	interpreterProxy
		pop: 5 "args + rcvr"
		thenPush: (interpreterProxy positive32BitIntegerFor: adler32)
]

{ #category : 'primitives' }
DeflatePlugin >> primitiveUpdateGZipCrc32 [
	"Primitive. Update a 32bit CRC value."
	| collection stopIndex startIndex crc length bytePtr |
	<export: true>
	<var: #bytePtr type: #'unsigned char *'>
	interpreterProxy methodArgumentCount = 4
		ifFalse:[^interpreterProxy primitiveFail].
	collection := interpreterProxy stackObjectValue: 0.
	stopIndex := interpreterProxy stackIntegerValue: 1.
	startIndex := interpreterProxy stackIntegerValue: 2.
	crc := interpreterProxy positive32BitValueOf: (interpreterProxy stackValue: 3).
	interpreterProxy failed ifTrue: [^self].
	"An empty range answers the CRC unchanged, as the Smalltalk code does without reading the collection"
	stopIndex < startIndex ifTrue:
		[interpreterProxy pop: 5 thenPush: (interpreterProxy stackValue: 3).
		 ^self].
	((interpreterProxy isBytes: collection) and:[stopIndex >= startIndex and:[startIndex > 0]])
		ifFalse:[^interpreterProxy primitiveFail].
	length := interpreterProxy byteSizeOf: collection.
	(stopIndex <= length) ifFalse:[^interpreterProxy primitiveFail].
	bytePtr := interpreterProxy firstIndexableField: collection.
	self cCode:'' inSmalltalk:[zipCrcTable := CArrayAccessor on: self class crc32Table].
	startIndex := startIndex - 1.
	stopIndex := stopIndex - 1.
	startIndex to: stopIndex do:
		[:i|
		crc := (zipCrcTable at: ((crc bitXor: (bytePtr at: i)) bitAnd: 255)) bitXor: (crc >> 8)].
	interpreterProxy
		pop: 5 "args + rcvr"
		thenPush: (interpreterProxy positive32BitIntegerFor: crc)
]

{ #category : 'primitives' }
DeflatePlugin >> primitiveZipSendBlock [
	| distTree litTree distStream litStream rcvr result error |
	<export: true>
	interpreterProxy methodArgumentCount = 4 
		ifFalse:[^interpreterProxy primitiveFail].
	distTree := interpreterProxy stackObjectValue: 0.
	litTree := interpreterProxy stackObjectValue: 1.
	distStream := interpreterProxy stackObjectValue: 2.
	litStream := interpreterProxy stackObjectValue: 3.
	rcvr := interpreterProxy stackObjectValue: 4.
	interpreterProxy failed ifTrue:[^nil].
	error := self loadZipEncoderFrom: rcvr.
	error = 0 ifFalse:
		[^interpreterProxy primitiveFailFor: error].
	((interpreterProxy isPointers: distTree) and:[
		(interpreterProxy slotSizeOf: distTree) >= 2])
			ifFalse:[^interpreterProxy primitiveFail].
	((interpreterProxy isPointers: litTree) and:[
		(interpreterProxy slotSizeOf: litTree) >= 2])
			ifFalse:[^interpreterProxy primitiveFail].
	((interpreterProxy isPointers: litStream) and:[
		(interpreterProxy slotSizeOf: litStream) >= 3])
			ifFalse:[^interpreterProxy primitiveFail].
	((interpreterProxy isPointers: distStream) and:[
		(interpreterProxy slotSizeOf: distStream) >= 3])
			ifFalse:[^interpreterProxy primitiveFail].
	"The positions of both streams are written back"
	((interpreterProxy isOopImmutable: litStream)
	 or: [interpreterProxy isOopImmutable: distStream])
			ifTrue:[^interpreterProxy primitiveFailFor: PrimErrNoModification].
	self cCode:'' inSmalltalk:[
		zipMatchLengthCodes := CArrayAccessor on: ZipWriteStream matchLengthCodes.
		zipDistanceCodes := CArrayAccessor on: ZipWriteStream distanceCodes.
		zipExtraLengthBits := CArrayAccessor on: ZipWriteStream extraLengthBits.
		zipExtraDistanceBits := CArrayAccessor on: ZipWriteStream extraDistanceBits.
		zipBaseLength := CArrayAccessor on: ZipWriteStream baseLength.
		zipBaseDistance := CArrayAccessor on: ZipWriteStream baseDistance].
	"The codes of the matches are those of the Smalltalk code of this method"
	(self useLengthCodesReadBy: interpreterProxy primitiveMethod) ifFalse:
		[^interpreterProxy primitiveFail].
	result := self sendBlock: litStream with: distStream with: litTree with: distTree.
	interpreterProxy failed ifFalse:[
		"bitBuffer and bitPosition follow the variables of WriteStream"
		interpreterProxy storeInteger: 1 ofObject: rcvr withValue: zipPosition.
		interpreterProxy storeInteger: writeStreamInstSize + 0 ofObject: rcvr withValue: zipBitBuf.
		interpreterProxy storeInteger: writeStreamInstSize + 1 ofObject: rcvr withValue: zipBitPos.
	].
	interpreterProxy failed ifFalse:[
		interpreterProxy pop: 5. "rcvr + args"
		interpreterProxy pushInteger: result.
	].
]

{ #category : 'encoding' }
DeflatePlugin >> sendBlock: literalStream with: distanceStream with: litTree with: distTree [
	"Require: 
		zipCollection, zipCollectionSize, zipPosition,
		zipBitBuf, zipBitPos.
	 When it fails, it has written only into the encoder's collection past its position, which the
	 Smalltalk code writes again."
	<returnMismatch: #nilAsZero because: 'nil only after primitiveFail; the primitive tests failed, not the value'>
	| oop litPos litLimit litArray distArray lit dist sum llBitLengths llCodes distBitLengths distCodes code extra litBlCount distBlCount |
	<var: #litArray type: #'unsigned char *'>
	<var: #distArray type: #'unsigned int *'>
	<var: #llBitLengths type: #'unsigned int *'>
	<var: #llCodes type: #'unsigned int *'>
	<var: #distBitLengths type: #'unsigned int *'>
	<var: #distCodes type: #'unsigned int *'>
	<var: #lit type: #sqInt>
	<var: #dist type: #sqInt>
	oop := interpreterProxy fetchPointer: 0 ofObject: literalStream.
	litPos := interpreterProxy fetchInteger: 1 ofObject: literalStream.
	litLimit := interpreterProxy fetchInteger: 2 ofObject: literalStream.
	(interpreterProxy failed not
	 and: [litPos >= 0
	 and: [litPos <= litLimit
	 and: [(interpreterProxy isBytes: oop)
	 and: [litLimit <= (interpreterProxy byteSizeOf: oop)]]]]) ifFalse:
		[^interpreterProxy primitiveFail].
	litArray := interpreterProxy firstIndexableField: oop.

	oop := interpreterProxy fetchPointer: 0 ofObject: distanceStream.
	((interpreterProxy isWords: oop)
	 and: [litLimit <= (interpreterProxy slotSizeOf: oop)
	 and: [(interpreterProxy fetchInteger: 1 ofObject: distanceStream) = litPos
	 and: [(interpreterProxy fetchInteger: 2 ofObject: distanceStream) = litLimit]]]) ifFalse:
		[^interpreterProxy primitiveFail].
	interpreterProxy failed ifTrue: [^nil].
	distArray := interpreterProxy firstIndexableField: oop.

	oop := interpreterProxy fetchPointer: 0 ofObject: litTree.
	(interpreterProxy isWords: oop) ifFalse:
		[^interpreterProxy primitiveFail].
	litBlCount := interpreterProxy slotSizeOf: oop.
	llBitLengths := interpreterProxy firstIndexableField: oop.

	oop := interpreterProxy fetchPointer: 1 ofObject: litTree.
	((interpreterProxy isWords: oop)
	 and: [litBlCount = (interpreterProxy slotSizeOf: oop)]) ifFalse:
		[^interpreterProxy primitiveFail].
	llCodes := interpreterProxy firstIndexableField: oop.

	oop := interpreterProxy fetchPointer: 0 ofObject: distTree.
	(interpreterProxy isWords: oop) ifFalse:
		[^interpreterProxy primitiveFail].
	distBlCount := interpreterProxy slotSizeOf: oop.
	distBitLengths := interpreterProxy firstIndexableField: oop.

	oop := interpreterProxy fetchPointer: 1 ofObject: distTree.
	((interpreterProxy isWords: oop)
	 and: [distBlCount = (interpreterProxy slotSizeOf: oop)]) ifFalse:
		[^interpreterProxy primitiveFail].
	distCodes := interpreterProxy firstIndexableField: oop.

	(self nextZipBits: 0 put: 0) ifFalse: "Flush pending bits if necessary"
		[^interpreterProxy primitiveFail].
	sum := 0.
	[litPos < litLimit and:[zipPosition + 4 < zipCollectionSize]] whileTrue:[
		lit := litArray at: litPos.
		dist := distArray at: litPos.
		litPos := litPos + 1.
		dist = 0 ifTrue:["literal"
			sum := sum + 1.
			lit < litBlCount ifFalse:[^interpreterProxy primitiveFail].
			(self nextZipBits: (llBitLengths at: lit) put: (llCodes at: lit)) ifFalse:
				[^interpreterProxy primitiveFail].
		] ifFalse:["match"
			sum := sum + lit + DeflateMinMatch.
			lit < 256 ifFalse:[^interpreterProxy primitiveFail].
			code := zipMatchLengthCodes at: lit.
			code < litBlCount ifFalse:[^interpreterProxy primitiveFail].
			(self nextZipBits: (llBitLengths at: code) put: (llCodes at: code)) ifFalse:
				[^interpreterProxy primitiveFail].
			extra := zipExtraLengthBits at: code - 257.
			extra = 0 ifFalse:[
				lit := lit - (zipBaseLength at: code - 257).
				(self nextZipBits: extra put: lit) ifFalse:
					[^interpreterProxy primitiveFail]].
			dist := dist - 1.
			dist < 16r8000 ifFalse:[^interpreterProxy primitiveFail].
			dist < 256
				ifTrue:[code := zipDistanceCodes at: dist]
				ifFalse:[code := zipDistanceCodes at: 256 + (dist >> 7)].
			code < distBlCount ifFalse:[^interpreterProxy primitiveFail].
			(self nextZipBits: (distBitLengths at: code) put: (distCodes at: code)) ifFalse:
				[^interpreterProxy primitiveFail].
			extra := zipExtraDistanceBits at: code.
			extra = 0 ifFalse:[
				dist := dist - (zipBaseDistance at: code).
				(self nextZipBits: extra put: dist) ifFalse:
					[^interpreterProxy primitiveFail]].
		].
	].
	interpreterProxy failed ifTrue:[^nil].
	interpreterProxy storeInteger: 1 ofObject: literalStream withValue: litPos.
	interpreterProxy storeInteger: 1 ofObject: distanceStream withValue: litPos.
	^sum
]

{ #category : 'encoding' }
DeflatePlugin >> shouldFlush [
	"Check if we should flush the current block.
	Flushing can be useful if the input characteristics change."
	| nLits |
	<inline: false>
	zipLiteralCount = zipLiteralSize ifTrue:[^true]. "We *must* flush"
	(zipLiteralCount bitAnd: 16rFFF) = 0 ifFalse:[^false]. "Only check every N kbytes"
	zipMatchCount * 10 <= zipLiteralCount ifTrue:[
		"This is basically random data. 
		There is no need to flush early since the overhead
		for encoding the trees will add to the overall size"
		^false].
	"Try to adapt to the input data.
	We flush if the ratio between matches and literals
	changes beyound a certain threshold"
	nLits := zipLiteralCount - zipMatchCount.
	nLits <= zipMatchCount ifTrue:[^false]. "whow! so many matches"
	^nLits * 4 <= zipMatchCount
]

{ #category : 'deflating' }
DeflatePlugin >> updateHash: nextValue [
	"Update the running hash value based on the next input byte.
	Return the new updated hash value."
	^((zipHashValue << DeflateHashShift) bitXor: nextValue) bitAnd: DeflateHashMask.
]

{ #category : 'deflating' }
DeflatePlugin >> updateHashAt: here [
	"Update the hash value at position here (one based)"
	^self updateHash: (zipCollection at: here)
]

{ #category : 'primitive support' }
DeflatePlugin >> useLengthCodesReadBy: methodOop [
	"Make zipMatchLengthCodes the MatchLengthCodes of the image, which the method methodOop
	 reads (one of its literals is that class variable, a WordArray that is its second variable),
	 so that a match of 258 bytes has the code of the Smalltalk code. Answer false when the
	 method reads no such table: the Smalltalk code may then encode the matches otherwise."
	| lit code |
	<inline: false>
	(methodOop ~= interpreterProxy nilObject
	 and: [(interpreterProxy fetchClassOf: methodOop) = (interpreterProxy fetchClassOf: interpreterProxy primitiveMethod)]) ifFalse:
		[^false].
	0 to: (interpreterProxy literalCountOf: methodOop) - 1 do:
		[:i| lit := interpreterProxy literal: i ofMethod: methodOop.
		 ((interpreterProxy isPointers: lit)
		  and: [(interpreterProxy slotSizeOf: lit) >= 2]) ifTrue:
			[code := self lengthCodeOf258In: (interpreterProxy fetchPointer: 1 ofObject: lit).
			 code > 0 ifTrue:
				[zipMatchLengthCodes at: 255 put: code.
				 ^true]]].
	^false
]
