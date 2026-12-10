Extension { #name : 'LibC' }

{ #category : '*PharoGToolkit-Web' }
LibC >> gtFallbackMemcpyDest: dest src: src size: n [
	"Direct libc memcpy used by ByteArray class>>#primitiveCopyFrom:at:to:at:size: when the VM lacks gtoolkit-vm's primitiveCopyFromAtToAtSize."

	^ self ffiCall: #( void* memcpy(void* dest, const void* src, size_t n) )
]
