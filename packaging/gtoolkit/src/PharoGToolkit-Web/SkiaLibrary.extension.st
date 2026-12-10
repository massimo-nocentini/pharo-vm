Extension { #name : 'SkiaLibrary' }

{ #category : '*PharoGToolkit-Web' }
SkiaLibrary >> hasModule [
	"Return whether libSkia is loadable and working, cached once per session without printing to stderr when absent."

	<return: #Boolean>
	^ PharoGToolkitWeb hasSkia
]
