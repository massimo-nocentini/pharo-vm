"Load the GhosttyPlugin of the VM, as the CI jobs do with the VMMaker image, which has no Ghostty
package: this file compiles its own primitive methods into Object (docs/Ghostty.md, Primitives).
Asks primitiveInfo (protocol 1, libghostty-vt 1.1.0, the platform and the limits), then:
- makes a terminal, feeds it coloured text, a title and a cluster, and reads them back from a
  frame: the letters, the colours, the cursor, the bytes of the cluster;
- asks for the cursor's position and takes the reply; encodes a key, a mouse press and a paste;
- feeds a megabyte of the slowest sequence (the switch between 80 and 132 columns): no call may
  take over 1 s (the bound of one call, not of the whole run);
- runs a program on a pseudo-terminal while a process of a lower priority never ends: its output
  arrives in the terminal, its exit status is 3; then one that writes nothing, and one that is not
  there, whose failure names the errno;
- checks that a wrong argument, a buffer that is too small and a released handle are refused, and
  that without a cairo there is no painter, and no harm.
Prints

	GhosttyPlugin <platform> 1.1.0 1 ok

and exits 0 (no exclamation mark in this file: the chunk reader would split there); else prints
'GhosttyPlugin FAILED ...' or 'GhosttyPlugin did not load' and exits 1."

| lineEnd fail info term esc feed header grid dirty clusters answer bytes keys slow ms at slowest calls strings semaphore index spawn runToEnd busy pty |
lineEnd := OSPlatform current lineEnding.
Object compile: 'ghosttyCiInfo <primitive: ''primitiveInfo'' module: ''GhosttyPlugin''> ^ nil' classified: 'probe'.
Object compile: 'ghosttyCiNew: c rows: r width: w height: h scrollback: b <primitive: ''primitiveTerminalNew'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiFeed: t bytes: b from: i count: n <primitive: ''primitiveTerminalFeed'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiReply: t into: b <primitive: ''primitiveTerminalTakeReply'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiFrame: t header: h grid: g dirty: d clusters: c <primitive: ''primitiveTerminalFrame'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiKey: t action: a key: k modifiers: m consumed: c text: x unshifted: u into: b <primitive: ''primitiveTerminalKey'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiMouse: t action: a button: k modifiers: m any: p x: x y: y into: b <primitive: ''primitiveTerminalMouse'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiPaste: t bytes: x into: b <primitive: ''primitiveTerminalPaste'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiTitle: t <primitive: ''primitiveTerminalTitle'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiRelease: t <primitive: ''primitiveRelease'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiSpawn: p arguments: a environment: e directory: d columns: c rows: r width: w height: h semaphore: s <primitive: ''primitivePtySpawn'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiPump: p into: t budget: b <primitive: ''primitivePtyPump'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiCairo: p <primitive: ''primitiveCairoBind'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiPainter: f size: s metrics: m <primitive: ''primitivePainterNew'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'ghosttyCiStatus: p <primitive: ''primitivePtyStatus'' module: ''GhosttyPlugin'' error: ec> ^ ec' classified: 'probe'.

fail := [ :message |
	Stdio stdout nextPutAll: 'GhosttyPlugin FAILED '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].

