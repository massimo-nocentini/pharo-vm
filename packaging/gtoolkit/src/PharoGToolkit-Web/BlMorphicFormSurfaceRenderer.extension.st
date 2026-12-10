Extension { #name : 'BlMorphicFormSurfaceRenderer' }

{ #category : '*PharoGToolkit-Web' }
BlMorphicFormSurfaceRenderer >> initializeSurface: aSurface [
	"A buffer of my space: Bloc's BlExternalForm (a manual surface of SurfacePlugin) natively, or a PharoGToolkitMorphicForm on a VM without SurfacePlugin."

	| anExternalForm |
	PharoGToolkitMorphicForm isNeeded ifTrue: [
		aSurface form: (PharoGToolkitMorphicForm newExtent: aSurface physicalSize asPoint).
		^ self ].
	anExternalForm := BlExternalForm
		extent: aSurface physicalSize asPoint
		depth: 32.
	anExternalForm autoRelease.
	anExternalForm allocateSpace.
	anExternalForm fillColor: Color transparent.
	aSurface form: anExternalForm
]
