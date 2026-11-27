"classic-plugins.st - lane 85: the Matrix2x3Plugin, the BMPReadWriterPlugin and
 the MD5Plugin against the Smalltalk code of the image that runs without them.
 CLASSIC_PLUGINS names (blank-separated) the plugins of the build: Matrix2x3Plugin,
 BMPReadWriterPlugin, MD5Plugin.  Every line it prints is a check: '<name> ok ...'
 or '<name> FAIL ...'.
 The copies 'fb<selector>' of the methods are their code without the primitive,
 which is what runs on a VM without the plugin."
| out env expected modules strip probe failures mats pts rects n bad form line md5Digests data |
out := [:s | Stdio stdout nextPutAll: s; lf; flush].
env := OSEnvironment current.
expected := (env at: 'CLASSIC_PLUGINS' ifAbsent: ['']) substrings.
modules := Smalltalk vm listBuiltinModules.
#('Matrix2x3Plugin' 'BMPReadWriterPlugin' 'MD5Plugin') do: [:p | | there |
	there := modules includes: p, ' (i)'.
	out value: 'builtin-', p, ((there = (expected includes: p)) ifTrue: [' ok '] ifFalse: [' FAIL ']), there printString].
strip := [:cls :sel :renames | | src |
	src := (cls >> sel) sourceCode.
	((cls >> sel) ast pragmas detect: [:p | p selector beginsWith: 'primitive:']) sourceInterval in: [:i |
		src := src copyReplaceFrom: i first to: i last with: ''].
	renames do: [:a | src := src copyReplaceAll: a key with: a value].
	cls compile: 'fb', src classified: 'lane-85'].
"each primitive, called through a method of the same pragma whose code answers #fallback
 (or, for a pragma with error:, the error code)"