info := nil ghosttyCiInfo.
info ifNil: [
	Stdio stdout nextPutAll: 'GhosttyPlugin did not load'; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
(info isArray and: [ info size = 6 and: [ info first = 1 and: [ (info at: 3) = '1.1.0'
	and: [ (#('linux-x86_64' 'linux-aarch64' 'macos-x86_64' 'macos-aarch64') includes: (info at: 4))
	and: [ (info at: 5) = { 1 bitShift: 17. 256. 64 bitShift: 20. 64 } ] ] ] ] ])
		ifFalse: [ fail value: 'primitiveInfo answers ' , info printString ].

term := nil ghosttyCiNew: 20 rows: 5 width: 8 height: 16 scrollback: 1000000.
(term isInteger and: [ term >= (1 bitShift: 56) and: [ term class = SmallInteger ] ])
	ifFalse: [ fail value: 'a new terminal answers ' , term printString ].
esc := String with: Character escape.
feed := [ :string | | all |
	all := string asByteArray.
	(nil ghosttyCiFeed: term bytes: all from: 1 count: all size) = all size
		ifFalse: [ fail value: 'the feed of ' , string printString ] ].

"a title, a letter in a colour of its own, a cluster (e and a combining acute accent) and an empty rest"
feed value: esc , ']2;probe' , (String with: (Character value: 7)).
feed value: esc , '[38;2;1;2;3mA' , esc , '[0me' , (String with: (Character value: 16rCC) with: (Character value: 16r81)).
header := WordArray new: 32.
grid := WordArray new: 20 * 5 * 4.
dirty := WordArray new: 5.
clusters := ByteArray new: 64.
answer := nil ghosttyCiFrame: term header: header grid: grid dirty: dirty clusters: clusters.
answer = 5 ifFalse: [ fail value: 'the first frame answers ' , answer printString ].
((grid at: 1) = 65 and: [ (grid at: 2) = 16r010203 and: [ (grid at: 5) = 101 and: [ (grid at: 9) = 0 ] ] ])
	ifFalse: [ fail value: 'the cells are ' , (grid copyFrom: 1 to: 12) printString ].
(clusters copyFrom: 1 to: 11) = #[ 1 0 0 0 3 0 0 0 101 204 129 ]
	ifFalse: [ fail value: 'the clusters are ' , clusters printString ].
answer := nil ghosttyCiFrame: term header: header grid: grid dirty: dirty clusters: clusters.
answer = 0 ifFalse: [ fail value: 'a frame without a change answers ' , answer printString ].
answer := nil ghosttyCiTitle: term.
answer = 'probe' asByteArray ifFalse: [ fail value: 'the title is ' , answer printString ].

"replies and input"
bytes := ByteArray new: 64.
feed value: esc , '[6n'.
answer := nil ghosttyCiReply: term into: bytes.
(answer = 6 and: [ (bytes copyFrom: 1 to: 6) = (esc , '[1;3R') asByteArray ])
	ifFalse: [ fail value: 'the reply is ' , answer printString , ' ' , bytes printString ].
keys := nil ghosttyCiKey: term action: 1 key: 78 modifiers: 0 consumed: 0 text: #[ ] unshifted: 0 into: bytes.
(keys = 3 and: [ (bytes copyFrom: 1 to: 3) = (esc , '[A') asByteArray ])
	ifFalse: [ fail value: 'the arrow up is ' , keys printString , ' ' , bytes printString ].
feed value: esc , '[?1000h' , esc , '[?1006h' , esc , '[?2004h'.
answer := nil ghosttyCiMouse: term action: 0 button: 1 modifiers: 0 any: true x: 20.0 y: 40.0 into: bytes.
(answer = 9 and: [ (bytes copyFrom: 1 to: 9) = (esc , '[<0;3;3M') asByteArray ])
	ifFalse: [ fail value: 'the press is ' , answer printString , ' ' , bytes printString ].
answer := nil ghosttyCiPaste: term bytes: 'ab' asByteArray into: bytes.
(answer = 14 and: [ (bytes copyFrom: 1 to: 14) = (esc , '[200~ab' , esc , '[201~') asByteArray ])
	ifFalse: [ fail value: 'the paste is ' , answer printString , ' ' , bytes printString ].

"the slowest sequence, for 100 calls or a megabyte"
slow := ByteArray new: 1 << 20.
answer := (esc , '[?3h' , esc , '[?3l') asByteArray.
1 to: slow size do: [ :i | slow at: i put: (answer at: i - 1 \\ answer size + 1) ].
feed value: esc , '[?40h'.
at := 0. calls := 0. slowest := 0.
[ at < slow size and: [ calls < 100 ] ] whileTrue: [
	ms := Time millisecondsToRun: [
		answer := nil ghosttyCiFeed: term bytes: slow from: at + 1 count: slow size - at ].
	(answer isInteger and: [ answer > 0 ]) ifFalse: [ fail value: 'a feed answers ' , answer printString ].
	at := at + answer.
	calls := calls + 1.
	slowest := slowest max: ms ].
slowest > 1000 ifTrue: [ fail value: 'a feed took ' , slowest printString , ' ms' ].

"programs: 0 END, 1 MORE, 2 RETRY, 3 WAIT"
strings := [ :all | ByteArray streamContents: [ :s | all do: [ :each | s nextPutAll: each asByteArray; nextPut: 0 ] ] ].
semaphore := Semaphore new.
index := Smalltalk registerExternalObject: semaphore.
spawn := [ :path :script |
	nil ghosttyCiSpawn: path asByteArray arguments: (strings value: { 'sh'. '-c'. script }) environment: (strings value: #( 'PATH=/bin:/usr/bin' ))
		directory: '/' asByteArray columns: 20 rows: 5 width: 160 height: 80 semaphore: index ].
runToEnd := [ :program | | code end fed |
	program > 0 ifFalse: [ fail value: 'a program does not start: ' , program printString ].
	end := Time millisecondClockValue + 10000.
	fed := 0.
	[ code := nil ghosttyCiPump: program into: term budget: 3000.
	(code isInteger and: [ Time millisecondClockValue < end ]) ifFalse: [ fail value: 'a pump answers ' , code printString ].
	fed := fed + (code bitShift: -2).
	(code bitAnd: 3) = 0 ] whileFalse: [
		(code bitAnd: 3) = 1 ifFalse: [
			semaphore waitTimeoutMilliseconds: ((code bitAnd: 3) = 2 ifTrue: [ 100 ] ifFalse: [ 5000 ]) ] ].
	fed ].
feed value: esc , 'c'.
busy := [ [ true ] whileTrue: [ ] ] forkAt: Processor userBackgroundPriority.
pty := spawn value: '/bin/sh' value: 'sleep 0.2; printf ready; exit 3'.
answer := runToEnd value: pty.
answer = 5 ifFalse: [ fail value: 'the pumps of a program fed ' , answer printString ].
answer := nil ghosttyCiStatus: pty.
answer = 3 ifFalse: [ fail value: 'the exit status is ' , answer printString ].
nil ghosttyCiFrame: term header: header grid: grid dirty: dirty clusters: clusters.
((1 to: 5) collect: [ :i | (grid at: i - 1 * 4 + 1) asCharacter ] as: String) = 'ready'
	ifFalse: [ fail value: 'the program wrote ' , (grid copyFrom: 1 to: 20) printString ].
(nil ghosttyCiRelease: pty) == true ifFalse: [ fail value: 'the release of a program' ].
pty := spawn value: '/bin/sh' value: 'sleep 0.2; exit 4'.
ms := Time millisecondsToRun: [ answer := runToEnd value: pty ].
(answer = 0 and: [ (nil ghosttyCiStatus: pty) = 4 and: [ ms < 2000 ] ])
	ifFalse: [ fail value: 'a silent program: ' , answer printString , ' bytes, ' , ms printString , ' ms' ].
nil ghosttyCiRelease: pty.
busy terminate.
answer := spawn value: '/no/such' value: ''.
answer = ((3 bitShift: 16) + 2) negated ifFalse: [ fail value: 'a program that is not there answers ' , answer printString ].
answer := nil ghosttyCiInfo last.
(answer copyFrom: 1 to: 4) = #( 1 0 0 0 ) ifFalse: [ fail value: 'the live counts are ' , answer printString ].
Smalltalk unregisterExternalObject: semaphore.

"what is refused"
answer := nil ghosttyCiFeed: term bytes: 'a string' from: 1 count: 1.
answer = #'bad argument' ifFalse: [ fail value: 'the feed of a String answers ' , answer printString ].
answer := nil ghosttyCiFrame: term header: header grid: (WordArray new: 4) dirty: dirty clusters: clusters.
answer = -3 ifFalse: [ fail value: 'a frame without room answers ' , answer printString ].
(nil ghosttyCiRelease: term) == true ifFalse: [ fail value: 'the release' ].
answer := nil ghosttyCiTitle: term.
answer = #'not found' ifFalse: [ fail value: 'a released terminal answers ' , answer printString ].
answer := nil ghosttyCiCairo: '/no/such/libcairo'.
answer = #'not found' ifFalse: [ fail value: 'a cairo that is not there answers ' , answer printString ].
answer := nil ghosttyCiPainter: 'monospace' asByteArray size: 14.0 metrics: (WordArray new: 3).
answer = #'unsupported operation' ifFalse: [ fail value: 'a painter without cairo answers ' , answer printString ].

Stdio stdout
	nextPutAll: 'GhosttyPlugin '; nextPutAll: (info at: 4);
	nextPutAll: ' '; nextPutAll: (info at: 3);
	nextPutAll: ' '; nextPutAll: info first printString;
	nextPutAll: ' ok'; nextPutAll: lineEnd;
	nextPutAll: '  (plugin '; nextPutAll: (info at: 2); nextPutAll: ', slowest sequence: '; print: at;
	nextPutAll: ' bytes in '; print: calls; nextPutAll: ' calls, the slowest '; print: slowest;
	nextPutAll: ' ms)'; nextPutAll: lineEnd; flush.
Smalltalk snapshot: false andQuit: true.
