"
This plugin implements the one crucial function for efficiently decompressing streams.

The data it inflates may come from anywhere (an HTTP body, a zip file), so the primitive reads only
inside its objects: every source byte, every table entry and every byte copied back from the window
is checked against the size of its object first. It answers what FastInflateStream>>#decompressBlock:with:
answers, and it fails, leaving the receiver's variables as they were, on everything that code would
not decode the same way: a read past the end of the source, a table entry that is out of its table or
that loops, a distance before the start of the collection, a length that makes no progress, more bits
than the Smalltalk integers of the receiver can hold, and a read-only receiver or collection. The
Smalltalk code then runs and raises its own error. Bytes the primitive wrote past readLimit before it
failed are written again by that code.
"
Class {
	#name : 'InflatePlugin',
	#superclass : 'InterpreterPlugin',
	#instVars : [
		'zipCollection',
		'zipReadLimit',
		'zipPosition',
		'zipState',
		'zipBitBuf',
		'zipBitPos',
		'zipSource',
		'zipSourcePos',
		'zipSourceLimit',
		'zipSourceSize',
		'zipLitTable',
		'zipDistTable',
		'zipCollectionSize',
		'zipLitTableSize',
		'zipDistTableSize',
		'readStreamInstSize'
	],
	#classVars : [
		'MaxBits',
		'StateNoMoreData'
	],
	#category : 'VMMaker-Plugins',
	#package : 'VMMaker',
	#tag : 'Plugins'
}

