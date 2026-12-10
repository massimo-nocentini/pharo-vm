Extension { #name : 'ByteArray' }

{ #category : '*PharoGToolkit-Web' }
ByteArray class >> primitiveCopyFrom: src at: srcStart to: dest at: destStart size: size [
	"Use memcpy() to copy data between ExternalAddresses and ByteArrays/bits objects.
	starting at: is a 1-based byte index.
	Falls back to libc memcpy when the VM lacks gtoolkit-vm's primitiveCopyFromAtToAtSize."

	<primitive: 'primitiveCopyFromAtToAtSize'>
	| srcIsExt destIsExt srcPtr destPtr tmp |
	(size isInteger and: [ size >= 0 and: [
		srcStart isInteger and: [ srcStart >= 1 and: [
			destStart isInteger and: [ destStart >= 1 ] ] ] ] ])
		ifFalse: [ ^ self primitiveFailed ].

	srcIsExt := src isMemberOf: ExternalAddress.
	destIsExt := dest isMemberOf: ExternalAddress.
	(srcIsExt or: [ src class isBits ]) ifFalse: [ ^ self primitiveFailed ].
	(destIsExt or: [ dest class isBits ]) ifFalse: [ ^ self primitiveFailed ].

	srcIsExt
		ifTrue: [ src isNull ifTrue: [ ^ self primitiveFailed ] ]
		ifFalse: [ (srcStart + size - 1) > src byteSize ifTrue: [ ^ self primitiveFailed ] ].
	destIsExt
		ifTrue: [ dest isNull ifTrue: [ ^ self primitiveFailed ] ]
		ifFalse: [ (destStart + size - 1) > dest byteSize ifTrue: [ ^ self primitiveFailed ] ].

	size = 0 ifTrue: [ ^ 0 ].

	(srcIsExt not and: [ destIsExt not and: [ src class isBytes and: [ dest class isBytes ] ] ]) ifTrue: [
		dest replaceFrom: destStart to: destStart + size - 1 with: src startingAt: srcStart.
		^ size ].

	srcPtr := srcIsExt
		ifTrue: [ srcStart = 1 ifTrue: [ src ] ifFalse: [ src + (srcStart - 1) ] ]
		ifFalse: [
			| base |
			base := (src respondsTo: #tfPointerAddress)
				ifTrue: [ src ]
				ifFalse: [
					| wa |
					wa := WordArray new: src size.
					1 to: src size do: [ :i | wa at: i put: (src wordAt: i) ].
					wa ].
			srcStart = 1
				ifTrue: [ base ]
				ifFalse: [
					| slice full |
					full := base class isBytes
						ifTrue: [ base ]
						ifFalse: [
							| b |
							b := ByteArray new: base byteSize.
							LibC uniqueInstance gtFallbackMemcpyDest: b src: base size: base byteSize.
							b ].
					slice := ByteArray new: size.
					slice replaceFrom: 1 to: size with: full startingAt: srcStart.
					slice ] ].

	(destIsExt not and: [ destStart > 1 or: [ (dest respondsTo: #tfPointerAddress) not ] ]) ifTrue: [
		(dest respondsTo: #tfPointerAddress)
			ifTrue: [
				tmp := ByteArray new: size.
				LibC uniqueInstance gtFallbackMemcpyDest: tmp src: srcPtr size: size.
				dest class isBytes
					ifTrue: [ dest replaceFrom: destStart to: destStart + size - 1 with: tmp startingAt: 1 ]
					ifFalse: [
						| full |
						full := ByteArray new: dest byteSize.
						LibC uniqueInstance gtFallbackMemcpyDest: full src: dest size: dest byteSize.
						full replaceFrom: destStart to: destStart + size - 1 with: tmp startingAt: 1.
						LibC uniqueInstance gtFallbackMemcpyDest: dest src: full size: dest byteSize ] ]
			ifFalse: [
				| wa full |
				wa := WordArray new: dest size.
				1 to: dest size do: [ :i | wa at: i put: (dest wordAt: i) ].
				(destStart = 1 and: [ size = dest byteSize ])
					ifTrue: [ LibC uniqueInstance gtFallbackMemcpyDest: wa src: srcPtr size: size ]
					ifFalse: [
						tmp := ByteArray new: size.
						LibC uniqueInstance gtFallbackMemcpyDest: tmp src: srcPtr size: size.
						full := ByteArray new: wa byteSize.
						LibC uniqueInstance gtFallbackMemcpyDest: full src: wa size: wa byteSize.
						full replaceFrom: destStart to: destStart + size - 1 with: tmp startingAt: 1.
						LibC uniqueInstance gtFallbackMemcpyDest: wa src: full size: wa byteSize ].
				1 to: dest size do: [ :i | dest wordAt: i put: (wa at: i) ] ].
		^ size ].

	destPtr := destIsExt
		ifTrue: [ destStart = 1 ifTrue: [ dest ] ifFalse: [ dest + (destStart - 1) ] ]
		ifFalse: [ dest ].
	LibC uniqueInstance gtFallbackMemcpyDest: destPtr src: srcPtr size: size.
	^ size
]
