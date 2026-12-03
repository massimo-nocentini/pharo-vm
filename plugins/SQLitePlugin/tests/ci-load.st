"Load the SQLitePlugin of the VM, as the CI jobs do with the VMMaker image, which has no SQLite
package: this file compiles its own primitive methods into Object (docs/SQLite.md, Primitive
contract).  Asks primitiveInfo (protocol 1, SQLite 3.54.1, 20 slots, the platform, the compile
options THREADSAFE=0, ENABLE_FTS5, ENABLE_RTREE, ENABLE_MATH_FUNCTIONS and ENABLE_SESSION), then:
- opens a file database in the directory SQLITE_PROBE_DIR (created if missing; default
  sqlite-probe next to the image): the file system and its locks are what differ per platform;
- creates a table whose name has a Latin-1 character, inserts a WideString and a Latin-1 value in
  a transaction with bound parameters, and reads both back in one batch;
- switches the journal to WAL and back to DELETE;
- runs an FTS5 MATCH and sqrt(2);
- checks that ATTACH of a file is refused (the plugin's hardening);
- runs an endless recursive CTE in an in-memory database with 20 ms time slices and stops after
  3 ROW answers: no call may take over 1 s (the per-call bound, not a whole run);
- checks that a released statement fails with #'not found', and closes.
Every statement has an explicit timeout of 10 s (section 10, Q4: no default timeout).  Prints

	SQLitePlugin <platform> <version> <protocol> ok

and exits 0 (no exclamation mark in this file: the chunk reader would split there); else prints
'SQLitePlugin FAILED ...' or 'SQLitePlugin did not load' (which the jobs' grep of
'SQLitePlugin native' does not match) and exits 1."

| lineEnd fail info options dir file path db mem prepare run rows name wide latin answer stmt
  values header limits calls rowAnswers slowest slices ncols start |
lineEnd := OSPlatform current lineEnding.
Object compile: 'sqliteCiInfo <primitive: ''primitiveInfo'' module: ''SQLitePlugin''> ^ nil' classified: 'probe'.
Object compile: 'sqliteCiOpen: p flags: f vfs: v <primitive: ''primitiveOpen'' module: ''SQLitePlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'sqliteCiPrepare: d sql: s from: o flags: f timeout: t info: i <primitive: ''primitivePrepare'' module: ''SQLitePlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'sqliteCiBind: s values: v kinds: k info: i <primitive: ''primitiveBind'' module: ''SQLitePlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'sqliteCiStep: s into: v max: m limits: l header: h wide: w <primitive: ''primitiveStep'' module: ''SQLitePlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'sqliteCiRelease: h <primitive: ''primitiveRelease'' module: ''SQLitePlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'sqliteCiLastError: d <primitive: ''primitiveLastError'' module: ''SQLitePlugin'' error: ec> ^ ec' classified: 'probe'.

fail := [ :message |
	Stdio stdout nextPutAll: 'SQLitePlugin FAILED '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].

info := nil sqliteCiInfo.
info ifNil: [
	Stdio stdout nextPutAll: 'SQLitePlugin did not load'; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
(info isArray and: [ info size = 20 and: [ info first = 1 and: [ (info at: 2) = 'SQLitePlugin 1.0'
	and: [ (info at: 3) = '3.54.1' and: [ (#('native' 'emscripten') includes: (info at: 5))
	and: [ (info at: 8) = 0 and: [ (info at: 19) = (1 bitShift: 20) ] ] ] ] ] ] ])
		ifFalse: [ fail value: 'primitiveInfo answers ' , info printString ].
options := info at: 9.
#('THREADSAFE=0' 'ENABLE_FTS5' 'ENABLE_RTREE' 'ENABLE_MATH_FUNCTIONS' 'ENABLE_SESSION') do: [ :each |
	(options includes: each) ifFalse: [ fail value: 'the compile options lack ' , each ] ].

"the statements: prepared with a 10 s timeout, stepped in batches of 16 rows with the default slice"
prepare := [ :connection :sql | | words handle |
	words := WordArray new: 8.
	handle := nil sqliteCiPrepare: connection sql: sql from: 0 flags: 0 timeout: 10000 info: words.
	(handle isInteger and: [ handle >= (1 bitShift: 56) ])
		ifFalse: [ fail value: 'the prepare of ' , sql printString , ' answers ' , handle printString , ' '
			, (nil sqliteCiLastError: connection) printString ].
	{ handle. words at: 3 } ].
run := [ :connection :sql :binds | | prepared handle width result |
	prepared := prepare value: connection value: sql.
	handle := prepared first.
	width := prepared second.
	binds isEmpty ifFalse: [
		answer := nil sqliteCiBind: handle values: binds asArray kinds: nil info: (WordArray new: 2).
		answer = 0 ifFalse: [ fail value: 'the bind of ' , sql printString , ' answers ' , answer printString ] ].
	result := OrderedCollection new.
	limits := WordArray new: 8.
	limits at: 2 put: 16rFFFFFFFF; at: 3 put: 10000.
	header := WordArray new: 10.
	[ values := Array new: 16 * (width max: 1).
	  answer := nil sqliteCiStep: handle into: values max: 16 limits: limits header: header wide: WideString new.
	  (answer = 100 or: [ answer = 101 ])
		ifFalse: [ fail value: sql printString , ' answers ' , answer printString , ' '
			, (nil sqliteCiLastError: connection) printString ].
	  1 to: (header at: 1) do: [ :r | result add: (values copyFrom: r - 1 * width + 1 to: r * width) ].
	  answer = 100 ] whileTrue.
	(nil sqliteCiRelease: handle) == true ifFalse: [ fail value: 'the release of a statement' ].
	result asArray ].

"a file database in the probe directory"
dir := (OSEnvironment current at: 'SQLITE_PROBE_DIR' ifAbsent: [ nil ])
	ifNil: [ FileLocator imageDirectory asFileReference / 'sqlite-probe' ]
	ifNotNil: [ :each | each asFileReference ].
dir ensureCreateDirectory.
file := dir / 'probe.db'.
#('' '-journal' '-wal' '-shm') do: [ :suffix | (dir / ('probe.db' , suffix)) ensureDelete ].
path := file fullName.
db := nil sqliteCiOpen: path flags: 2 vfs: nil.
(db isInteger and: [ db >= (1 bitShift: 56) ]) ifFalse: [ fail value: 'the open of ' , path , ' answers ' , db printString ].

"a Latin-1 table name, a WideString and a Latin-1 value, in a transaction"
name := 'citt' , (String with: (Character value: 224)).
wide := 'lambda ' , (String with: (Character value: 955)) , ' ' , (String with: (Character value: 20013)).
latin := 'caf' , (String with: (Character value: 233)).
wide isWideString ifFalse: [ fail value: 'the value is not a WideString' ].
run value: db value: 'CREATE TABLE "' , name , '" (k INTEGER PRIMARY KEY, v TEXT)' value: #().
run value: db value: 'BEGIN' value: #().
run value: db value: 'INSERT INTO "' , name , '" VALUES (?, ?)' value: { 1. wide }.
run value: db value: 'INSERT INTO "' , name , '" VALUES (?, ?)' value: { 2. latin }.
run value: db value: 'COMMIT' value: #().
rows := run value: db value: 'SELECT k, v FROM "' , name , '" ORDER BY k' value: #().
rows = { { 1. wide }. { 2. latin } } ifFalse: [ fail value: 'the rows read back are ' , rows printString ].
(rows first second isWideString and: [ rows second second isByteString ])
	ifFalse: [ fail value: 'the text classes read back' ].

"WAL and back"
rows := run value: db value: 'PRAGMA journal_mode=WAL' value: #().
rows = #(#('wal')) ifFalse: [ fail value: 'journal_mode=WAL answers ' , rows printString ].
rows := run value: db value: 'PRAGMA journal_mode=DELETE' value: #().
rows = #(#('delete')) ifFalse: [ fail value: 'journal_mode=DELETE answers ' , rows printString ].

"FTS5 and the math functions"
run value: db value: 'CREATE VIRTUAL TABLE f USING fts5(body)' value: #().
run value: db value: 'INSERT INTO f VALUES (?), (?)' value: #('the quick brown fox' 'a lazy dog').
rows := run value: db value: 'SELECT count(*) FROM f WHERE f MATCH ''quick''' value: #().
rows = #(#(1)) ifFalse: [ fail value: 'the FTS5 MATCH answers ' , rows printString ].
rows := run value: db value: 'SELECT sqrt(2)' value: #().
((rows first first - 1.4142135623730951) abs < 1.0e-12) ifFalse: [ fail value: 'sqrt(2) answers ' , rows printString ].

"ATTACH of a file is refused (SQLITE_AUTH at prepare)"
answer := nil sqliteCiPrepare: db sql: 'ATTACH ''other.db'' AS other' from: 0 flags: 0 timeout: 10000 info: (WordArray new: 8).
(answer isInteger and: [ answer > 0 and: [ answer < (1 bitShift: 56) ] ])
	ifFalse: [ fail value: 'ATTACH answers ' , answer printString ].

"an endless recursive CTE with 20 ms slices: stopped after 3 ROW answers"
mem := nil sqliteCiOpen: ':memory:' flags: 2 vfs: nil.
(mem isInteger and: [ mem >= (1 bitShift: 56) ]) ifFalse: [ fail value: 'the open of :memory: answers ' , mem printString ].
stmt := prepare value: mem value: 'WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c) SELECT x, (WITH RECURSIVE d(y) AS (SELECT 1 UNION ALL SELECT y + 1 FROM d WHERE y < 2000 + x % 2) SELECT count(*) FROM d) FROM c'.
ncols := stmt second.
stmt := stmt first.
limits := WordArray new: 8.
limits at: 2 put: 20; at: 3 put: 10000.
header := WordArray new: 10.
calls := 0. rowAnswers := 0. slowest := 0. slices := 0. start := 0.
[ | ms |
	values := Array new: 4096 * ncols.
	ms := Time millisecondsToRun: [
		answer := nil sqliteCiStep: stmt into: values max: 4096 limits: limits header: header wide: WideString new ].
	calls := calls + 1.
	slowest := slowest max: ms.
	answer = 100 ifFalse: [ fail value: 'the sliced query answers ' , answer printString , ' at call ' , calls printString ].
	rowAnswers := rowAnswers + 1.
	((header at: 2) bitAnd: 1) = 1 ifTrue: [ slices := slices + 1 ].
	(values at: 1) = (start + 1) ifFalse: [ fail value: 'the sliced query resumed at ' , (values at: 1) printString ].
	start := start + (header at: 1).
	rowAnswers < 3 ] whileTrue.
slowest > 1000 ifTrue: [ fail value: 'a sliced call took ' , slowest printString , ' ms' ].

"a released statement fails with #'not found'"
(nil sqliteCiRelease: stmt) == true ifFalse: [ fail value: 'the release of the sliced statement' ].
answer := nil sqliteCiStep: stmt into: (Array new: 2) max: 1 limits: limits header: header wide: WideString new.
answer = #'not found' ifFalse: [ fail value: 'a released statement answers ' , answer printString ].

(nil sqliteCiRelease: mem) == true ifFalse: [ fail value: 'the release of :memory:' ].
(nil sqliteCiRelease: db) == true ifFalse: [ fail value: 'the release of the file database' ].
#('' '-journal' '-wal' '-shm') do: [ :suffix | (dir / ('probe.db' , suffix)) ensureDelete ].

Stdio stdout
	nextPutAll: 'SQLitePlugin '; nextPutAll: (info at: 5);
	nextPutAll: ' '; nextPutAll: (info at: 3);
	nextPutAll: ' '; nextPutAll: info first printString;
	nextPutAll: ' ok'; nextPutAll: lineEnd;
	nextPutAll: '  (host '; nextPutAll: (info at: 6); nextPutAll: ', sliced query: '; print: calls;
	nextPutAll: ' calls, '; print: start; nextPutAll: ' rows, '; print: slices; nextPutAll: ' ended by the slice, slowest ';
	print: slowest; nextPutAll: ' ms)'; nextPutAll: lineEnd; flush.
Smalltalk snapshot: false andQuit: true.
