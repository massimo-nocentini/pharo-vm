Extension { #name : 'SpartaCairoScaledFont' }

{ #category : '*PharoGToolkit-Web' }
SpartaCairoScaledFont >> makeTextRunNoRelease: aString [
	"Convert aString (ByteString or WideString) into Cairo glyphs using UTF-8 encoding and handle zero-length runs safely."

	| bytes aGlyphsArrayPtr aGlyphsNumPtr aStatus aGlyphsArray aGlyphsNum aTextRun |
	bytes := (aString isWideString or: [ aString anySatisfy: [ :c | c codePoint > 127 ] ])
		ifTrue: [ aString utf8Encoded ]
		ifFalse: [ aString ].

	aGlyphsArrayPtr := ExternalAddress new.
	aGlyphsNumPtr := ByteArray new: FFIInt32 externalTypeSize.

	aStatus := self
		primTextToGlyphs: bytes
		length: bytes size
		glyphs: aGlyphsArrayPtr
		num: aGlyphsNumPtr
		x: 0.0
		y: 0.0.
	aStatus isSuccess
		ifFalse: [ SpartaCairoError signal: aStatus ].

	aGlyphsNum := aGlyphsNumPtr unsignedLongAt: 1.
	aGlyphsArray := aGlyphsNum isZero
		ifTrue: [ FFIExternalArray externalNewType: SpartaCairoGlyph size: 0 ]
		ifFalse: [ FFIExternalArray fromHandle: aGlyphsArrayPtr type: SpartaCairoGlyph size: aGlyphsNum ].

	aTextRun := SpartaCairoTextRun new
		bits: (aString isWideString ifTrue: [ 32 ] ifFalse: [ 8 ]);
		buffer: bytes;
		length: aGlyphsNum;
		glyphs: aGlyphsArray;
		scaledFont: self.

	^ aTextRun
]
