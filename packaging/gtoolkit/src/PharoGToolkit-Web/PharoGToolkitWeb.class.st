"
I keep Glamorous Toolkit's Sparta canvas builder selection in sync with the VM running the image.

When the image starts on a VM without `libSkia` (such as a standard Pharo VM or the WebAssembly VM), I clear any cached `BlSpartaRenderer` / `Bloc` canvas builder that is no longer supported, so `Sparta-Cairo` (`BlSpartaCairoCanvasBuilder`) is picked automatically. When the image starts on a native Glamorous Toolkit VM with `libSkia`, `BlSpartaSkiaCanvasBuilder` stays preferred.
"
Class {
	#name : 'PharoGToolkitWeb',
	#superclass : 'Object',
	#classVars : [
		'HasSkia',
		'HasSkiaSession'
	],
	#category : 'PharoGToolkit-Web',
	#package : 'PharoGToolkit-Web'
}

{ #category : 'testing' }
PharoGToolkitWeb class >> hasSkia [
	"Whether libSkia is available in the current session, checked once per session without logging to stderr."

	HasSkiaSession == Smalltalk session ifFalse: [
		HasSkia := (Smalltalk globals at: #SkiaLibrary ifAbsent: [ nil ])
			ifNil: [ false ]
			ifNotNil: [ :lib |
				[ (lib uniqueInstance primTest) ifNil: [ false ] ]
					on: Error
					do: [ :error | false ] ].
		HasSkiaSession := Smalltalk session ].
	^ HasSkia
]

{ #category : 'class initialization' }
PharoGToolkitWeb class >> initialize [
	SessionManager default
		registerSystemClassNamed: self name
		atPriority: 60
]

{ #category : 'system startup' }
PharoGToolkitWeb class >> resetUnsupportedCanvasBuilders [
	"Clear cached Sparta canvas builders on a new session so every VM picks its best supported backend"

	BlSpartaRenderer defaultCanvasBuilder: nil.
	Bloc classVarNamed: #PreferableSpartaCanvasBuilder put: nil
]

{ #category : 'system startup' }
PharoGToolkitWeb class >> startUp: isANewSession [
	isANewSession ifFalse: [ ^ self ].
	self resetUnsupportedCanvasBuilders
]
