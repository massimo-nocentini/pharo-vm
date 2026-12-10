Extension { #name : 'GtHome' }

{ #category : '*PharoGToolkit-Web' }
GtHome >> createVersionLabel [
	"Open the 'About this version' page when the Glamorous Toolkit Book is present;
	otherwise inspect GtImage instance instead of raising NotFound."

	^ BrButton new
		label: self versionLabelText;
		beSmallSize;
		aptitude: BrGlamorousButtonWithLabelAptitude new
				+ (BrGlamorousButtonExteriorAptitude new
						borderPaint: Color transparent;
						backgroundPaint: Color transparent);
		margin: (BlInsets all: 5);
		constraintsDo: [ :c | c linear horizontal alignRight ];
		action: [ :button |
			| logicalDb database startPage |
			logicalDb := LeDatabasesRegistry default currentLoadedDefaultLogicalDatabase.
			database := logicalDb
				ifNotNil: [ logicalDb databaseNamed: LeDatabase gtBookName ifNone: [ nil ] ].
			startPage := database
				ifNotNil: [ database pageNamed: 'About this version of Glamorous Toolkit' ifAbsent: [ nil ] ].
			startPage
				ifNotNil: [
					BlSpace new
						title: startPage title;
						inPager: [ startPage asLepiterPagePhlowTool asElementDo: [ :e | e ] ] asStencil;
						showFrom: button ]
				ifNil: [
					button phlow spawnObject: GtImage instance ] ]
]
