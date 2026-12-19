"
SUnit test suite for Utf8ProcPlugin covering NFC/NFD/NFKC/NFKD normalization,
casefolding, UAX #29 extended grapheme clusters (combining marks, emoji ZWJ,
regional indicator flags), East Asian display width, and codepoint properties.
"
Class {
	#name : 'Utf8ProcTest',
	#superclass : 'TestCase',
	#category : 'Utf8Proc-Tests',
	#package : 'Utf8Proc-Tests'
}

{ #category : 'tests' }
Utf8ProcTest >> testCodepointInfo [

	| infoA infoCjk |
	infoA := Utf8Proc codepointInfo: $A asciiValue.
	self assert: infoA first equals: 'Lu'.
	self assert: infoA second equals: 1.
	self assert: infoA third equals: $a asciiValue.
	self assert: (infoA at: 7) equals: true.

	infoCjk := Utf8Proc codepointInfo: 16r4E2D. "中"
	self assert: infoCjk first equals: 'Lo'.
	self assert: infoCjk second equals: 2
]

{ #category : 'tests' }
Utf8ProcTest >> testDisplayWidth [

	| combiningE cjk |
	self assert: (Utf8Proc displayWidth: 'hello') equals: 5.
	combiningE := String with: $e with: (Character value: 16r0301).
	self assert: (Utf8Proc displayWidth: combiningE) equals: 1.
	cjk := String with: (Character value: 16r4E2D) with: (Character value: 16r6587).
	self assert: (Utf8Proc displayWidth: cjk) equals: 4
]

{ #category : 'tests' }
Utf8ProcTest >> testGraphemeClusters [

	| decomposed zwjFamily flagIt |
	decomposed := String with: $e with: (Character value: 16r0301) with: $!.
	self assert: (Utf8Proc graphemeCount: decomposed) equals: 2.
	self assert: (Utf8Proc graphemeClusters: decomposed) size equals: 2.

	"ZWJ family emoji: U+1F468 U+200D U+1F469 U+200D U+1F467 = 1 grapheme cluster"
	zwjFamily := String withAll: {
		             Character value: 16r1F468.
		             Character value: 16r200D.
		             Character value: 16r1F469.
		             Character value: 16r200D.
		             Character value: 16r1F467 }.
	self assert: (Utf8Proc graphemeCount: zwjFamily) equals: 1.

	"Regional indicator flag IT: U+1F1EE U+1F1F9 = 1 grapheme cluster"
	flagIt := String with: (Character value: 16r1F1EE) with: (Character value: 16r1F1F9).
	self assert: (Utf8Proc graphemeCount: flagIt) equals: 1.

	self assert: (Utf8Proc graphemeCount: '') equals: 0
]

{ #category : 'tests' }
Utf8ProcTest >> testInfo [

	| info |
	info := Utf8Proc info.
	self assert: info first equals: 1.
	self assert: info second equals: 'Utf8ProcPlugin'
]

{ #category : 'tests' }
Utf8ProcTest >> testNormalizationFormsAndCasefold [

	| composed decomposed fiLigature sharpS |
	composed := String with: (Character value: 16r00E9). "é"
	decomposed := String with: $e with: (Character value: 16r0301). "e + combining acute"
	self assert: (Utf8Proc nfc: decomposed) equals: composed.
	self assert: (Utf8Proc nfd: composed) equals: decomposed.

	fiLigature := String with: (Character value: 16rFB01). "ﬁ"
	self assert: (Utf8Proc nfkc: fiLigature) equals: 'fi'.
	self assert: (Utf8Proc nfkd: fiLigature) equals: 'fi'.

	sharpS := String with: (Character value: 16r00DF). "ß"
	self assert: (Utf8Proc casefold: sharpS) equals: 'ss'.
	self assert: (Utf8Proc nfkcCasefold: 'STRASSE') equals: (Utf8Proc nfkcCasefold: 'Straße')
]
