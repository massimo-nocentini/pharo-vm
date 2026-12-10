"
I open Glamorous Toolkit (`GtWorld`) the first time that the Glamorous Toolkit image is opened with a display.

`install` (by `load.st`, when the image is made) asks for the window. I then open once, in the first session with a display (`startUp:`): not in the headless sessions of the build, of the Console or of the Notebook. An image saved after that does not open me again; a fresh copy of the image does.

```smalltalk
PharoGToolkitWelcome open
```

opens Glamorous Toolkit again, as Help > Glamorous Toolkit of the world menu does. My space opens in the preferred host of Bloc: a window of the world in the browser (`BlMorphicWindowHost`), or Winit natively when available.
"
Class {
	#name : 'PharoGToolkitWelcome',
	#superclass : 'Object',
	#classInstVars : [
		'pending'
	],
	#category : 'PharoGToolkit-Welcome',
	#package : 'PharoGToolkit-Welcome'
}

{ #category : 'installation' }
PharoGToolkitWelcome class >> install [
	"Show Glamorous Toolkit the first time that the image is opened with a display.
	Register after BlBlocUIManager (SmallInteger maxVal + 1) so UIManager default is already active."

	pending := true.
	SessionManager default
		register: (ClassSessionHandler forClassNamed: self name)
		inCategory: SessionManager default userCategory
		atPriority: SmallInteger maxVal + 2
]

{ #category : 'testing' }
PharoGToolkitWelcome class >> isPending [
	"Whether Glamorous Toolkit is still to open at the first graphical start"

	^ pending == true
]

{ #category : 'world menu' }
PharoGToolkitWelcome class >> menuCommandOn: aBuilder [
	<worldMenu>
	(aBuilder item: #PharoGToolkitWelcome)
		parent: #Help;
		order: 0;
		label: 'Glamorous Toolkit';
		help: 'Open Glamorous Toolkit (GtWorld)';
		iconName: #help;
		action: [ self open ]
]

{ #category : 'instance creation' }
PharoGToolkitWelcome class >> open [
	"Open a Glamorous Toolkit world space sized to fit the Pharo world, and answer it"

	^ self new open
]

{ #category : 'testing' }
PharoGToolkitWelcome class >> isGraphicalSession [
	"Whether this session has a graphical display (Pharo 13.1 checks --interactive in #isInteractiveGraphic)"

	^ Smalltalk isInteractive or: [ Smalltalk isInteractiveGraphic ]
]

{ #category : 'installation' }
PharoGToolkitWelcome class >> openPending [
	"The first opening, in the UI process. An error must not stop the world that starts"

	(self isPending and: [ self isGraphicalSession ]) ifFalse: [ ^ self ].
	pending := false.
	[ self open ]
		on: Error
		do: [ :error | error traceCr: 'PharoGToolkitWelcome: ' , error description ]
]

{ #category : 'installation' }
PharoGToolkitWelcome class >> startUp: isANewSession [
	(isANewSession and: [ self isPending and: [ self isGraphicalSession ] ]) ifFalse: [ ^ self ].
	self currentWorld defer: [ self openPending ]
]

{ #category : 'opening' }
PharoGToolkitWelcome >> defaultExtent [
	| worldExtent |
	worldExtent := self currentWorld extent.
	^ (((worldExtent x - 224) min: 1120) max: 640) @ (((worldExtent y - 180) min: 700) max: 480)
]

{ #category : 'opening' }
PharoGToolkitWelcome >> open [
	"Open GtWorld in the preferred host of Bloc with a database ready for Playground/Coder/Lepiter."

	| aSpace |
	aSpace := (Smalltalk globals at: #GtWorld) new.
	aSpace title: (Smalltalk globals at: #GtWorld) defaultTitle.
	aSpace extent: self defaultExtent.
	aSpace knowledgeBase: (Smalltalk globals at: #LeDatabasesRegistry) uniqueInstance ensureDatabase.
	aSpace show.
	^ aSpace
]