{ #category : 'translation' }
InflatePlugin class >> declareCVarsIn: cg [
	cg var: #zipCollection type: #'unsigned char*'.
	cg var: #zipSource type: #'unsigned char*'.
	cg var: #zipLitTable type: #'unsigned int*'.
	cg var: #zipDistTable type: #'unsigned int*'
]

{ #category : 'class initialization' }
InflatePlugin class >> initialize [
	"InflatePlugin initialize"
	MaxBits := 16.
	StateNoMoreData := 1.
]

{ #category : 'translation' }
InflatePlugin class >> moduleName [
	^'ZipPlugin'
]

{ #category : 'translation' }
InflatePlugin class >> shouldBeTranslated [
"InflatePlugin should not be translated but its subclass should since it is incorporated within that class's translation process"
	^self ~= InflatePlugin
]

{ #category : 'simulation' }
InflatePlugin class >> simulatorClass [
	"For running from Smalltalk - answer a class that can be used to simulate the receiver,
	 or nil if you want the primitives in this module to always fail, causing simulation to fall
	 through to the Smalltalk code.  By default every non-TestInterpreterPlugin can simulate itself."

	^DeflatePlugin
]

{ #category : 'primitive support' }
InflatePlugin >> determineSizeOfReadStream: rcvr [
	"Determine the inst size of the class above InflateStream by
	 looking for the first class whose inst size is less than 13.
	 It is computed for each receiver: a size remembered from an earlier
	 receiver would be wrong for a receiver of another layout."
	| class |
	class := interpreterProxy fetchClassOf: rcvr.
	[class ~= interpreterProxy nilObject
	 and: [(interpreterProxy instanceSizeOf: class) >= 13]] whileTrue:
		[class := interpreterProxy superclassOf: class].
	class = interpreterProxy nilObject ifTrue:
		[^false].
	readStreamInstSize := interpreterProxy instanceSizeOf: class.
	^true
]

{ #category : 'initialize-release' }
InflatePlugin >> initialize [
	readStreamInstSize := 0
]

{ #category : 'primitives' }
InflatePlugin >> primitiveInflateDecompressBlock [
	"Primitive. Inflate a single block.
	 The receiver is a FastInflateStream: collection, position and readLimit, then (from
	 readStreamInstSize on) state, bitBuf, bitPos, source, sourcePos and sourceLimit."
	| oop rcvr |
	<export: true>
	interpreterProxy methodArgumentCount = 2 ifFalse:
		[^interpreterProxy primitiveFail].
	"distance table"
	oop := interpreterProxy stackValue: 0.
	(interpreterProxy isWords: oop) ifFalse:
		[^interpreterProxy primitiveFail].
	zipDistTable := interpreterProxy firstIndexableField: oop.
	zipDistTableSize := interpreterProxy slotSizeOf: oop.

	"literal table"
	oop := interpreterProxy stackValue: 1.
	(interpreterProxy isWords: oop) ifFalse:
		[^interpreterProxy primitiveFail].
	zipLitTable := interpreterProxy firstIndexableField: oop.
	zipLitTableSize := interpreterProxy slotSizeOf: oop.

	"Receiver (InflateStream)"
	rcvr := interpreterProxy stackValue: 2.
	(interpreterProxy isPointers: rcvr) ifFalse:
		[^interpreterProxy primitiveFail].
	(self determineSizeOfReadStream: rcvr) ifFalse:
		[^interpreterProxy primitiveFail].
	(interpreterProxy slotSizeOf: rcvr) < (readStreamInstSize + 6) ifTrue:
		[^interpreterProxy primitiveFail].
	(interpreterProxy isOopImmutable: rcvr) ifTrue:
		[^interpreterProxy primitiveFailFor: PrimErrNoModification].

	"All the integer instvars"
	zipReadLimit := interpreterProxy fetchInteger: 2 ofObject: rcvr.
	zipState := interpreterProxy fetchInteger: readStreamInstSize + 0 ofObject: rcvr.
	zipBitBuf := interpreterProxy fetchInteger: readStreamInstSize + 1 ofObject: rcvr.
	zipBitPos := interpreterProxy fetchInteger: readStreamInstSize + 2 ofObject: rcvr.
	zipSourcePos := interpreterProxy fetchInteger: readStreamInstSize + 4 ofObject: rcvr.
	zipSourceLimit := interpreterProxy fetchInteger: readStreamInstSize + 5 ofObject: rcvr.
	interpreterProxy failed ifTrue:[^nil].
	"Positions before the start, and bit buffers the C integers could not hold, are left to the Smalltalk code.
	 The Smalltalk code keeps bitPos below 8 and bitBuf below 1 << bitPos."
	(zipReadLimit >= 0
	 and: [zipSourcePos >= 0
	 and: [zipBitPos >= 0 and: [zipBitPos <= 32
	 and: [zipBitBuf >= 0 and: [zipBitBuf <= 16rFFFFFFFF]]]]]) ifFalse:
		[^interpreterProxy primitiveFail].
	zipReadLimit := zipReadLimit - 1.
	zipSourcePos := zipSourcePos - 1.
	zipSourceLimit := zipSourceLimit - 1.

	"collection"
	oop := interpreterProxy fetchPointer: 0 ofObject: rcvr.
	(interpreterProxy isBytes: oop) ifFalse:
		[^interpreterProxy primitiveFail].
	(interpreterProxy isOopImmutable: oop) ifTrue:
		[^interpreterProxy primitiveFailFor: PrimErrNoModification].
	zipCollection := interpreterProxy firstIndexableField: oop.
	zipCollectionSize := interpreterProxy byteSizeOf: oop.

	"source"
	oop := interpreterProxy fetchPointer: readStreamInstSize + 3 ofObject: rcvr.
	(interpreterProxy isBytes: oop) ifFalse:
		[^interpreterProxy primitiveFail].
	zipSource := interpreterProxy firstIndexableField: oop.
	zipSourceSize := interpreterProxy byteSizeOf: oop.

	"do the primitive"
	self zipDecompressBlock ifFalse:
		[^interpreterProxy primitiveFail].
	"store modified values back"
	interpreterProxy storeInteger: 2 ofObject: rcvr withValue: zipReadLimit + 1.
	interpreterProxy storeInteger: readStreamInstSize + 0 ofObject: rcvr withValue: zipState.
	interpreterProxy storeInteger: readStreamInstSize + 1 ofObject: rcvr withValue: zipBitBuf.
	interpreterProxy storeInteger: readStreamInstSize + 2 ofObject: rcvr withValue: zipBitPos.
	interpreterProxy storeInteger: readStreamInstSize + 4 ofObject: rcvr withValue: zipSourcePos + 1.
	interpreterProxy failed ifFalse:
		[interpreterProxy pop: 2]
]

{ #category : 'inflating' }
InflatePlugin >> zipDecodeValueFrom: table size: tableSize [
	"Decode the next value in the receiver using the given huffman table.
	 Answer -1 when the table has no such entry, when an entry asks for more than MaxBits bits
	 or chains more than MaxBits sub tables (the tables of InflateStream need fewer: each sub
	 table takes at least one more bit), or when the source ends."
	| bits bitsNeeded tableIndex value index hops |
	<var: #table type: #'unsigned int *'>
	<var: #value type: #sqInt>
	<var: #index type: #sqInt>
	<var: #tableIndex type: #sqInt>
	<var: #bitsNeeded type: #sqInt>
	<var: #bits type: #sqInt>
	<returnTypeC: #sqInt>
	tableSize < 1 ifTrue: [^-1].
	bitsNeeded := (table at: 0) >> 24.	"Initial bits needed"
	tableIndex := 2.							"First real table"
	hops := 0.
	[true] whileTrue:[
		bitsNeeded > MaxBits ifTrue: [^-1].
		bits := self zipNextBits: bitsNeeded.		"Get bits"
		bits < 0 ifTrue: [^-1].
		index := tableIndex + bits - 1.
		(index >= 0 and: [index < tableSize]) ifFalse: [^-1].
		value := table at: index.					"Lookup entry in table"
		(value bitAnd: 16r3F000000) = 0 ifTrue:[^value]. "Check if it is a leaf node"
		(hops := hops + 1) > MaxBits ifTrue: [^-1].
		"Fetch sub table"
		tableIndex := value bitAnd: 16rFFFF.	"Table offset in low 16 bit"
		bitsNeeded := (value >> 24) bitAnd: 255]. "Additional bits in high 8 bit"
	^-1
]

{ #category : 'inflating' }
InflatePlugin >> zipDecompressBlock [
	"Decompress as FastInflateStream>>#decompressBlock:with: does. Answer false where the
	 primitive must fail instead; zipReadLimit and zipSourcePos are zero-based here."
	| value extra length distance oldPos oldBits oldBitPos dstPos srcPos max bits |
	<inline: false>
	<var: #value type: #sqInt>
	<var: #extra type: #sqInt>
	<var: #length type: #sqInt>
	<var: #distance type: #sqInt>
	<var: #bits type: #sqInt>
	<var: #srcPos type: #sqInt>
	<var: #dstPos type: #sqInt>
	max := zipCollectionSize - 1.
	[zipReadLimit < max and:[zipSourcePos <= zipSourceLimit]] whileTrue:[
		"Back up stuff if we're running out of space"
		oldBits := zipBitBuf.
		oldBitPos := zipBitPos.
		oldPos := zipSourcePos.
		value := self zipDecodeValueFrom: zipLitTable size: zipLitTableSize.
		value < 0 ifTrue: [^false].
		value < 256 ifTrue:[ "A literal"
			zipCollection at: (zipReadLimit := zipReadLimit + 1) put: value.
		] ifFalse:["length/distance or end of block"
			value = 256 ifTrue:["End of block"
				zipState := zipState bitAnd: StateNoMoreData.
				^true].
			"Compute the actual length value (including possible extra bits)"
			extra := (value >> 16) - 1.
			length := value bitAnd: 16rFFFF.
			extra > 0 ifTrue:[
				extra > MaxBits ifTrue: [^false].
				bits := self zipNextBits: extra.
				bits < 0 ifTrue: [^false].
				length := length + bits].
			"Compute the distance value"
			value := self zipDecodeValueFrom: zipDistTable size: zipDistTableSize.
			value < 0 ifTrue: [^false].
			extra := value >> 16.
			distance := value bitAnd: 16rFFFF.
			extra > 0 ifTrue:[
				extra > MaxBits ifTrue: [^false].
				bits := self zipNextBits: extra.
				bits < 0 ifTrue: [^false].
				distance := distance + bits].
			(zipReadLimit + length >= max) ifTrue:[
				zipBitBuf := oldBits.
				zipBitPos := oldBitPos.
				zipSourcePos := oldPos.
				^true].
			"Refuse a copy from before the start of the collection (the Smalltalk code fails
			 there too), and a copy of nothing, which would not move on."
			(length > 0 and: [distance <= (zipReadLimit + 1)]) ifFalse: [^false].
			dstPos := zipReadLimit.
			srcPos := zipReadLimit - distance.
			"Byte after byte: a copy that overlaps what it writes repeats it, as in the Smalltalk code"
			1 to: length do:[:i|
				zipCollection at: dstPos+i put: (zipCollection at: srcPos+i)].
			zipReadLimit := zipReadLimit + length.
		].
	].
	^true
]

{ #category : 'inflating' }
InflatePlugin >> zipNextBits: n [
	"Answer the next n bits (n <= MaxBits), or -1 when the source has no more bytes:
	 the Smalltalk code reads source byteAt: sourcePos + 1, which fails past its end."
	| bits |
	<inline: true>
	<var: #bits type: #sqInt>
	[zipBitPos < n] whileTrue:[
		(zipSourcePos := zipSourcePos + 1) >= zipSourceSize ifTrue: [^-1].
		zipBitBuf := zipBitBuf + ((zipSource at: zipSourcePos) << zipBitPos).
		zipBitPos := zipBitPos + 8].
	bits := zipBitBuf bitAnd: (1 << n)-1.
	zipBitBuf := zipBitBuf >> n.
	zipBitPos := zipBitPos - n.
	^bits
]
