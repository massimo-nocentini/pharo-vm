"Lane 88-sqlite: the SUnit tests of SQLite, a time-sliced scan of a million rows, or the deep SQL
 shapes at the stack clamps.

	SQLITE_LANE_STEP=suite SQLITE_LANE_DIR=<dir> pharo --headless Pharo.image --no-default-preferences st --quit sqlite-lane.st

 On an image into which plugins/SQLitePlugin/tests/load-sqlite.st loaded the groups Core and Tests
 of BaselineOfSQLite.  SQLITE_LANE_STEP is suite (the default, also when the environment cannot be
 read, as in the REPL of the web check, which evaluates this file and prints the same lines),
 slice or stack.  SQLITE_LANE_DIR is the directory of the file databases (the check's own
 directory on node; /tmp, in memory, by default, as on the web VM).  Every connection this file
 opens has an explicit timeout (there is no default timeout, docs/SQLite.md).

 suite runs the test classes of the package SQLite-Tests and prints

	SQLite: free old space before <bytes>
	SQLite-Tests: <run> run, <failures> failures, <errors> errors, <skipped> skipped, plugin <platform> <host> <persistence>
	SQLite: export 40 MiB ok, <bytes> bytes, build <ms> ms, export <ms> ms, import <ms> ms, check <ms> ms
	SQLite: free old space after <bytes>
	SQLite: grow 64 MiB ok, free old space <bytes>

 (the platform, host and persistence of the plugin, nil without it: the tests of the plugin skip
 themselves without it, and a skipped test is no failure), then each test that failed, raised an
 error or was skipped, as 'failed Class>>#selector', 'error ...' or 'skipped ...', one per line.
 The export line is the round trip of docs/SQLite.md (WebAssembly): a file database of at least
 40 MiB in SQLITE_LANE_DIR, built by one statement, exported by exportBytes (a backup into a
 temporary file, in /tmp on WebAssembly) and imported by SQLite fromBytes:, whose rows must be
 the same, and whose file is gone after its close; SQLite's heap is 64 MiB on WebAssembly, and a
 serialize of such a database would fail ('SQLite: export 40 MiB FAILED <why>' otherwise).  The
 C heap of the plugin never shrinks and grows into the window that old space needs, so after all
 that Smalltalk growMemoryByAtLeast: 64 MiB must still succeed ('SQLite: grow 64 MiB FAILED <why>'
 otherwise).

 slice runs, through the primitives, the query of docs/SQLite.md (Blocking, time slices and
 timeouts) that sets the threshold of the lane: a file database in SQLITE_LANE_DIR with a table of
 1,000,000 rows (x, random()) built by one recursive CTE, read by SELECT x, r FROM t ORDER BY r in
 batches of 256 rows with the plugin's default time slice (20 ms on WebAssembly) and byte cap, the
 first call of which runs the whole sort.  A process of priority 50 counts the 2 ms Delays it
 waits from the second call on.  Then SELECT count(DISTINCT r) FROM t, a connection with a
 timeout of 100 ms: SQLiteTimeout, after the time it printed.  It prints

	SQLite slice: <rows> rows, <calls> calls, build <ms> ms, first <us> us, slowest <us> us, sliced <n>, ticks <n>, statistics <n>, timeout after <ms> ms

 or 'SQLite slice FAILED <why>'; the lane checks the slowest call after the first against its
 threshold, that the ticks advanced, and the time of the cut.

 stack runs the deep shapes of plugins/SQLitePlugin/tests/stacktest.c (the stack-wasm lane of
 run-c-tests.sh) through SQLite in the VM itself, at the clamps that primitiveInfo answers: LIKE
 and GLOB at the pattern cap and one pair above it (refused), the view chain at EXPR_DEPTH - 2 and
 beyond it (refused), the parser's own depths, JSON 1000 levels, the compound SELECTs of 500 terms,
 CTE chains and FROM- and scalar-subquery nesting of 250, 1000 and 4000, abs() nested to
 EXPR_DEPTH - 2, a recursive trigger at TRIGGER_DEPTH and one frame deeper (refused), chains of
 distinct triggers and of ON DELETE CASCADE foreign keys at TRIGGER_DEPTH and above it (refused), a
 chain of virtual generated columns at the COLUMN cap and above it (refused), the three nested (a
 trigger chain whose last trigger reads the column chain through a view chain at EXPR_DEPTH - 2),
 and FTS5's parentheses and long expressions.  Every
 case answers its rows or fails with an SQLiteError; an expected answer (DONE, or SQLITE_ERROR) is
 checked where stacktest.c checks one.  It prints a line per case and

	SQLite stack: <cases> cases, <failures> failures, LIKE_PATTERN_LENGTH <n>, EXPR_DEPTH <n>, COLUMN <n>, TRIGGER_DEPTH <n>

 The lane runs it with node --liftoff-only --stack-size=900 (NODE_OPTIONS_WASM): an overflow
 would trap the VM.

 The classes go through the globals, so that the file compiles on any image.  No exclamation mark
 in this file: the chunk reader of st would split there."

