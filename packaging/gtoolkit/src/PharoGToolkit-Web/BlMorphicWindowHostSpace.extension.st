Extension { #name : 'BlMorphicWindowHostSpace' }

{ #category : '*PharoGToolkit-Web' }
BlMorphicWindowHostSpace >> cursor: aCursor [
	"Change current cursor image/view to the given one, keeping the hand where it points and guarding nil cursors."

	| hand point |
	hand := World currentHand.
	point := hand position.
	hand showTemporaryCursor: (aCursor ifNotNil: [ aCursor asForm ]).
	hand position: point
]
