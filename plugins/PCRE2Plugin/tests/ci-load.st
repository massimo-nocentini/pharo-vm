"Load the PCRE2Plugin of the VM, as the CI jobs do with the VMMaker image, which has no PCRE2
package: this file compiles its own primitive methods (docs/PCRE2.md, Primitive contract).  Asks
primitiveInfo (protocol 1, PCRE2 10.49, 19 slots, the platform, the JIT state), then checks known
answers:
- primitiveCompile of '(\d+)-(?<m>\d+)' in mode 0 (latin1) and mode 2 (wide): handles, 2 captures
  and 1 name;
- primitiveScan of a ByteString and of a WideString: the records of every match and group;
- primitiveSubstitute of 'x*' by '-' in 'abc', global: '-a-b-c-';
- a time-sliced search: '(\w+\s?)*$' with MULTILINE and newline ANYCRLF over 16 KiB of lines of
  18 'a', a '#' and a LF (it matches once per line after a catastrophic try at every other
  position), 50 ms slices, stopped after 3 INCOMPLETE answers: at least one INCOMPLETE answer,
  and no call over 1 s (with the interpreter a search is cut between matches, with the JIT by
  its windows too);
- a freed handle: primitiveScan fails with #'not found'.
Prints

	PCRE2Plugin <platform> <version> <protocol> <jit or interp> ok

and exits 0 (no exclamation mark in this file: the chunk reader would split there); else prints 'PCRE2Plugin FAILED ...' or 'PCRE2Plugin did not load' (which the jobs'
grep of 'PCRE2Plugin native' does not match) and exits 1.  'jit' means that the JIT state is 0
(it works); with PHARO_PCRE2_NO_JIT=1 the state is 3 and the line says 'interp'."

| lineEnd fail expect info ctx infoWords handle wideHandle buffer limits records answer subject
  dest state lines search incomplete calls slowest start options window lf |
lineEnd := OSPlatform current lineEnding.
lf := String with: Character lf.
Object compile: 'pcre2CiInfo <primitive: ''primitiveInfo'' module: ''PCRE2Plugin''> ^ nil' classified: 'probe'.
Object compile: 'pcre2CiCompile: p mode: m options: o context: c info: i <primitive: ''primitiveCompile'' module: ''PCRE2Plugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'pcre2CiScan: h subject: s from: f options: o limits: l max: m into: b <primitive: ''primitiveScan'' module: ''PCRE2Plugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'pcre2CiSubstitute: h subject: s replacement: r options: o limits: l into: d state: t <primitive: ''primitiveSubstitute'' module: ''PCRE2Plugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'pcre2CiFree: h <primitive: ''primitiveFree'' module: ''PCRE2Plugin'' error: ec> ^ ec' classified: 'probe'.