| out lineEnd step dir environment sqlite primitives info testCase classes suite result free grown line
  roundTrip slice stack |
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
environment := [ :name | [ OSEnvironment current at: name ifAbsent: [ nil ] ] on: Error do: [ :error | nil ] ].
step := environment value: 'SQLITE_LANE_STEP'.
(step isNil or: [ step isEmpty ]) ifTrue: [ step := 'suite' ].
dir := environment value: 'SQLITE_LANE_DIR'.
dir := (dir isNil or: [ dir isEmpty ]) ifTrue: [ '/tmp' asFileReference ] ifFalse: [ dir asFileReference ].
dir ensureCreateDirectory.
sqlite := Smalltalk globals at: #SQLite.
primitives := Smalltalk globals at: #SQLitePrimitives.
info := primitives pluginInfo.

"the 40 MiB round trip: nil, or why it failed"
roundTrip := [
	| file db imported bytes rows importedRows importedPath build export import check |
	file := dir / 'roundtrip.db'.
	#( '' '-journal' '-wal' '-shm' ) do: [ :suffix | (dir / ('roundtrip.db' , suffix)) ensureDelete ].
	db := sqlite open: file.
	[
		db timeout: 60 seconds.
		build := Time millisecondsToRun: [
			db execute: 'CREATE TABLE t(k INTEGER PRIMARY KEY, b BLOB)'.
			db execute: 'WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 10300) INSERT INTO t SELECT x, randomblob(4000) FROM c' ].
		rows := db rowsOf: 'SELECT k, b FROM t WHERE k IN (1, 4321, 10300) ORDER BY k'.
		export := Time millisecondsToRun: [ bytes := db exportBytes ] ] ensure: [ db close ].
	bytes size < (40 * 1024 * 1024)
		ifTrue: [ 'the export has ' , bytes size printString , ' bytes' ]
		ifFalse: [
			import := Time millisecondsToRun: [ imported := sqlite fromBytes: bytes ].
			importedPath := imported path.
			[
				imported timeout: 60 seconds.
				check := Time millisecondsToRun: [
					importedRows := imported rowsOf: 'SELECT k, b FROM t WHERE k IN (1, 4321, 10300) ORDER BY k'.
					line := imported valueOf: 'PRAGMA quick_check' ] ] ensure: [ imported close ].
			#( '' '-journal' '-wal' '-shm' ) do: [ :suffix | (dir / ('roundtrip.db' , suffix)) ensureDelete ].
			bytes := bytes size.
			(rows size = 3 and: [ importedRows = rows ])
				ifFalse: [ 'the rows read back differ: ' , importedRows size printString , ' rows' ]
				ifTrue: [
					line = 'ok'
						ifFalse: [ 'quick_check answers ' , line printString ]
						ifTrue: [
							(importedPath notNil and: [ importedPath asFileReference exists ])
								ifTrue: [ 'the file of fromBytes: is still there: ' , importedPath asString ]
								ifFalse: [
									out
										nextPutAll: 'SQLite: export 40 MiB ok, '; print: bytes;
										nextPutAll: ' bytes, build '; print: build;
										nextPutAll: ' ms, export '; print: export;
										nextPutAll: ' ms, import '; print: import;
										nextPutAll: ' ms, check '; print: check;
										nextPutAll: ' ms'; nextPutAll: lineEnd; flush.
									nil ] ] ] ] ].

