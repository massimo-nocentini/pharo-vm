"
I am a Sparta-Cairo paragraph layout and renderer implementing the `SkiaParagraph` protocol used by `BrTextEditorParagraphElement` when `libSkia` is not available (standard Pharo VMs and the WebAssembly VM).

I measure and draw styled text spans (including backgrounds and text decorations) through `SpartaCairoCanvas`, wrap lines (including long unbroken tokens) to the requested width, track inline placeholder rectangles with alignment, and support cursor positioning, selection rectangles, mouse hit-testing, and up/down line navigation.
"
Class {
	#name : 'PharoGToolkitParagraph',
	#superclass : 'Object',
	#instVars : [
		'items',
		'defaultFontSize',
		'defaultColor',
		'tabSize',
		'charCount',
		'lines',
		'placeholderRectangles',
		'maxWidth',
		'longestLine',
		'height',
		'session',
		'defaultLineHeight',
		'defaultAscent'
	],
	#category : 'PharoGToolkit-Web',
	#package : 'PharoGToolkit-Web'
}

{ #category : 'instance creation' }
PharoGToolkitParagraph class >> fromParagraphElement: aParagraphElement [
	^ self new
		buildFromParagraphElement: aParagraphElement;
		yourself
]

{ #category : 'building' }
PharoGToolkitParagraph >> addPlaceholderExtent: anExtent isOverlay: isOverlay charLength: aCharLength [
	self
		addPlaceholderExtent: anExtent
		isOverlay: isOverlay
		charLength: aCharLength
		alignment: (isOverlay ifTrue: [ #alignTop ] ifFalse: [ #alignMiddle ])
		baselineOffset: nil
]

{ #category : 'building' }
PharoGToolkitParagraph >> addPlaceholderExtent: anExtent isOverlay: isOverlay charLength: aCharLength alignment: anAlignment baselineOffset: aBaselineOffset [
	| index |
	index := (items count: [ :each | (each at: #kind) == #placeholder ]) + 1.
	items add: (Dictionary new
		at: #kind put: #placeholder;
		at: #extent put: anExtent;
		at: #isOverlay put: isOverlay;
		at: #alignment put: anAlignment;
		at: #baselineOffset put: aBaselineOffset;
		at: #charStart put: charCount;
		at: #charLength put: aCharLength;
		at: #index put: index;
		yourself).
	charCount := charCount + aCharLength
]

{ #category : 'building' }
PharoGToolkitParagraph >> addString: aString font: aBlFont color: aColor background: aBackground [
	self
		addString: aString
		font: aBlFont
		color: aColor
		background: aBackground
		decoration: nil
]

{ #category : 'building' }
PharoGToolkitParagraph >> addString: aString font: aBlFont color: aColor background: aBackground decoration: aDecoration [
	"Split aString around tabs and embedded line breaks so every character keeps its exact 1-char offset."

	| start n |
	aString isEmpty ifTrue: [ ^ self ].
	start := 1.
	n := aString size.
	[ start <= n ] whileTrue: [
		| idx ch |
		idx := start.
		[ idx <= n and: [
			ch := aString at: idx.
			ch ~~ Character tab and: [ ch ~~ Character cr and: [ ch ~~ Character lf ] ] ] ]
				whileTrue: [ idx := idx + 1 ].
		idx > start ifTrue: [
			| chunk |
			chunk := aString copyFrom: start to: idx - 1.
			items add: (Dictionary new
				at: #kind put: #text;
				at: #string put: chunk;
				at: #isTab put: false;
				at: #isLineBreak put: false;
				at: #blFont put: aBlFont;
				at: #color put: aColor;
				at: #background put: aBackground;
				at: #decoration put: aDecoration;
				at: #charStart put: charCount;
				at: #charLength put: chunk size;
				yourself).
			charCount := charCount + chunk size ].
		idx <= n ifTrue: [
			ch := aString at: idx.
			ch == Character tab
				ifTrue: [
					items add: (Dictionary new
						at: #kind put: #text;
						at: #string put: (String with: Character tab);
						at: #isTab put: true;
						at: #isLineBreak put: false;
						at: #blFont put: aBlFont;
						at: #color put: aColor;
						at: #background put: aBackground;
						at: #decoration put: aDecoration;
						at: #charStart put: charCount;
						at: #charLength put: 1;
						yourself) ]
				ifFalse: [
					items add: (Dictionary new
						at: #kind put: #lineBreak;
						at: #blFont put: aBlFont;
						at: #charStart put: charCount;
						at: #charLength put: 1;
						yourself) ].
			charCount := charCount + 1.
			start := idx + 1 ]
			ifFalse: [ start := n + 1 ] ]
]

{ #category : 'building' }
PharoGToolkitParagraph >> addText: aBlText theme: aTheme [
	| anIterator |
	anIterator := aBlText iterator.
	[ anIterator hasNext ] whileTrue: [
		| eachSpan theAttributes aFontAndStyleBuilder aFont aColor aBackground aDecoration |
		eachSpan := anIterator nextSpan.
		theAttributes := eachSpan attributes.
		aFontAndStyleBuilder := BlTextFontAndStyleBuilder new.
		aFontAndStyleBuilder defaultFontSizePt: defaultFontSize.
		theAttributes do: [ :eachAttribute |
			eachAttribute applyOnFontAndStyleBuilder: aFontAndStyleBuilder theme: aTheme ].
		aFont := aFontAndStyleBuilder font.
		aColor := aFontAndStyleBuilder hasCustomColor
			ifTrue: [ aFontAndStyleBuilder color ]
			ifFalse: [ defaultColor ].
		aBackground := aFontAndStyleBuilder hasCustomBackground
			ifTrue: [ aFontAndStyleBuilder background ]
			ifFalse: [ nil ].
		aDecoration := aFontAndStyleBuilder hasCustomDecoration
			ifTrue: [ aFontAndStyleBuilder decoration ]
			ifFalse: [ nil ].
		self
			addString: eachSpan asString
			font: aFont
			color: aColor
			background: aBackground
			decoration: aDecoration ]
]

{ #category : 'building' }
PharoGToolkitParagraph >> buildFromParagraphElement: aParagraphElement [
	| theme |
	theme := aParagraphElement theme.
	defaultFontSize := aParagraphElement defaultFontSize.
	defaultColor := aParagraphElement defaultTextColor blocResolveColorForTheme: theme.
	tabSize := BrEditorElement editorTabSize.

	aParagraphElement childrenDo: [ :eachElement |
		eachElement visibility isGone ifFalse: [
			(aParagraphElement canAddTextToParagraph: eachElement)
				ifTrue: [ self addText: eachElement text theme: theme ]
				ifFalse: [
					(eachElement userData at: #brickEditorOverlay ifAbsent: [ false ])
						ifTrue: [
							self
								addPlaceholderExtent: 0 @ eachElement measuredExtent y
								isOverlay: true
								charLength: 0
								alignment: #alignTop
								baselineOffset: nil ]
						ifFalse: [
							(eachElement isKindOf: BrCursorElement) ifFalse: [
								| align baseOff |
								eachElement supportsBaseline
									ifTrue: [
										align := #alignBaseline.
										baseOff := eachElement baselineOffset ]
									ifFalse: [
										align := eachElement placeholderAlignment.
										baseOff := nil ].
								self
									addPlaceholderExtent: eachElement measuredExtent
									isOverlay: false
									charLength: (eachElement userData at: #brickEditorCharLength ifAbsent: [ 0 ])
									alignment: align
									baselineOffset: baseOff ] ] ] ] ]
]

{ #category : 'private' }
PharoGToolkitParagraph >> buildSpartaFont: aBlFont on: aCanvas cache: aCache [
	| key |
	key := { aBlFont familyName. aBlFont fontSize value. aBlFont fontWeight value. aBlFont fontSlant value. aBlFont fontStretch value }.
	^ aCache at: key ifAbsentPut: [
		| builder |
		builder := aCanvas font.
		aBlFont applyOnSpartaFontBuilder: builder.
		builder build ]
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> charCount [
	^ charCount
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> charOffsetAbove: anOffset ifFound: aBlock ifNone: aNoneBlock [
	| currentLineIdx cursorRect |
	self ensureLayout.
	currentLineIdx := self lineIndexForCharacter: anOffset.
	currentLineIdx <= 1 ifTrue: [ ^ aNoneBlock value ].
	cursorRect := self cursorRectangleForCharacter: anOffset.
	^ aBlock value: (self charOffsetForX: cursorRect left inLineIndex: currentLineIdx - 1)
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> charOffsetBelow: anOffset ifFound: aBlock ifNone: aNoneBlock [
	| currentLineIdx cursorRect |
	self ensureLayout.
	currentLineIdx := self lineIndexForCharacter: anOffset.
	currentLineIdx >= lines size ifTrue: [ ^ aNoneBlock value ].
	cursorRect := self cursorRectangleForCharacter: anOffset.
	^ aBlock value: (self charOffsetForX: cursorRect left inLineIndex: currentLineIdx + 1)
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> charOffsetForPoint: aPoint [
	self ensureLayout.
	^ self charOffsetForPoint: aPoint lineIndex: (self lineIndexForPoint: aPoint)
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> charOffsetForPoint: aPoint lineIndex: aLineIndex [
	| idx |
	self ensureLayout.
	idx := (aLineIndex max: 1) min: lines size.
	^ self charOffsetForX: aPoint x inLineIndex: idx
]

{ #category : 'private' }
PharoGToolkitParagraph >> charOffsetForX: aX inLineIndex: aLineIndex [
	| aLine pieces isLast maxOffset |
	aLine := lines at: aLineIndex.
	isLast := aLineIndex = lines size.
	maxOffset := isLast
		ifTrue: [ aLine at: #charEnd ]
		ifFalse: [ ((aLine at: #charEnd) - 1) max: (aLine at: #charStart) ].
	pieces := aLine at: #pieces.
	pieces ifEmpty: [ ^ aLine at: #charStart ].
	aX <= 0 ifTrue: [ ^ aLine at: #charStart ].
	pieces do: [ :piece |
		| px pw cs ce |
		px := piece at: #x.
		pw := piece at: #width.
		cs := piece at: #charStart.
		ce := piece at: #charEnd.
		(aX >= px and: [ aX <= (px + pw) ]) ifTrue: [
			| raw |
			(piece at: #kind) == #placeholder ifTrue: [
				raw := (aX - px) <= (pw / 2.0) ifTrue: [ cs ] ifFalse: [ ce ].
				^ raw min: maxOffset ].
			(piece at: #isTab) ifTrue: [
				raw := (aX - px) <= (pw / 2.0) ifTrue: [ cs ] ifFalse: [ ce ].
				^ raw min: maxOffset ].
			raw := cs + (self charIndexInString: (piece at: #string) font: (piece at: #spartaFont) atLocalX: (aX - px)).
			^ raw min: maxOffset ] ].
	^ maxOffset
]

{ #category : 'private' }
PharoGToolkitParagraph >> charIndexInString: aString font: aSpartaFont atLocalX: aLocalX [
	| canvas low high |
	aLocalX <= 0 ifTrue: [ ^ 0 ].
	aString isEmpty ifTrue: [ ^ 0 ].
	canvas := self offscreenCanvas.
	low := 0.
	high := aString size.
	[ low < high ] whileTrue: [
		| mid w |
		mid := (low + high + 1) // 2.
		w := self measureAdvanceOf: (aString copyFrom: 1 to: mid) font: aSpartaFont on: canvas.
		w <= aLocalX
			ifTrue: [ low := mid ]
			ifFalse: [ high := mid - 1 ] ].
	low < aString size ifTrue: [
		| wLeft wRight |
		wLeft := low = 0
			ifTrue: [ 0.0 ]
			ifFalse: [ self measureAdvanceOf: (aString copyFrom: 1 to: low) font: aSpartaFont on: canvas ].
		wRight := self measureAdvanceOf: (aString copyFrom: 1 to: low + 1) font: aSpartaFont on: canvas.
		(aLocalX - wLeft) > ((wRight - wLeft) / 2.0) ifTrue: [ ^ low + 1 ] ].
	^ low
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> cursorRectangleForCharacter: anOffset [
	| offset lineIdx line x |
	self ensureLayout.
	offset := (anOffset max: 0) min: charCount.
	lineIdx := self lineIndexForCharacter: offset.
	line := lines at: lineIdx.
	x := self xForOffset: offset inLine: line.
	^ (x @ (line at: #y)) extent: (0 @ (line at: #height))
]

{ #category : 'private' }
PharoGToolkitParagraph >> ensureLayout [
	(lines isNil or: [ session ~~ Smalltalk session ]) ifTrue: [
		self layoutWithWidth: (maxWidth ifNil: [ SmallInteger maxVal ]) ]
]

{ #category : 'private' }
PharoGToolkitParagraph >> finishLine: aLine y: aY [
	| lineH lineBase |
	lineH := (aLine at: #height) max: defaultLineHeight.
	lineBase := (aLine at: #baseline) max: defaultAscent.
	aLine
		at: #y put: aY;
		at: #height put: lineH;
		at: #baseline put: lineBase.
	(aLine at: #pieces) do: [ :piece |
		(piece at: #kind) == #placeholder ifTrue: [
			| ext idx align baseOff py |
			ext := piece at: #extent.
			idx := piece at: #index.
			align := piece at: #alignment ifAbsent: [ #alignMiddle ].
			baseOff := piece at: #baselineOffset ifAbsent: [ nil ].
			py := ((piece at: #isOverlay) or: [ align == #alignTop ])
				ifTrue: [ aY ]
				ifFalse: [
					align == #alignBottom
						ifTrue: [ aY + ((lineH - ext y) max: 0.0) ]
						ifFalse: [
							(align == #alignBaseline or: [ align == #alignAboveBaseline ])
								ifTrue: [ aY + ((lineBase - (baseOff ifNil: [ ext y ])) max: 0.0) ]
								ifFalse: [
									align == #alignBelowBaseline
										ifTrue: [ aY + (lineBase min: ((lineH - ext y) max: 0.0)) ]
										ifFalse: [ aY + (((lineH - ext y) / 2.0) max: 0.0) ] ] ] ].
			placeholderRectangles at: idx put: ((piece at: #x) @ py extent: ext) ] ].
	^ aY + lineH
]

{ #category : 'private' }
PharoGToolkitParagraph >> fontMetricsFor: aSpartaFont on: aCanvas [
	| metrics fm ascent descent lineH |
	metrics := aCanvas text
		font: aSpartaFont;
		string: 'Mg';
		measure.
	fm := metrics fontMetrics.
	ascent := fm ascent abs.
	descent := fm descent abs.
	lineH := (ascent + descent) max: fm fontSize.
	lineH <= 0 ifTrue: [
		lineH := defaultFontSize * 1.2.
		ascent := defaultFontSize ].
	^ { lineH. ascent }
]

{ #category : 'gt - extensions' }
PharoGToolkitParagraph >> gtStaticPreviewFor: aView [
	<gtView>
	^ aView sparta
		title: 'Preview';
		priority: 1;
		matchParent;
		rendering: [ :aCanvas :anElement |
			self paintOn: aCanvas at: 0 @ 0.
			self placeholderRectangles do: [ :eachRectangle |
				aCanvas fill
					path: eachRectangle;
					paint: (Color gray alpha: 0.2);
					draw ] ]
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> height [
	self ensureLayout.
	^ height
]

{ #category : 'initialization' }
PharoGToolkitParagraph >> initialize [
	super initialize.
	items := OrderedCollection new.
	defaultFontSize := BlFont defaultFontSize.
	defaultColor := Color black.
	tabSize := 4.
	charCount := 0.
	longestLine := 0.0.
	height := 0.0.
	defaultLineHeight := 16.0.
	defaultAscent := 12.0.
	placeholderRectangles := #()
]

{ #category : 'layout' }
PharoGToolkitParagraph >> layoutWithWidth: aWidth [
	| targetWidth canvas fontCache metricsCache spaceWidthCache layoutWidth currentLine y placeholderCount |
	targetWidth := aWidth ifNil: [ SmallInteger maxVal ].
	(lines isNotNil and: [ session == Smalltalk session and: [ maxWidth = targetWidth ] ])
		ifTrue: [ ^ self ].

	maxWidth := targetWidth.
	layoutWidth := targetWidth asFloat.
	session := Smalltalk session.
	canvas := self offscreenCanvas.
	fontCache := Dictionary new.
	metricsCache := Dictionary new.
	spaceWidthCache := Dictionary new.

	self measureDefaultFontOn: canvas.

	placeholderCount := items count: [ :each | (each at: #kind) == #placeholder ].
	placeholderRectangles := Array new: placeholderCount withAll: (0 @ 0 extent: 0 @ 0).
	lines := OrderedCollection new.
	y := 0.0.
	currentLine := self newLineAtCharStart: 0.

	items do: [ :item |
		| kind |
		kind := item at: #kind.
		kind == #lineBreak ifTrue: [
			| spartaFont fm cs ce |
			spartaFont := self buildSpartaFont: (item at: #blFont) on: canvas cache: fontCache.
			fm := metricsCache at: spartaFont ifAbsentPut: [ self fontMetricsFor: spartaFont on: canvas ].
			cs := item at: #charStart.
			ce := cs + 1.
			currentLine
				at: #height put: ((currentLine at: #height) max: fm first);
				at: #baseline put: ((currentLine at: #baseline) max: fm second);
				at: #charEnd put: ce.
			y := self finishLine: currentLine y: y.
			lines add: currentLine.
			currentLine := self newLineAtCharStart: ce ]
		ifFalse: [
		kind == #placeholder
			ifTrue: [
				| ext px cs ce isOverlay |
				ext := item at: #extent.
				isOverlay := item at: #isOverlay.
				cs := item at: #charStart.
				ce := cs + (item at: #charLength).
				((isOverlay not) and: [ (currentLine at: #width) > 0 and: [ (currentLine at: #width) + ext x > layoutWidth ] ]) ifTrue: [
					y := self finishLine: currentLine y: y.
					lines add: currentLine.
					currentLine := self newLineAtCharStart: cs ].
				px := currentLine at: #width.
				(currentLine at: #pieces) add: (Dictionary new
					at: #kind put: #placeholder;
					at: #x put: px;
					at: #width put: ext x;
					at: #extent put: ext;
					at: #isOverlay put: isOverlay;
					at: #alignment put: (item at: #alignment ifAbsent: [ #alignMiddle ]);
					at: #baselineOffset put: (item at: #baselineOffset ifAbsent: [ nil ]);
					at: #charStart put: cs;
					at: #charEnd put: ce;
					at: #index put: (item at: #index);
					yourself).
				currentLine
					at: #width put: px + ext x;
					at: #height put: ((currentLine at: #height) max: ext y);
					at: #charEnd put: ce ]
			ifFalse: [
				| spartaFont fm lineH ascent str |
				spartaFont := self buildSpartaFont: (item at: #blFont) on: canvas cache: fontCache.
				fm := metricsCache at: spartaFont ifAbsentPut: [ self fontMetricsFor: spartaFont on: canvas ].
				lineH := fm first.
				ascent := fm second.
				(item at: #isTab)
					ifTrue: [
						| sw tw px cs ce |
						sw := spaceWidthCache at: spartaFont ifAbsentPut: [
							self measureAdvanceOf: ' ' font: spartaFont on: canvas ].
						tw := sw * tabSize.
						cs := item at: #charStart.
						ce := cs + 1.
						((currentLine at: #width) > 0 and: [ (currentLine at: #width) + tw > layoutWidth ]) ifTrue: [
							y := self finishLine: currentLine y: y.
							lines add: currentLine.
							currentLine := self newLineAtCharStart: cs ].
						px := currentLine at: #width.
						(currentLine at: #pieces) add: (Dictionary new
							at: #kind put: #text;
							at: #isTab put: true;
							at: #string put: (item at: #string);
							at: #spartaFont put: spartaFont;
							at: #color put: (item at: #color);
							at: #background put: (item at: #background);
							at: #decoration put: (item at: #decoration ifAbsent: [ nil ]);
							at: #x put: px;
							at: #width put: tw;
							at: #charStart put: cs;
							at: #charEnd put: ce;
							yourself).
						currentLine
							at: #width put: px + tw;
							at: #height put: ((currentLine at: #height) max: lineH);
							at: #baseline put: ((currentLine at: #baseline) max: ascent);
							at: #charEnd put: ce ]
					ifFalse: [
						| fullW |
						str := item at: #string.
						fullW := self measureAdvanceOf: str font: spartaFont on: canvas.
						((currentLine at: #width) + fullW <= layoutWidth or: [ layoutWidth >= 1000000.0 ])
							ifTrue: [
								| px cs ce |
								px := currentLine at: #width.
								cs := item at: #charStart.
								ce := cs + str size.
								(currentLine at: #pieces) add: (Dictionary new
									at: #kind put: #text;
									at: #isTab put: false;
									at: #string put: str;
									at: #spartaFont put: spartaFont;
									at: #color put: (item at: #color);
									at: #background put: (item at: #background);
									at: #decoration put: (item at: #decoration ifAbsent: [ nil ]);
									at: #x put: px;
									at: #width put: fullW;
									at: #charStart put: cs;
									at: #charEnd put: ce;
									yourself).
								currentLine
									at: #width put: px + fullW;
									at: #height put: ((currentLine at: #height) max: lineH);
									at: #baseline put: ((currentLine at: #baseline) max: ascent);
									at: #charEnd put: ce ]
							ifFalse: [
								| offset |
								offset := item at: #charStart.
								(self splitForWrap: str) do: [ :token |
									| tw |
									tw := self measureAdvanceOf: token font: spartaFont on: canvas.
									((currentLine at: #width) > 0 and: [ (currentLine at: #width) + tw > layoutWidth ]) ifTrue: [
										y := self finishLine: currentLine y: y.
										lines add: currentLine.
										currentLine := self newLineAtCharStart: offset ].
									(tw > layoutWidth and: [ token size > 1 and: [ layoutWidth > 0.0 ] ])
										ifTrue: [
											(self splitLongToken: token font: spartaFont on: canvas maxWidth: layoutWidth) do: [ :chunk |
												| cw px ce |
												cw := self measureAdvanceOf: chunk font: spartaFont on: canvas.
												((currentLine at: #width) > 0 and: [ (currentLine at: #width) + cw > layoutWidth ]) ifTrue: [
													y := self finishLine: currentLine y: y.
													lines add: currentLine.
													currentLine := self newLineAtCharStart: offset ].
												px := currentLine at: #width.
												ce := offset + chunk size.
												(currentLine at: #pieces) add: (Dictionary new
													at: #kind put: #text;
													at: #isTab put: false;
													at: #string put: chunk;
													at: #spartaFont put: spartaFont;
													at: #color put: (item at: #color);
													at: #background put: (item at: #background);
													at: #decoration put: (item at: #decoration ifAbsent: [ nil ]);
													at: #x put: px;
													at: #width put: cw;
													at: #charStart put: offset;
													at: #charEnd put: ce;
													yourself).
												currentLine
													at: #width put: px + cw;
													at: #height put: ((currentLine at: #height) max: lineH);
													at: #baseline put: ((currentLine at: #baseline) max: ascent);
													at: #charEnd put: ce.
												offset := ce ] ]
										ifFalse: [
											| px ce |
											px := currentLine at: #width.
											ce := offset + token size.
											(currentLine at: #pieces) add: (Dictionary new
												at: #kind put: #text;
												at: #isTab put: false;
												at: #string put: token;
												at: #spartaFont put: spartaFont;
												at: #color put: (item at: #color);
												at: #background put: (item at: #background);
												at: #decoration put: (item at: #decoration ifAbsent: [ nil ]);
												at: #x put: px;
												at: #width put: tw;
												at: #charStart put: offset;
												at: #charEnd put: ce;
												yourself).
											currentLine
												at: #width put: px + tw;
												at: #height put: ((currentLine at: #height) max: lineH);
												at: #baseline put: ((currentLine at: #baseline) max: ascent);
												at: #charEnd put: ce.
											offset := ce ] ] ] ] ] ] ].

	y := self finishLine: currentLine y: y.
	lines add: currentLine.

	height := y max: defaultLineHeight.
	longestLine := lines inject: 0.0 into: [ :best :each | best max: (each at: #width) ]
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> lineCount [
	self ensureLayout.
	^ lines size
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> lineEndAt: anIndex [
	| idx |
	self ensureLayout.
	idx := (anIndex max: 1) min: lines size.
	^ (lines at: idx) at: #charEnd
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> lineHeightAt: anIndex [
	| idx |
	self ensureLayout.
	idx := (anIndex max: 1) min: lines size.
	^ (lines at: idx) at: #height
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> lineHeightForCharacter: anOffset [
	^ self lineHeightAt: (self lineIndexForCharacter: anOffset)
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> lineIndexForCharacter: anOffset [
	"Return the 1-based line index owning anOffset. Non-final lines own [charStart, charEnd)
	so the start of a wrapped line belongs to that line rather than the end of the previous line."

	| offset |
	self ensureLayout.
	offset := (anOffset max: 0) min: charCount.
	1 to: lines size - 1 do: [ :i |
		| line |
		line := lines at: i.
		(offset >= (line at: #charStart) and: [ offset < (line at: #charEnd) ]) ifTrue: [ ^ i ] ].
	^ lines size
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> lineIndexForPoint: aPoint [
	self ensureLayout.
	aPoint y < 0 ifTrue: [ ^ 1 ].
	1 to: lines size do: [ :i |
		| line ly |
		line := lines at: i.
		ly := line at: #y.
		(aPoint y >= ly and: [ aPoint y < (ly + (line at: #height)) ]) ifTrue: [ ^ i ] ].
	^ lines size
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> lineWidthAt: anIndex [
	| idx |
	self ensureLayout.
	idx := (anIndex max: 1) min: lines size.
	^ (lines at: idx) at: #width
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> longestLine [
	self ensureLayout.
	^ longestLine
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> maxWidth [
	^ maxWidth
]

{ #category : 'private' }
PharoGToolkitParagraph >> measureAdvanceOf: aString font: aSpartaFont on: aCanvas [
	| metrics |
	aString isEmpty ifTrue: [ ^ 0.0 ].
	metrics := aCanvas text
		font: aSpartaFont;
		string: aString;
		measure.
	^ metrics textMetrics advance
]

{ #category : 'private' }
PharoGToolkitParagraph >> measureDefaultFontOn: aCanvas [
	| builder spartaFont fm |
	builder := aCanvas font.
	builder
		named: 'Source Sans Pro';
		size: defaultFontSize.
	spartaFont := builder build.
	fm := self fontMetricsFor: spartaFont on: aCanvas.
	defaultLineHeight := fm first.
	defaultAscent := fm second
]

{ #category : 'private' }
PharoGToolkitParagraph >> newLineAtCharStart: aCharStart [
	^ Dictionary new
		at: #y put: 0.0;
		at: #width put: 0.0;
		at: #height put: 0.0;
		at: #baseline put: 0.0;
		at: #charStart put: aCharStart;
		at: #charEnd put: aCharStart;
		at: #pieces put: OrderedCollection new;
		yourself
]

{ #category : 'private' }
PharoGToolkitParagraph >> offscreenCanvas [
	^ Bloc preferableSpartaCanvas offscreen
]

{ #category : 'private' }
PharoGToolkitParagraph >> paintDecoration: aDecoration on: aCanvas x: aX width: aWidth lineY: aLineY lineH: aLineH baseline: aBaseline [
	| color thickness style |
	aWidth <= 0 ifTrue: [ ^ self ].
	color := aDecoration color ifNil: [ defaultColor ].
	thickness := (aDecoration thickness ifNil: [ 1 ]) max: 1.
	style := aDecoration style.
	aDecoration typesDo: [ :eachType |
		| linePos |
		linePos := nil.
		(eachType isKindOf: BlTextDecorationUnderlineType) ifTrue: [
			linePos := aLineY + ((aBaseline + (thickness max: 1.5)) min: (aLineH - 0.5)) ].
		(eachType isKindOf: BlTextDecorationLineThroughType) ifTrue: [
			linePos := aLineY + (aBaseline * 0.65) ].
		(eachType isKindOf: BlTextDecorationOverlineType) ifTrue: [
			linePos := aLineY + (thickness * 0.5) ].
		linePos ifNotNil: [
			self
				paintDecorationLineFrom: aX @ linePos
				to: (aX + aWidth) @ linePos
				style: style
				color: color
				thickness: thickness
				on: aCanvas ] ]
]

{ #category : 'private' }
PharoGToolkitParagraph >> paintDecorationLineFrom: aStart to: anEnd style: aStyle color: aColor thickness: aThickness on: aCanvas [
	| stroke |
	(aStyle isKindOf: BlTextDecorationWavyStyle) ifTrue: [
		| pb x y endX step amp up |
		pb := aCanvas path.
		x := aStart x.
		y := aStart y.
		endX := anEnd x.
		step := 3.0.
		amp := 1.5.
		up := true.
		pb moveTo: x @ y.
		[ x < endX ] whileTrue: [
			x := (x + step) min: endX.
			pb lineTo: x @ (up ifTrue: [ y - amp ] ifFalse: [ y + amp ]).
			up := up not ].
		aCanvas stroke
			paint: aColor;
			path: pb build;
			width: aThickness;
			draw.
		^ self ].
	(aStyle isKindOf: BlTextDecorationDoubleStyle) ifTrue: [
		| gap |
		gap := (aThickness max: 1.0) + 1.0.
		{ aStart y. aStart y + gap } do: [ :yy |
			aCanvas stroke
				paint: aColor;
				path: (aCanvas path moveTo: aStart x @ yy; lineTo: anEnd x @ yy; build);
				width: aThickness;
				draw ].
		^ self ].
	stroke := aCanvas stroke
		paint: aColor;
		path: (aCanvas path moveTo: aStart; lineTo: anEnd; build);
		width: aThickness;
		yourself.
	(aStyle isKindOf: BlTextDecorationDashedStyle) ifTrue: [ stroke dashPattern: #( 4.0 3.0 ) ].
	(aStyle isKindOf: BlTextDecorationDottedStyle) ifTrue: [ stroke dashPattern: #( 1.5 2.5 ) ].
	stroke draw
]

{ #category : 'drawing' }
PharoGToolkitParagraph >> paintOn: aCanvas at: aPoint [
	self ensureLayout.
	aCanvas transform
		by: [ :t | t translateBy: aPoint ]
		during: [
			lines do: [ :line |
				| lineY lineH lineBase |
				lineY := line at: #y.
				lineH := line at: #height.
				lineBase := line at: #baseline.
				(line at: #pieces) do: [ :piece |
					(piece at: #kind) == #text ifTrue: [
						| px pw bg dec str |
						px := piece at: #x.
						pw := piece at: #width.
						bg := piece at: #background.
						bg ifNotNil: [
							aCanvas fill
								paint: bg;
								path: (px @ lineY extent: pw @ lineH);
								draw ].
						((piece at: #isTab) not and: [ (str := piece at: #string) notEmpty ]) ifTrue: [
							aCanvas text
								font: (piece at: #spartaFont);
								paint: (piece at: #color);
								string: str;
								baseline: px @ (lineY + lineBase);
								draw ].
						dec := piece at: #decoration ifAbsent: [ nil ].
						dec ifNotNil: [
							self
								paintDecoration: dec
								on: aCanvas
								x: px
								width: pw
								lineY: lineY
								lineH: lineH
								baseline: lineBase ] ] ] ] ]
]

{ #category : 'accessing' }
PharoGToolkitParagraph >> placeholderRectangles [
	self ensureLayout.
	^ placeholderRectangles
]

{ #category : 'navigation' }
PharoGToolkitParagraph >> rectanglesForChars: anInterval width: aWidthStyle height: aHeightStyle [
	| from to rects |
	self ensureLayout.
	anInterval isEmpty ifTrue: [ ^ #() ].
	from := (anInterval first max: 0) min: charCount.
	to := (anInterval last max: from) min: charCount.
	from = to ifTrue: [ ^ #() ].
	rects := OrderedCollection new.
	lines do: [ :line |
		| ls le |
		ls := line at: #charStart.
		le := line at: #charEnd.
		(to > ls and: [ from < le ]) ifTrue: [
			| segFrom segTo x1 x2 ly lh |
			segFrom := from max: ls.
			segTo := to min: le.
			x1 := self xForOffset: segFrom inLine: line.
			x2 := self xForOffset: segTo inLine: line.
			ly := line at: #y.
			lh := line at: #height.
			rects add: ((x1 @ ly) corner: (x2 @ (ly + lh))) ] ].
	^ rects asArray
]

{ #category : 'private' }
PharoGToolkitParagraph >> splitForWrap: aString [
	"Split aString into word tokens keeping trailing spaces attached so exact character indices are preserved."

	| tokens i n |
	tokens := OrderedCollection new.
	i := 1.
	n := aString size.
	[ i <= n ] whileTrue: [
		| start |
		start := i.
		[ i <= n and: [ (aString at: i) isSeparator not ] ] whileTrue: [ i := i + 1 ].
		[ i <= n and: [ (aString at: i) isSeparator ] ] whileTrue: [ i := i + 1 ].
		tokens add: (aString copyFrom: start to: i - 1) ].
	^ tokens
]

{ #category : 'private' }
PharoGToolkitParagraph >> splitLongToken: aString font: aSpartaFont on: aCanvas maxWidth: aMaxWidth [
	"Break a single token wider than aMaxWidth into prefix chunks (at least 1 character each)
	so long identifiers or URLs wrap cleanly instead of overflowing horizontally."

	| chunks start n |
	chunks := OrderedCollection new.
	start := 1.
	n := aString size.
	[ start <= n ] whileTrue: [
		| low high best |
		low := 1.
		high := n - start + 1.
		best := 1.
		[ low <= high ] whileTrue: [
			| mid sub w |
			mid := (low + high) // 2.
			sub := aString copyFrom: start to: start + mid - 1.
			w := self measureAdvanceOf: sub font: aSpartaFont on: aCanvas.
			w <= aMaxWidth
				ifTrue: [
					best := mid.
					low := mid + 1 ]
				ifFalse: [ high := mid - 1 ] ].
		chunks add: (aString copyFrom: start to: start + best - 1).
		start := start + best ].
	^ chunks
]

{ #category : 'private' }
PharoGToolkitParagraph >> xForOffset: anOffset inLine: aLine [
	| pieces |
	pieces := aLine at: #pieces.
	pieces ifEmpty: [ ^ 0.0 ].
	anOffset <= (aLine at: #charStart) ifTrue: [ ^ 0.0 ].
	pieces do: [ :piece |
		| cs ce px pw |
		cs := piece at: #charStart.
		ce := piece at: #charEnd.
		px := piece at: #x.
		pw := piece at: #width.
		(anOffset >= cs and: [ anOffset <= ce ]) ifTrue: [
			anOffset = cs ifTrue: [ ^ px ].
			anOffset = ce ifTrue: [ ^ px + pw ].
			(piece at: #kind) == #placeholder ifTrue: [ ^ px + pw ].
			(piece at: #isTab) ifTrue: [ ^ px + pw ].
			^ px + (self
				measureAdvanceOf: ((piece at: #string) copyFrom: 1 to: anOffset - cs)
				font: (piece at: #spartaFont)
				on: self offscreenCanvas) ] ].
	^ aLine at: #width
]