fail := [ :message |
	Stdio stdout nextPutAll: 'PCRE2Plugin FAILED '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
expect := [ :what :actual :expected |
	actual = expected ifFalse: [
		fail value: what , ' answers ' , actual printString , ' and not ' , expected printString ] ].

info := nil pcre2CiInfo.
info ifNil: [
	Stdio stdout nextPutAll: 'PCRE2Plugin did not load'; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
(info isArray and: [ info size = 19 and: [ info first = 1 and: [ (info at: 2) = 'PCRE2Plugin 1.0'
	and: [ (info at: 3) = '10.49' and: [ (#('native' 'emscripten') includes: (info at: 4))
	and: [ (#(0 1 2 3) includes: (info at: 5)) and: [ (info at: 17) = (1 bitShift: 20) ] ] ] ] ] ] ])
		ifFalse: [ fail value: 'primitiveInfo answers ' , info printString ].

"the context words: newline ANYCRLF (5), JIT wanted (word 6)"
ctx := WordArray new: 8.
ctx at: 1 put: 5; at: 6 put: 1.
infoWords := WordArray new: 16.
handle := nil pcre2CiCompile: '(\d+)-(?<m>\d+)' mode: 0 options: 16r20000 context: ctx info: infoWords.
(handle isInteger and: [ handle >= (1 bitShift: 56) ])
	ifFalse: [ fail value: 'primitiveCompile in mode 0 answers ' , handle printString ].
expect value: 'the captures and names in mode 0' value: { infoWords at: 2. infoWords at: 3 } value: #(2 1).
wideHandle := nil pcre2CiCompile: '(\d+)-(?<m>\d+)' mode: 2 options: 16r20000 context: ctx info: infoWords.
(wideHandle isInteger and: [ wideHandle >= (1 bitShift: 56) ])
	ifFalse: [ fail value: 'primitiveCompile in mode 2 answers ' , wideHandle printString ].
expect value: 'the captures and names in mode 2' value: { infoWords at: 2. infoWords at: 3 } value: #(2 1).

limits := WordArray new: 8.
buffer := WordArray new: 12 + (16 * 2 * 3).
records := [ (buffer copyFrom: 13 to: 12 + ((buffer at: 1) * 2 * (buffer at: 4))) asArray ].
answer := nil pcre2CiScan: handle subject: 'x 12-345 y 6-7' from: 0 options: 0 limits: limits max: 16 into: buffer.
expect value: 'primitiveScan of a ByteString' value: answer value: 0.
expect value: 'its records' value: records value value: #(2 8 2 4 5 8 11 14 11 12 13 14).
subject := (String with: (Character value: 955)) , ' 12-345'.
subject isWideString ifFalse: [ fail value: 'the subject is not a WideString' ].
answer := nil pcre2CiScan: wideHandle subject: subject from: 0 options: 0 limits: limits max: 16 into: buffer.
expect value: 'primitiveScan of a WideString' value: answer value: 0.
expect value: 'its records' value: records value value: #(2 8 2 4 5 8).

answer := nil pcre2CiCompile: 'x*' mode: 0 options: 0 context: ctx info: infoWords.
dest := String new: 16.
state := WordArray new: 12.
answer := nil pcre2CiSubstitute: answer subject: 'abc' replacement: '-' options: 16r100 limits: limits into: dest state: state.
expect value: 'primitiveSubstitute' value: answer value: 0.
expect value: 'the substitution' value: (dest first: (state at: 4)) value: '-a-b-c-'.

"the time-sliced search"
search := nil pcre2CiCompile: '(\w+\s?)*$' mode: 0 options: 16r400 context: ctx info: infoWords.
(search isInteger and: [ search >= (1 bitShift: 56) ])
	ifFalse: [ fail value: 'primitiveCompile of the search answers ' , search printString ].
lines := String new: 16400 streamContents: [ :s |
	820 timesRepeat: [ s nextPutAll: (String new: 18 withAll: $a); nextPut: $#; nextPutAll: lf ] ].
limits at: 4 put: 50.
buffer := WordArray new: 12 + (64 * 2 * 2).
incomplete := 0. calls := 0. slowest := 0. start := 0. options := 0. window := 0.
[ | ms |
	buffer at: 7 put: window.
	ms := Time millisecondsToRun: [
		answer := nil pcre2CiScan: search subject: lines from: start options: options limits: limits max: 64 into: buffer ].
	calls := calls + 1.
	slowest := slowest max: ms.
	(answer isInteger and: [ answer between: 0 and: 2 ])
		ifFalse: [ fail value: 'the sliced search answers ' , answer printString , ' at ' , start printString ].
	answer = 2 ifTrue: [ incomplete := incomplete + 1 ].
	start := buffer at: 2. options := buffer at: 3. window := buffer at: 7.
	answer ~= 0 and: [ incomplete < 3 ] ] whileTrue.
slowest > 1000 ifTrue: [ fail value: 'a sliced call took ' , slowest printString , ' ms' ].
incomplete = 0 ifTrue: [ fail value: 'the sliced search never answered INCOMPLETE (' , calls printString , ' calls)' ].

(nil pcre2CiFree: handle) == true ifFalse: [ fail value: 'primitiveFree' ].
answer := nil pcre2CiScan: handle subject: 'x 1-2' from: 0 options: 0 limits: limits max: 16 into: buffer.
expect value: 'primitiveScan of a freed handle' value: answer value: #'not found'.
nil pcre2CiFree: wideHandle; pcre2CiFree: search.

Stdio stdout
	nextPutAll: 'PCRE2Plugin '; nextPutAll: (info at: 4);
	nextPutAll: ' '; nextPutAll: (info at: 3);
	nextPutAll: ' '; nextPutAll: info first printString;
	nextPutAll: ((info at: 5) = 0 ifTrue: [ ' jit' ] ifFalse: [ ' interp' ]);
	nextPutAll: ' ok'; nextPutAll: lineEnd;
	nextPutAll: '  (sliced search: '; print: calls; nextPutAll: ' calls, '; print: incomplete;
	nextPutAll: ' INCOMPLETE, slowest '; print: slowest; nextPutAll: ' ms)'; nextPutAll: lineEnd; flush.
Smalltalk snapshot: false andQuit: true.
