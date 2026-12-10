"
I am a buffer of a space of Glamorous Toolkit's Bloc in a Morphic host (`BlMorphicWindowHost`, `BlMorphicHost`) on a VM without the manual surfaces of SurfacePlugin: the WebAssembly VM, whose world has no SDL2 and no Winit/Glutin.

Bloc's own buffer, `BlExternalForm`, is a manual surface over memory outside the image, where Sparta-Cairo draws and from which BitBlt copies through SurfacePlugin. I am a plain 32-bit Form instead, whose bits are pinned in memory: cairo draws into them through the `void *` of `cairo_image_surface_create_for_data` (my `pointer` is my bits), and BitBlt copies from them as from any Form. The pixels are those of a `BlExternalForm`: cairo's ARGB32, native-endian, premultiplied, which BitBlt takes as depth 32.

`BlMorphicFormSurfaceRenderer>>#initializeSurface:` (as this package has it) makes me when `isNeeded`, and Bloc's form otherwise: so a native VM, whose SurfacePlugin is there, goes on as before.
"
Class {
	#name : 'PharoGToolkitMorphicForm',
	#superclass : 'Form',
	#classVars : [
		'Needed',
		'NeededSession'
	],
	#category : 'PharoGToolkit-Web',
	#package : 'PharoGToolkit-Web'
}

{ #category : 'testing' }
PharoGToolkitMorphicForm class >> isNeeded [
	"Whether the VM lacks the manual surfaces of SurfacePlugin, asked once in each session"

	NeededSession == Smalltalk session ifFalse: [
		Needed := self lacksManualSurfaces.
		NeededSession := Smalltalk session ].
	^ Needed
]

{ #category : 'testing' }
PharoGToolkitMorphicForm class >> lacksManualSurfaces [
	"Whether the VM fails to make a manual surface of SurfacePlugin (one of a pixel, destroyed at once)"

	| form surface |
	form := BlExternalForm basicNew.
	surface := [
	           form
		           primCreateManualSurfaceWidth: 1
		           height: 1
		           rowPitch: 4
		           depth: 32
		           isMSB: true ]
		           on: PrimitiveFailed
		           do: [ :error | error return: nil ].
	surface ifNil: [ ^ true ].
	form primDestroyManualSurface: surface.
	^ false
]

{ #category : 'instance creation' }
PharoGToolkitMorphicForm class >> newExtent: aPoint [
	"A transparent form of aPoint, its bits pinned"

	^ (self extent: aPoint depth: 32)
		  fillColor: Color transparent;
		  yourself
]

{ #category : 'accessing' }
PharoGToolkitMorphicForm >> allocateSpace [
	"My bits are my space"
]

{ #category : 'accessing' }
PharoGToolkitMorphicForm >> autoRelease [
	"My bits go with me"
]

{ #category : 'accessing' }
PharoGToolkitMorphicForm >> destroySurface [
	"I have no surface"
]

{ #category : 'testing' }
PharoGToolkitMorphicForm >> isNull [
	^ bits isNil
]

{ #category : 'accessing' }
PharoGToolkitMorphicForm >> pointer [
	"What cairo draws into: my bits, which do not move"

	^ bits
]

{ #category : 'private' }
PharoGToolkitMorphicForm >> setExtent: extent depth: bitsPerPixel [
	bitsPerPixel == 32 ifFalse: [ self error: 'only 32 bits, as BlExternalForm' ].
	super setExtent: extent depth: bitsPerPixel.
	bits pinInMemory
]

{ #category : 'private' }
PharoGToolkitMorphicForm >> setManualSurfacePointer: anExternalAddress [
	"As a BlExternalForm, a null address leaves me null; my bits are the only pixels I take"

	anExternalAddress isNull ifFalse: [ self error: 'my pixels are my bits' ].
	bits := nil
]

{ #category : 'accessing' }
PharoGToolkitMorphicForm >> stride [
	"The bytes of a row: cairo's stride of ARGB32, which needs no padding"

	^ width * 4
]
