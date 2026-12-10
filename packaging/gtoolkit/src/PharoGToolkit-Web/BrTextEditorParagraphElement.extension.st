Extension { #name : 'BrTextEditorParagraphElement' }

{ #category : '*PharoGToolkit-Web' }
BrTextEditorParagraphElement >> buildParagraph [
	"Use SkiaParagraphBuilder when libSkia is available; otherwise fall back to PharoGToolkitParagraph on Sparta-Cairo."

	| aBuilder |
	PharoGToolkitWeb hasSkia ifFalse: [
		^ PharoGToolkitParagraph fromParagraphElement: self ].

	aBuilder := SkiaParagraphBuilder
		style: (SkiaParagraphStyle new
			textStyle: (SkiaParagraphTextStyle new
				color: Color black;
				fontSize: self defaultFontSize))
		fontCollection: SkiaFontCollection default
		tabSize: BrEditorElement editorTabSize.

	self childrenDo: [ :eachElement |
		eachElement visibility isGone ifFalse: [
			(self canAddTextToParagraph: eachElement)
				ifTrue: [ self addText: eachElement text toBuilder: aBuilder ]
				ifFalse: [
					(eachElement userData at: #brickEditorOverlay ifAbsent: [ false ])
						ifTrue: [
							aBuilder
								addPlaceholder: (SkiaParagraphPlaceholderStyle new
									alignTop;
									extent: 0 @ eachElement measuredExtent y)
								charLength: 0 ]
						ifFalse: [
							(eachElement isKindOf: BrCursorElement) ifFalse: [
								| placeholder |
								placeholder := SkiaParagraphPlaceholderStyle new.
								eachElement supportsBaseline
									ifTrue: [ placeholder baselineOffset: eachElement baselineOffset ]
									ifFalse: [ placeholder perform: eachElement placeholderAlignment ].
								placeholder extent: eachElement measuredExtent.
								aBuilder
									addPlaceholder: placeholder
									charLength: (eachElement userData at: #brickEditorCharLength ifAbsent: [ 0 ]) ] ] ] ] ].
	^ aBuilder build
]
