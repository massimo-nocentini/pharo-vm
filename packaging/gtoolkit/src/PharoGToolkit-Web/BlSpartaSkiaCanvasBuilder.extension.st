Extension { #name : 'BlSpartaSkiaCanvasBuilder' }

{ #category : '*PharoGToolkit-Web' }
BlSpartaSkiaCanvasBuilder class >> isSupported [
	"Cache libSkia availability once per session via PharoGToolkitWeb so missing libSkia.so is not probed repeatedly."

	<return: #Boolean>
	^ (self environment hasClassNamed: #SkiaCanvas)
		and: [ PharoGToolkitWeb hasSkia ]
]
