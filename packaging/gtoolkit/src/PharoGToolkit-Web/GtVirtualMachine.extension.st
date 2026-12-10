Extension { #name : 'GtVirtualMachine' }

{ #category : '*PharoGToolkit-Web' }
GtVirtualMachine >> primitiveAppVersion [
	"Preserve gtoolkit-vm's primitiveAppVersion and fall back to Smalltalk vm version on standard Pharo VMs."

	<primitive: 'primitiveAppVersion' error: ec>
	^ Smalltalk vm version
]