probe := [:cls :pragma :args :rcv | | header selector |
	header := args isEmpty ifTrue: ['probe'] ifFalse: [String streamContents: [:s | args doWithIndex: [:a :i | s nextPutAll: 'probe', i printString, ': x', i printString, ' ']]].
	selector := cls compile: header, ' ', pragma, ((pragma includes: $^) ifTrue: [''] ifFalse: [' ^#fallback']) classified: 'lane-85'.
	[rcv perform: selector withArguments: args] on: Error do: [:e | #error]].
(expected includes: 'Matrix2x3Plugin') ifTrue: [ | m answers |
	#(#localPointToGlobal: #globalPointToLocal: #composedWithLocal:into: #isPureTranslation) do: [:s | strip value: MatrixTransform2x3 value: s value: #()].
	strip value: MatrixTransform2x3 value: #isIdentity value: {'self isPureTranslation' -> 'self fbisPureTranslation'}.
	MatrixTransform2x3 compile: 'fblocalBounds: srcRect toGlobal: dstRect
	^Rectangle encompassing: (srcRect corners collect: [:pt | self fblocalPointToGlobal: pt])' classified: 'lane-85'.
	MatrixTransform2x3 compile: 'fbglobalBounds: srcRect toLocal: dstRect
	^Rectangle encompassing: (srcRect corners collect: [:pt | self fbglobalPointToLocal: pt])' classified: 'lane-85'.
	m := (MatrixTransform2x3 withOffset: 13.5 @ -7.25) composedWithLocal: (MatrixTransform2x3 withAngle: 30).
	answers := {
		probe value: MatrixTransform2x3 value: '<primitive: ''primitiveTransformPoint'' module: ''Matrix2x3Plugin''>' value: {3 @ 4} value: m.
		probe value: MatrixTransform2x3 value: '<primitive: ''primitiveInvertPoint'' module: ''Matrix2x3Plugin''>' value: {3 @ 4} value: m.
		probe value: MatrixTransform2x3 value: '<primitive: ''primitiveTransformRectInto'' module: ''Matrix2x3Plugin''>' value: {1 @ 2 corner: 3 @ 4. Rectangle new} value: m.
		probe value: MatrixTransform2x3 value: '<primitive: ''primitiveInvertRectInto'' module: ''Matrix2x3Plugin''>' value: {1 @ 2 corner: 3 @ 4. Rectangle new} value: m.
		probe value: MatrixTransform2x3 value: '<primitive: ''primitiveComposeMatrix'' module: ''Matrix2x3Plugin''>' value: {m. MatrixTransform2x3 new} value: m.
		probe value: MatrixTransform2x3 value: '<primitive: ''primitiveIsIdentity'' module: ''Matrix2x3Plugin''>' value: #() value: m.
		probe value: MatrixTransform2x3 value: '<primitive: ''primitiveIsPureTranslation'' module: ''Matrix2x3Plugin''>' value: #() value: m }.
	out value: 'matrix-primitives', ((answers includesAny: #(#fallback #error)) ifTrue: [' FAIL '] ifFalse: [' ok ']), answers size printString.
	mats := OrderedCollection new.
	mats add: MatrixTransform2x3 identity; add: (MatrixTransform2x3 withOffset: -0.5 @ 0.5); add: (MatrixTransform2x3 withScale: -1); add: (MatrixTransform2x3 withScale: 0).
	#(30 90 33.3 -17) do: [:a | mats add: (MatrixTransform2x3 withAngle: a)].
	mats add: m; add: m inverseTransformation; add: ((MatrixTransform2x3 withScale: 1.7 @ 0.6) composedWithLocal: m).
	pts := OrderedCollection new.
	#(0 1 -1 7) do: [:x | #(0 2 -5) do: [:y | pts add: x @ y]].
	pts addAll: {0.5 @ -0.5. 1.5 @ -2.5. 2.4999999999999996 @ 0.49999999999999994. 123.456 @ -654.321. (2 raisedTo: 59) @ 1. (2 raisedTo: 60) @ 0. 1e300 @ 1. (1/3) @ 2. Float nan @ 0}.
	rects := {0 @ 0 corner: 10 @ 10. -3 @ -4 corner: 5.5 @ 6.5. 0.5 @ 0.5 corner: 1.5 @ 1.5}.
	n := 0. bad := OrderedCollection new.
	mats do: [:a |
		pts do: [:p |
			{[:t | t localPointToGlobal: p] -> [:t | t fblocalPointToGlobal: p].
			 [:t | t globalPointToLocal: p] -> [:t | t fbglobalPointToLocal: p]} do: [:pair | | x y |
				x := [(pair key value: a) printString] on: Error do: [:e | e class name].
				y := [(pair value value: a) printString] on: Error do: [:e | e class name].
				n := n + 1. x = y ifFalse: [bad add: x -> y]]].
		rects do: [:r | | x y |
			x := [(a localBounds: r toGlobal: Rectangle new) printString] on: Error do: [:e | e class name].
			y := [(a fblocalBounds: r toGlobal: Rectangle new) printString] on: Error do: [:e | e class name].
			n := n + 1. x = y ifFalse: [bad add: x -> y].
			x := [(a globalBounds: r toLocal: Rectangle new) printString] on: Error do: [:e | e class name].
			y := [(a fbglobalBounds: r toLocal: Rectangle new) printString] on: Error do: [:e | e class name].
			n := n + 1. x = y ifFalse: [bad add: x -> y]].
		mats do: [:b | | x y |
			x := (a composedWithLocal: b into: MatrixTransform2x3 new) in: [:t | (1 to: 6) collect: [:i | t basicAt: i]].
			y := (a fbcomposedWithLocal: b into: MatrixTransform2x3 new) in: [:t | (1 to: 6) collect: [:i | t basicAt: i]].
			n := n + 1. x = y ifFalse: [bad add: x -> y]]].
	out value: 'matrix-equal', (bad isEmpty ifTrue: [' ok '] ifFalse: [' FAIL ', bad first printString, ' ']), n printString.
	"the code of the image tests a21 = 1.0 and a22 = 0.0: without the plugin no matrix that translates only is one"
	out value: 'matrix-identity', ((MatrixTransform2x3 identity isIdentity and: [(MatrixTransform2x3 withOffset: 5 @ 6) isPureTranslation
		and: [(MatrixTransform2x3 withAngle: 30) isPureTranslation not and: [MatrixTransform2x3 identity fbisIdentity not]]]) ifTrue: [' ok'] ifFalse: [' FAIL']).
	out value: 'matrix-readonly', ((probe value: MatrixTransform2x3 value: '<primitive: ''primitiveComposeMatrix'' module: ''Matrix2x3Plugin'' error: ec> ^ec' value: {m. MatrixTransform2x3 new beReadOnlyObject; yourself} value: m) = #'no modification' ifTrue: [' ok'] ifFalse: [' FAIL'])].
(expected includes: 'BMPReadWriterPlugin') ifTrue: [ | answers r |
	strip value: BMPReadWriter value: #read24BmpLine:into:startingAt:width: value: #().
	strip value: BMPReadWriter value: #store24BitBmpLine:from:startingAt:width: value: #().
	BMPReadWriter compile: 'fbread24BmpFile', (((BMPReadWriter >> #read24BmpFile) sourceCode allButFirst: 'read24BmpFile' size) copyReplaceAll: 'self read24BmpLine:' with: 'self fbread24BmpLine:') classified: 'lane-85'.
	BMPReadWriter compile: 'fbnextPutImage: aForm', (((BMPReadWriter >> #nextPutImage:) sourceCode allButFirst: 'nextPutImage: aForm' size) copyReplaceAll: 'self store24BitBmpLine:' with: 'self fbstore24BitBmpLine:') classified: 'lane-85'.
	line := (1 to: 30) asByteArray.
	answers := {
		probe value: BMPReadWriter value: '<primitive: ''primitiveRead24BmpLine'' module: ''BMPReadWriterPlugin''>' value: {line. Bitmap new: 10. 1. 10} value: BMPReadWriter new.
		probe value: BMPReadWriter value: '<primitive: ''primitiveWrite24BmpLine'' module: ''BMPReadWriterPlugin''>' value: {line copy. Bitmap new: 10. 1. 10} value: BMPReadWriter new }.
	out value: 'bmp-primitives', ((answers includesAny: #(#fallback #error)) ifTrue: [' FAIL '] ifFalse: [' ok ']), answers size printString.
	n := 0. bad := OrderedCollection new. r := Random seed: 777.
	{1 @ 1. 3 @ 2. 17 @ 5. 64 @ 64. 333 @ 7} do: [:ext | | w1 w2 |
		form := Form extent: ext depth: 32.
		1 to: form bits size do: [:i | form bits at: i put: (i \\ 7 = 0 ifTrue: [16rFF000000] ifFalse: [16rFF000000 bitOr: (r nextInteger: 16rFFFFFF)])].
		w1 := ByteArray streamContents: [:s | (BMPReadWriter on: s) nextPutImage: form].
		w2 := ByteArray streamContents: [:s | (BMPReadWriter on: s) fbnextPutImage: form].
		n := n + 1. w1 = w2 ifFalse: [bad add: ext -> #write].
		n := n + 1. ((BMPReadWriter on: w1 readStream) readHeader; read24BmpFile) bits = ((BMPReadWriter on: w1 readStream) readHeader; fbread24BmpFile) bits ifFalse: [bad add: ext -> #read].
		n := n + 1. (((BMPReadWriter on: w1 readStream) nextImage) bits collect: [:p | p = 16rFF000001 ifTrue: [16rFF000000] ifFalse: [p]]) = form bits ifFalse: [bad add: ext -> #roundTrip]].
	out value: 'bmp-equal', (bad isEmpty ifTrue: [' ok '] ifFalse: [' FAIL ', bad first printString, ' ']), n printString.
	"refused: the primitive fails, and the code of the image signals"
	out value: 'bmp-refused', (({
		[BMPReadWriter new read24BmpLine: line into: (Bitmap new: 20) startingAt: 0 width: 10. #none] on: Error do: [:e | e class name].
		[BMPReadWriter new read24BmpLine: line into: (Bitmap new: 20) startingAt: 12 width: 10. #none] on: Error do: [:e | e class name].
		[BMPReadWriter new read24BmpLine: line into: ((Bitmap new: 20) beReadOnlyObject; yourself) startingAt: 1 width: 10. #none] on: Error do: [:e | e class name] }
		= #(#SubscriptOutOfBounds #SubscriptOutOfBounds #ModificationForbidden)) ifTrue: [' ok'] ifFalse: [' FAIL'])].
(expected includes: 'MD5Plugin') ifTrue: [ | stock |
	"the MD5 of the stock image keeps its state in a read-only literal, which the plugin does not change"
	stock := [MD5 hashMessage: 'abc'. #hashed] on: Error do: [:e | e class name].
	out value: 'md5-stock', (stock = #PrimitiveFailed ifTrue: [' ok '] ifFalse: [' FAIL ']), stock.
	MD5 compile: 'initialize
	state := #[1 35 69 103 137 171 205 239 254 220 186 152 118 84 50 16] copy' classified: 'lane-85'.
	data := [:k | (ByteArray new: k) collectWithIndex: [:b :i | i * 131 \\ 251]].
	bad := ((0 to: 130), #(1000 65536)) reject: [:k | (MD5 hashMessage: (data value: k)) = (MD5NonPrimitive new hashMessage: (data value: k))].
	out value: 'md5-equal', (bad isEmpty ifTrue: [' ok'] ifFalse: [' FAIL ', bad printString]),
		(((MD5 hashMessage: (data value: 1048576)) hex = '572af8a2333d60dd13d5378bdd17aa94' and: [(MD5 hashMessage: '') hex = 'd41d8cd98f00b204e9800998ecf8427e' and: [(MD5 hashMessage: 'abc') hex = '900150983cd24fb0d6963f7d28e17f72']])
			ifTrue: [' known digests'] ifFalse: [' FAIL known digests']).
	out value: 'md5-readonly', (((probe value: MD5 value: '<primitive: ''primitiveProcessBufferWithState'' module: ''MD5Plugin'' error: ec> ^ec' value: {ByteArray new: 64. #[1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16] beReadOnlyObject; yourself} value: MD5 basicNew) = #'no modification'
		and: [(probe value: MD5 value: '<primitive: ''primitiveProcessBufferWithState'' module: ''MD5Plugin'' error: ec> ^ec' value: {ByteArray new: 63. ByteArray new: 16} value: MD5 basicNew) = #'bad argument'])
		ifTrue: [' ok'] ifFalse: [' FAIL'])].
