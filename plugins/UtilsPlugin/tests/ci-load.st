"Load the UtilsPlugin of the VM, as the CI jobs do with the VMMaker image, which has no
VM-Plugins-Primitives package: this file compiles its own primitive methods.  Asks
primitive_info, and checks one known answer of each primitive:
- primitive_fma: (1 + 2^-52)(1 - 2^-53) - 1 rounded once, 2^-53 - 2^-105 (0 when the product is
  rounded first);
- primitive_strtok_r: the lines of 'a<lf><lf>b<lf>', #('a' '' 'b'), and its words;
- primitive_decasteljau: the middle of the segment 0@0 10@20, 5.0@10.0;
- primitive_randomknuth_*: the first fraction of the seed 310952, and Knuth's own check of his
  rng-double.c: ran_u[0] is 0.36410514377569680455 after 2009 cycles of 1009 fractions;
- primitive_splitmix64_*: the first output of the seed 1234567 of Vigna's splitmix64.c,
  16r599ED017FB08FC85, and its state advanced by 16r9E3779B97F4A7C15; the first fraction of the seed
  0; the 1000th output of 1234567 (16r8B33CC4945DD1C5F), from a fill of 1000;
- primitive_printinteger: -255 in base 16, padded with zeros to 6 characters, '-000FF';
- primitive_printfloat: 0.1, the tie 24.3305206298828125 (rounded up, as Pharo does:
  '24.330520629882813'), 1.0e100, 2^-1074 ('5.0e-324') and -0.0;
- primitive_parsenumber: '1.5e2' at the position 1 of 'x1.5e2y', 150.0 and the position 6;
  '-42.' as -42, the point not read; and nothing for '1.5s2';
- primitive_sha256: the padded block of 'abc' from the index 3 of a ByteArray, whose hash values
  are FIPS 180-4's digest of 'abc', 16rBA7816BF...F20015AD;
- primitive_canunderstand: OrderedCollection has #printOn: (from Object) and not #upCiNoSuchSelector,
  and nothing when the checks name another method;
- primitive_implementors: of { Object. Collection. Object class. 3 }, the two that have #printOn:
  and the index of 3, which is not a behavior.
Prints

	UtilsPlugin <platform> <protocol> ok