slice := [
	| fail path db prepare run stmt ncols limits header values answer calls rows first slowest sliced
	  ticks ticker before stats build sum previous timedOut connection |
	fail := [ :why |
		out nextPutAll: 'SQLite slice FAILED '; nextPutAll: why; nextPutAll: lineEnd; flush.
		Smalltalk exitFailure ].
	info ifNil: [ fail value: 'no plugin' ].
	path := (dir / 'slice.db') fullName.
	#( '' '-journal' '-wal' '-shm' ) do: [ :suffix | (dir / ('slice.db' , suffix)) ensureDelete ].
	db := primitives primOpen: path flags: 2 vfs: nil.
	(primitives isHandle: db) ifFalse: [ fail value: 'the open of ' , path , ' answers ' , db printString ].
	prepare := [ :sql | | words handle |
		words := WordArray new: 8.
		handle := primitives primPrepare: db sql: sql from: 0 flags: 0 timeout: 60000 info: words.
		(primitives isHandle: handle) ifFalse: [
			fail value: 'the prepare of ' , sql , ' answers ' , handle printString , ' ' , (primitives primLastError: db) printString ].
		{ handle. words at: 3 } ].
	"limits: the default byte cap, the platform's default slice, a timeout of 60 s"
	limits := WordArray new: 8.
	limits at: 2 put: 16rFFFFFFFF; at: 3 put: 60000.
	header := WordArray new: 10.
	run := [ :sql | | prepared |
		prepared := prepare value: sql.
		[ answer := primitives primStep: prepared first into: (Array new: 256 * (prepared second max: 1)) max: 256
			limits: limits header: header wide: WideString new.
		  answer = 100 ] whileTrue.
		answer = 101 ifFalse: [ fail value: sql , ' answers ' , answer printString , ' ' , (primitives primLastError: db) printString ].
		primitives primRelease: prepared first ].
	build := Time millisecondsToRun: [
		run value: 'CREATE TABLE t(x INTEGER, r INTEGER)'.
		run value: 'WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 1000000) INSERT INTO t SELECT x, random() FROM c' ].
	stmt := prepare value: 'SELECT x, r FROM t ORDER BY r'.
	ncols := stmt second.
	stmt := stmt first.
	before := primitives primStatistics at: 11.
	ticks := 0.
	ticker := [ [ (Delay forMilliseconds: 2) wait. ticks := ticks + 1 ] repeat ] forkAt: 50.
	calls := 0. rows := 0. first := nil. slowest := 0. sliced := 0. sum := 0. previous := nil.
	[ | us |
		values := Array new: 256 * ncols.
		us := Time microsecondClockValue.
		answer := primitives primStep: stmt into: values max: 256 limits: limits header: header wide: WideString new.
		us := Time microsecondClockValue - us.
		calls := calls + 1.
		first
			ifNil: [ first := us. ticks := 0 ]
			ifNotNil: [ slowest := slowest max: us ].
		(answer = 100 or: [ answer = 101 ]) ifFalse: [
			ticker terminate.
			fail value: 'the scan answers ' , answer printString , ' at call ' , calls printString ].
		((header at: 2) bitAnd: 1) = 1 ifTrue: [ sliced := sliced + 1 ].
		1 to: (header at: 1) do: [ :i | | r |
			sum := sum + (values at: i - 1 * ncols + 1).
			r := values at: i - 1 * ncols + 2.
			(previous notNil and: [ r < previous ]) ifTrue: [
				ticker terminate.
				fail value: 'the rows are not in order at row ' , (rows + i) printString ].
			previous := r ].
		rows := rows + (header at: 1).
		answer = 100 ] whileTrue.
	ticker terminate.
	stats := (primitives primStatistics at: 11) - before.
	primitives primRelease: stmt.
	primitives primRelease: db.
	(rows = 1000000 and: [ sum = 500000500000 ]) ifFalse: [
		fail value: 'the scan read ' , rows printString , ' rows, sum ' , sum printString ].
	"a long aggregate cut by a timeout of 100 ms, through SQLite"
	connection := sqlite open: path.
	[
		connection timeout: (Duration milliSeconds: 100).
		timedOut := Time millisecondsToRun: [
			answer := [ connection valueOf: 'SELECT count(DISTINCT r) FROM t'. #finished ]
				on: (Smalltalk globals at: #SQLiteTimeout)
				do: [ :error | error return: #timeout ] ] ] ensure: [ connection close ].
	answer = #timeout ifFalse: [ fail value: 'count(DISTINCT r) finished within 100 ms' ].
	#( '' '-journal' '-wal' '-shm' ) do: [ :suffix | (dir / ('slice.db' , suffix)) ensureDelete ].
	out
		nextPutAll: 'SQLite slice: '; print: rows; nextPutAll: ' rows, ';
		print: calls; nextPutAll: ' calls, build ';
		print: build; nextPutAll: ' ms, first ';
		print: first; nextPutAll: ' us, slowest ';
		print: slowest; nextPutAll: ' us, sliced ';
		print: sliced; nextPutAll: ', ticks ';
		print: ticks; nextPutAll: ', statistics ';
		print: stats; nextPutAll: ', timeout after ';
		print: timedOut; nextPutAll: ' ms'; nextPutAll: lineEnd; flush.
	Smalltalk snapshot: false andQuit: true ].

stack := [
	| fail caps likeCap depth columns triggers cases repeat failures triggerChain columnChain |
	fail := [ :why |
		out nextPutAll: 'SQLite stack FAILED '; nextPutAll: why; nextPutAll: lineEnd; flush.
		Smalltalk exitFailure ].
	info ifNil: [ fail value: 'no plugin' ].
	caps := primitives primInfo at: 17.
	likeCap := caps at: 9.
	depth := caps at: 4.
	columns := caps at: 3.
	triggers := caps at: 11.
	"CREATE TABLE t0 .. tn, each insert into t(i - 1) inserting into ti"
	triggerChain := [ :n | String streamContents: [ :s |
		s nextPutAll: 'CREATE TABLE t0(x);'.
		1 to: n do: [ :i |
			s nextPutAll: 'CREATE TABLE t'; print: i; nextPutAll: '(x); CREATE TRIGGER g'; print: i;
				nextPutAll: ' AFTER INSERT ON t'; print: i - 1; nextPutAll: ' BEGIN INSERT INTO t'; print: i;
				nextPutAll: ' VALUES(new.x); END;' ] ] ].
	"the columns g0 .. g(n-1) of CREATE TABLE c, each a virtual one of the previous"
	columnChain := [ :n | String streamContents: [ :s |
		s nextPutAll: 'CREATE TABLE c(g0'.
		1 to: n - 1 do: [ :i | s nextPutAll: ', g'; print: i; nextPutAll: ' AS (g'; print: i - 1; nextPutAll: ' + 1)' ].
		s nextPutAll: ')' ] ].
	"{ pre. unit. n. mid. post }: pre, n copies of unit, mid, n copies of post"
	repeat := [ :parts | | pre unit n mid post |
		pre := parts first. unit := parts second. n := parts third. mid := parts fourth. post := parts fifth.
		String new: pre size + (n * (unit size + post size)) + mid size streamContents: [ :s |
			s nextPutAll: pre.
			n timesRepeat: [ s nextPutAll: unit ].
			s nextPutAll: mid.
			n timesRepeat: [ s nextPutAll: post ] ] ].
	"{ label. setup or nil. sql. expected: 0 any clean answer, 101 DONE, 1 SQLITE_ERROR }"
	cases := OrderedCollection new.
	#( 'LIKE' 'GLOB' ) do: [ :op | | any |
		any := op = 'LIKE' ifTrue: [ '%' ] ifFalse: [ '*' ].
		likeCap // 2 - 1 to: likeCap // 2 do: [ :pairs |
			cases add: {
				op , ' of ' , (2 * pairs + 2) printString , ' characters'.
				nil.
				'SELECT printf(''%.*c'', ' , (10 * likeCap) printString , ', ''a'') || ''b'' ' , op , ' '''
					, (repeat value: { ''. any , 'a'. pairs. ''. '' }) , any , 'c'''.
				pairs < (likeCap // 2) ifTrue: [ 101 ] ifFalse: [ 1 ] } ] ].
	{ depth - 2. depth + 10 } do: [ :n |
		cases add: {
			'view chain ' , n printString.
			String streamContents: [ :s |
				s nextPutAll: 'CREATE VIEW v0 AS SELECT 1 AS x;'.
				1 to: n - 1 do: [ :i |
					s nextPutAll: 'CREATE VIEW v'; print: i; nextPutAll: ' AS SELECT x FROM v'; print: i - 1; nextPutAll: ';' ] ].
			'SELECT x FROM v' , (n - 1) printString.
			n < depth ifTrue: [ 101 ] ifFalse: [ 1 ] } ].
	cases add: { '(1+(1+...)) 831 deep'. nil. repeat value: { 'SELECT '. '(1+'. 831. '1'. ')' }. 0 }.
	cases add: { '((...(1)...)) 2,493 deep'. nil. repeat value: { 'SELECT '. '('. 2493. '1'. ')' }. 101 }.
	cases add: { 'json_valid of 1000 nested arrays'. nil. (repeat value: { 'SELECT json_valid('''. '['. 1000. '1'. ']' }) , ''')'. 0 }.
	cases add: { 'json_extract of 1000 nested arrays'. nil. (repeat value: { 'SELECT json_extract('''. '['. 1000. '1'. ']' }) , ''', ''$'')'. 0 }.
	#( ' UNION ALL SELECT 1' ' UNION SELECT 1' ' EXCEPT SELECT 1' ) do: [ :op |
		#( false true ) do: [ :order |
			cases add: {
				'compound 500:' , op , (order ifTrue: [ ' ORDER BY' ] ifFalse: [ '' ]).
				nil.
				(repeat value: { 'SELECT 1'. op. 499. ''. '' }) , (order ifTrue: [ ' ORDER BY 1' ] ifFalse: [ '' ]).
				0 } ] ].
	#( 250 1000 4000 ) do: [ :n |
		cases add: {
			'CTE chain ' , n printString.
			nil.
			String streamContents: [ :s |
				s nextPutAll: 'WITH c0(x) AS (SELECT 1)'.
				1 to: n - 1 do: [ :i | s nextPutAll: ', c'; print: i; nextPutAll: '(x) AS (SELECT x FROM c'; print: i - 1; nextPutAll: ')' ].
				s nextPutAll: ' SELECT x FROM c'; print: n - 1 ].
			0 } ].
	#( 250 1000 4000 ) do: [ :n |
		cases add: { 'FROM-subquery nesting ' , n printString. nil. repeat value: { ''. 'SELECT * FROM ('. n. 'SELECT 1'. ')' }. 0 } ].
	#( 250 1000 4000 ) do: [ :n |
		cases add: { 'scalar subquery nesting ' , n printString. nil. repeat value: { 'SELECT '. '(SELECT '. n. '1'. ')' }. 0 } ].
	cases add: { 'abs(abs(...)) ' , (depth - 2) printString. nil. repeat value: { 'SELECT '. 'abs('. depth - 2. '1'. ')' }. 0 }.
	#( 0 1 ) do: [ :k |
		cases add: {
			'recursive trigger of ' , (triggers - 1 + k) printString , ' frames'.
			'PRAGMA recursive_triggers=1; CREATE TABLE t(n); CREATE TRIGGER tr AFTER INSERT ON t WHEN new.n < '
				, (triggers + k) printString , ' BEGIN INSERT INTO t VALUES(new.n + 1); END;'.
			'INSERT INTO t VALUES(1)'.
			k = 0 ifTrue: [ 101 ] ifFalse: [ 1 ] } ].
	{ triggers. triggers + 1 } do: [ :n |
		cases add: {
			'chain of ' , n printString , ' triggers'.
			triggerChain value: n.
			'INSERT INTO t0 VALUES(1)'.
			n = triggers ifTrue: [ 101 ] ifFalse: [ 1 ] } ].
	{ triggers. triggers + 1 } do: [ :n |
		cases add: {
			'ON DELETE CASCADE chain of ' , n printString.
			String streamContents: [ :s |
				s nextPutAll: 'PRAGMA foreign_keys=ON; CREATE TABLE t0(x INTEGER PRIMARY KEY); INSERT INTO t0 VALUES(1);'.
				1 to: n do: [ :i |
					s nextPutAll: 'CREATE TABLE t'; print: i; nextPutAll: '(x INTEGER PRIMARY KEY REFERENCES t';
						print: i - 1; nextPutAll: '(x) ON DELETE CASCADE);' ] ].
			'DELETE FROM t0'.
			n = triggers ifTrue: [ 101 ] ifFalse: [ 1 ] } ].
	cases add: {
		'generated-column chain of ' , columns printString.
		(columnChain value: columns) , '; INSERT INTO c(g0) VALUES(1)'.
		'SELECT g' , (columns - 1) printString , ' FROM c'.
		101 }.
	cases add: { 'generated-column chain of ' , (columns + 1) printString. nil. columnChain value: columns + 1. 1 }.
	cases add: {
		triggers printString , ' triggers, ' , (depth - 2) printString , ' views, ' , columns printString , ' columns'.
		String streamContents: [ :s |
			s nextPutAll: 'CREATE TABLE z(x);'; nextPutAll: (columnChain value: columns);
				nextPutAll: '; INSERT INTO c(g0) VALUES(1); CREATE VIEW v0 AS SELECT g'; print: columns - 1;
				nextPutAll: ' AS x FROM c LIMIT 1;'.
			1 to: depth - 3 do: [ :i |
				s nextPutAll: 'CREATE VIEW v'; print: i; nextPutAll: ' AS SELECT x FROM v'; print: i - 1; nextPutAll: ' LIMIT 1;' ].
			s nextPutAll: (triggerChain value: triggers - 1);
				nextPutAll: 'CREATE TRIGGER last AFTER INSERT ON t'; print: triggers - 1;
				nextPutAll: ' BEGIN INSERT INTO z SELECT x FROM v'; print: depth - 3; nextPutAll: '; END;' ].
		'INSERT INTO t0 VALUES(1)'.
		101 }.
	cases add: {
		'FTS5 MATCH, 1000 nested parentheses'.
		'CREATE VIRTUAL TABLE f USING fts5(c); INSERT INTO f VALUES(''a b'')'.
		(repeat value: { 'SELECT * FROM f WHERE f MATCH '''. '('. 1000. 'a'. ')' }) , ''''.
		1 }.
	cases add: {
		'FTS5 MATCH a NOT a ... 2000 terms'.
		'CREATE VIRTUAL TABLE f USING fts5(c); INSERT INTO f VALUES(''a b'')'.
		(repeat value: { 'SELECT * FROM f WHERE f MATCH ''a'. ' NOT a'. 2000. ''. '' }) , ''''.
		1 }.
	failures := 0.
	cases do: [ :case | | db code message ok |
		code := 101.
		message := ''.
		db := sqlite memory.
		[
			db timeout: 60 seconds.
			case second ifNotNil: [ :setup | db execute: setup ].
			[ db rowsOf: case third ]
				on: (Smalltalk globals at: #SQLiteError)
				do: [ :error |
					code := error code.
					message := error messageText ] ] ensure: [ db close ].
		ok := (code isInteger and: [ code = 101 or: [ code > 0 ] ])
			and: [ case fourth = 0 or: [ case fourth = code ] ].
		ok ifFalse: [ failures := failures + 1. out nextPutAll: 'FAILED: ' ].
		out
			nextPutAll: case first; nextPutAll: ': answer '; print: code;
			nextPutAll: ' '; nextPutAll: (message ifNil: [ '' ]) asString; nextPutAll: lineEnd; flush ].
	out
		nextPutAll: 'SQLite stack: '; print: cases size; nextPutAll: ' cases, ';
		print: failures; nextPutAll: ' failures, LIKE_PATTERN_LENGTH ';
		print: likeCap; nextPutAll: ', EXPR_DEPTH ';
		print: depth; nextPutAll: ', COLUMN ';
		print: columns; nextPutAll: ', TRIGGER_DEPTH ';
		print: triggers; nextPutAll: lineEnd; flush.
	failures = 0 ifFalse: [ Smalltalk exitFailure ].
	Smalltalk snapshot: false andQuit: true ].

step = 'slice' ifTrue: [ slice value ].
step = 'stack' ifTrue: [ stack value ].

free := [ :what |
	out
		nextPutAll: 'SQLite: free old space ';
		nextPutAll: what;
		nextPutAll: ' ';
		print: (Smalltalk vm parameterAt: 54);
		nextPutAll: lineEnd;
		flush ].
free value: 'before'.
testCase := Smalltalk globals at: #TestCase.
classes := (Smalltalk globals allClasses select: [ :each |
	each package notNil
		and: [ each package name asString = 'SQLite-Tests'
		and: [ (each inheritsFrom: testCase)
		and: [ each isAbstract not ] ] ] ])
	asSortedCollection: [ :a :b | a name <= b name ].
suite := TestSuite named: 'SQLite-Tests'.
classes do: [ :each | suite addTests: each suite tests ].
result := suite run.
out
	nextPutAll: 'SQLite-Tests: ';
	print: result runCount;
	nextPutAll: ' run, ';
	print: result failureCount;
	nextPutAll: ' failures, ';
	print: result errorCount;
	nextPutAll: ' errors, ';
	print: result skippedCount;
	nextPutAll: ' skipped, plugin '.
info
	ifNil: [ out nextPutAll: 'nil' ]
	ifNotNil: [ out print: (info at: 5); nextPutAll: ' '; print: sqlite host; nextPutAll: ' '; print: sqlite persistence ].
out nextPutAll: lineEnd; flush.
info ifNotNil: [
	line := [ roundTrip value ] on: Error do: [ :error | error class name , ': ' , error messageText asString ].
	line ifNotNil: [ out nextPutAll: 'SQLite: export 40 MiB FAILED '; nextPutAll: line; nextPutAll: lineEnd; flush ] ].
free value: 'after'.
grown := [ Smalltalk growMemoryByAtLeast: 64 * 1024 * 1024. nil ]
	on: Error
	do: [ :error | error description ].
line := grown
	ifNil: [ 'SQLite: grow 64 MiB ok, free old space ' , (Smalltalk vm parameterAt: 54) printString ]
	ifNotNil: [ :why | 'SQLite: grow 64 MiB FAILED ' , why ].
out nextPutAll: line; nextPutAll: lineEnd.
{ 'failed' -> result failures. 'error' -> result errors. 'skipped' -> result skipped } do: [ :kind |
	kind value asArray do: [ :each |
		out
			nextPutAll: kind key;
			nextPutAll: ' ';
			nextPutAll: each printString;
			nextPutAll: lineEnd ] ].
out flush.
