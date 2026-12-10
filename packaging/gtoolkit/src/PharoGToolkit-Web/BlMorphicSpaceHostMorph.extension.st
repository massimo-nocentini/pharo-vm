Extension { #name : 'BlMorphicSpaceHostMorph' }

{ #category : '*PharoGToolkit-Web' }
BlMorphicSpaceHostMorph >> handleTextInputEvent: anEvent [
	anEvent wasHandled ifTrue: [ ^ self ].
	anEvent wasHandled: true.
	anEvent sentTo: eventHandler
]

{ #category : '*PharoGToolkit-Web' }
BlMorphicSpaceHostMorph >> initialize [
	super initialize.

	eventHandler := BlMorphicEventHandler window: self.

	form := PharoGToolkitMorphicForm isNeeded
		ifTrue: [ PharoGToolkitMorphicForm newExtent: 1 @ 1 ]
		ifFalse: [
			(BlExternalForm extent: 1 @ 1 depth: 32)
				autoRelease;
				yourself ].
	color := Color transparent.

	preventResize := false.

	"we prefer to fill parent"
	self hResizing: #spaceFill.
	self vResizing: #spaceFill
]
