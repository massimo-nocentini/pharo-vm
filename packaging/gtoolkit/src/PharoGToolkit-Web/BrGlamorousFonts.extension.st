Extension { #name : 'BrGlamorousFonts' }

{ #category : '*PharoGToolkit-Web' }
BrGlamorousFonts class >> initializeFontsOn: aCanvas [
	"Sparta-Cairo resolves fonts through FreeTypeFontProvider, which already embeds Source Sans Pro and Source Code Pro. Skip Skia's canvas fontFace registration on Sparta-Cairo."

	(aCanvas class name = #SpartaCairoCanvas) ifTrue: [ ^ self ].
	self fontSpecifications do: [ :each | each installOn: aCanvas ]
]