and exits 0; else prints 'UtilsPlugin FAILED ...' or 'UtilsPlugin did not load' (which the
jobs' grep of 'UtilsPlugin native' does not match) and exits 1."

| lineEnd info fail lf lines state generator fraction bitsOf point outputs stream block pairs checks |
lineEnd := OSPlatform current lineEnding.
Object compile: 'upCiInfo <primitive: ''primitive_info'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Float compile: 'upCiTimes: y plus: z <primitive: ''primitive_fma'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
String compile: 'upCiStrtok: d inclusive: b <primitive: ''primitive_strtok_r'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiDeCasteljau: c into: p at: t <primitive: ''primitive_decasteljau'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiKnuthState <primitive: ''primitive_randomknuth_init'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiKnuthStart <primitive: ''primitive_randomknuth_start'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiKnuthNext: s <primitive: ''primitive_randomknuth_next'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiSplitMix64Next: s <primitive: ''primitive_splitmix64_next'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiSplitMix64NextFloat: s <primitive: ''primitive_splitmix64_nextfloat'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiSplitMix64Fill: s into: a <primitive: ''primitive_splitmix64_fill'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
SmallInteger compile: 'upCiPrintBase: b length: l mode: m <primitive: ''primitive_printinteger'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Float compile: 'upCiPrintMode: m <primitive: ''primitive_printfloat'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
ReadStream compile: 'upCiNextNumberMode: m maxExponent: e <primitive: ''primitive_parsenumber'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiSHA256: s bytes: b from: i to: j <primitive: ''primitive_sha256'' module: ''UtilsPlugin''> ^ nil' classified: 'probe'.
Object compile: 'upCiCanUnderstand: s in: b checks: c <primitive: ''primitive_canunderstand'' module: ''UtilsPlugin''> ^ #failed' classified: 'probe'.
Object compile: 'upCiImplementorsOf: s in: b from: i to: j checks: c <primitive: ''primitive_implementors'' module: ''UtilsPlugin''> ^ #failed' classified: 'probe'.

fail := [ :message |
	Stdio stdout nextPutAll: 'UtilsPlugin FAILED '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
"the bits of a little-endian double of a ByteArray"
bitsOf := [ :bytes | (1 to: 8) inject: 0 into: [ :sum :index | sum + ((bytes at: index) bitShift: index - 1 * 8) ] ].

info := nil upCiInfo.
info ifNil: [
	Stdio stdout nextPutAll: 'UtilsPlugin did not load'; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
(info isArray and: [ info size = 3 and: [ info first = 1 and: [ info second = 'UtilsPlugin 1.4' ] ] ])
	ifFalse: [ fail value: 'primitive_info answers ' , info printString ].

((1.0 + (1 / (2 raisedTo: 52)) asFloat) upCiTimes: 1.0 - (1 / (2 raisedTo: 53)) asFloat plus: -1.0)
	= ((1 / (2 raisedTo: 53)) - (1 / (2 raisedTo: 105)))
		ifFalse: [ fail value: 'primitive_fma does not round once' ].

lf := String with: Character lf.
lines := 'a' , lf , lf , 'b' , lf upCiStrtok: lf inclusive: true.
lines = #( 'a' '' 'b' ) ifFalse: [ fail value: 'primitive_strtok_r answers the lines ' , lines printString ].
lines := ' a  b ' upCiStrtok: ' ' inclusive: false.
lines = #( 'a' 'b' ) ifFalse: [ fail value: 'primitive_strtok_r answers the words ' , lines printString ].

point := Array new: 1.
"it answers its receiver"
(0 upCiDeCasteljau: { 0 @ 0. 10 @ 20 } into: point at: #( 0.5 )) = 0 ifFalse: [ fail value: 'primitive_decasteljau failed' ].
point first = (5.0 @ 10.0) ifFalse: [ fail value: 'primitive_decasteljau answers ' , point printString ].

state := nil upCiKnuthState.
state ifNil: [ fail value: 'primitive_randomknuth_init failed' ].
"the receiver of primitive_randomknuth_start: the state, then the seed (KnuthRandom's slots)"
generator := Array with: state with: 310952.
generator upCiKnuthStart == generator ifFalse: [ fail value: 'primitive_randomknuth_start failed' ].
fraction := nil upCiKnuthNext: state.
fraction = (Float fromIEEE64Bit: 16r3FC4F4EEA4AAF860)
	ifFalse: [ fail value: 'the first fraction of 310952 is ' , fraction printString ].
"the 200801st fraction starts the 2009th cycle"
200800 timesRepeat: [ nil upCiKnuthNext: state ].
(bitsOf value: state first) = 16r3FD74D7FA9349B94
	ifFalse: [ fail value: 'Knuth''s check: ran_u[0] is not 0.36410514377569680455' ].

"the state of SplitMix64: a DoubleWordArray of 1, Vigna's x"
state := DoubleWordArray with: 1234567.
(nil upCiSplitMix64Next: state) = 16r599ED017FB08FC85
	ifFalse: [ fail value: 'primitive_splitmix64_next: the first output of 1234567 is not 16r599ED017FB08FC85' ].
state first = (1234567 + 16r9E3779B97F4A7C15)
	ifFalse: [ fail value: 'primitive_splitmix64_next: the state of 1234567 is ' , state first printString ].
fraction := nil upCiSplitMix64NextFloat: (DoubleWordArray with: 0).
fraction = (Float fromIEEE64Bit: 16r3FEC4415072F63B9)
	ifFalse: [ fail value: 'primitive_splitmix64_nextfloat: the first fraction of 0 is ' , fraction printString ].
outputs := DoubleWordArray new: 1000.
(nil upCiSplitMix64Fill: (DoubleWordArray with: 1234567) into: outputs) == outputs
	ifFalse: [ fail value: 'primitive_splitmix64_fill failed' ].
(outputs first = 16r599ED017FB08FC85 and: [ outputs last = 16r8B33CC4945DD1C5F ])
	ifFalse: [ fail value: 'primitive_splitmix64_fill: the outputs 1 and 1000 of 1234567 are ' , outputs first printString , ' and ' , outputs last printString ].

(-255 upCiPrintBase: 16 length: 6 mode: 1) = '-000FF'
	ifFalse: [ fail value: 'primitive_printinteger answers ' , (-255 upCiPrintBase: 16 length: 6 mode: 1) printString ].
{ 0.1 -> '0.1'. 24.3305206298828125 -> '24.330520629882813'. 1.0e100 -> '1.0e100'. (Float fromIEEE64Bit: 1) -> '5.0e-324'. Float negativeZero -> '-0.0' }
	do: [ :each |
		(each key upCiPrintMode: 1) = each value
			ifFalse: [ fail value: 'primitive_printfloat answers ' , (each key upCiPrintMode: 1) printString , ' for ' , each value ] ].
stream := 'x1.5e2y' readStream.
stream next.
((stream upCiNextNumberMode: 0 maxExponent: 10000) = 150.0 and: [ stream position = 6 ])
	ifFalse: [ fail value: 'primitive_parsenumber: 1.5e2 is not 150.0 up to the position 6' ].
stream := '-42.' readStream.
((stream upCiNextNumberMode: 0 maxExponent: 10000) = -42 and: [ stream position = 3 ])
	ifFalse: [ fail value: 'primitive_parsenumber: -42. is not -42 up to the position 3' ].
('1.5s2' readStream upCiNextNumberMode: 0 maxExponent: 10000)
	ifNotNil: [ fail value: 'primitive_parsenumber reads the ScaledDecimal 1.5s2' ].
#upCiNoSuchSelector basicIdentityHash.
pairs := [ :class :selectors | (selectors collect: [ :each | { each. class lookupSelector: each } ]) inject: #() into: [ :all :each | all , each ] ].
checks := { MethodDictionary. Behavior.
	pairs value: Behavior value: #( #classAndMethodFor:do:ifAbsent: #withAllSuperclassesDo: #superclass #compiledMethodAt:ifPresent: #methodDict ).
	pairs value: MethodDictionary value: #( #at:ifPresent: #findElementOrNil: #scanFor: #basicAt: ).
	pairs value: ByteSymbol value: #( #basicIdentityHash ) }.
(nil upCiCanUnderstand: #printOn: in: OrderedCollection checks: checks) == true
	ifFalse: [ fail value: 'primitive_canunderstand: OrderedCollection does not have #printOn:' ].
(nil upCiCanUnderstand: #upCiNoSuchSelector in: OrderedCollection checks: checks) == false
	ifFalse: [ fail value: 'primitive_canunderstand: OrderedCollection has #upCiNoSuchSelector' ].
(nil upCiCanUnderstand: #printOn: in: OrderedCollection checks: { MethodDictionary. Behavior. { #methodDict. Object >> #yourself }. checks fourth. checks fifth }) = 0
	ifFalse: [ fail value: 'primitive_canunderstand: does not answer 0 for checks of another method of Behavior' ].
checks := { MethodDictionary. Behavior.
	pairs value: Behavior value: #( #includesSelector: #methodDict #>> #compiledMethodAt: ).
	pairs value: MethodDictionary value: #( #includesKey: #scanFor: #basicAt: #at: #at:ifAbsent: #findElementOrNil: ).
	pairs value: ByteSymbol value: #( #basicIdentityHash ) }.
(nil upCiImplementorsOf: #printOn: in: { Object. Collection. Object class. 3. Object } from: 1 to: 5 checks: checks)
	= { Object. Collection. 4 }
		ifFalse: [ fail value: 'primitive_implementors answers ' , (nil upCiImplementorsOf: #printOn: in: { Object. Collection. Object class. 3. Object } from: 1 to: 5 checks: checks) printString ].

"the hash values H0..H7 of FIPS 180-4, and the block of 'abc' padded, after two bytes"
state := WordArray withAll: #( 16r6A09E667 16rBB67AE85 16r3C6EF372 16rA54FF53A 16r510E527F 16r9B05688C 16r1F83D9AB 16r5BE0CD19 ).
block := ByteArray new: 66.
block replaceFrom: 3 to: 6 with: #[ 97 98 99 128 ] startingAt: 1.
block at: 66 put: 24.
(nil upCiSHA256: state bytes: block from: 3 to: 66) == state
	ifFalse: [ fail value: 'primitive_sha256 failed' ].
(state inject: 0 into: [ :sum :each | (sum bitShift: 32) + each ]) = 16rBA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD
	ifFalse: [ fail value: 'primitive_sha256: the hash values of abc are ' , state printString ].

Stdio stdout
	nextPutAll: 'UtilsPlugin '; nextPutAll: info third;
	nextPutAll: ' '; nextPutAll: info first printString;
	nextPutAll: ' ok'; nextPutAll: lineEnd; flush.
Smalltalk snapshot: false andQuit: true.
