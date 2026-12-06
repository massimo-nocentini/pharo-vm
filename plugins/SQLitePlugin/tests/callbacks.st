"WP-D3 (Phase 2 SPEC 4.4, 4.5, 7): the SQLitePlugin's callbacks on a real VM, through the
 primitives (WP-D4 makes the API of sqlite.st's group Callbacks).  A headless script for a
 Pharo 12-15 image on a VM with the plugin; it saves nothing.  It defines its own operation class
 with the slot layout and the run: loop of SPEC 4.3 (WP-D2 makes the real CallbackKitOperation in
 vm-plugins-primitives.st) and a class with the plugin's primitives, runs the cases and prints one
 line each, then 'RESULT <passed> passed <failed> failed'."
| out passed failed prims opClass newOp check run fetch fetchAll prepare db stmt rows r t0 info
  registry tag tags limits seen sem proc sum acc echoed plain ok show |
out := Stdio stdout.
passed := 0. failed := 0.

(Object << #SLCBOperation)
	slots: { #id. #primitives. #buffers. #requestTag. #requestArgs. #requestSeq. #answer. #answerSeq. #wideProto. #registry. #session };
	package: 'SQLitePluginCallbackTests';
	install.
(Object << #SLCBPrimitives) package: 'SQLitePluginCallbackTests'; install.
(Object << #SLCBWholeArgs) slots: { #block }; package: 'SQLitePluginCallbackTests'; install.
#( 'block: aBlock
	block := aBlock'
'valueWithArguments: anArray
	^ block value: anArray' ) do: [ :s | (Smalltalk at: #SLCBWholeArgs) compile: s ].
opClass := Smalltalk at: #SLCBOperation.
#( 'initialize
	id := 0. requestSeq := 0. answerSeq := 0. wideProto := WideString new'
'registry: anArray
	registry := anArray'
'primitives: aClass
	primitives := aClass'
'id
	^ id'
'buffers
	^ buffers'
'hasUnansweredRequest
	^ requestSeq ~= answerSeq'
'answerPendingRequest
	answer := (registry at: requestTag) valueWithArguments: requestArgs.
	answerSeq := requestSeq'
'close
	^ primitives primCallbackClose: self'
'run: aSendBlock
	| result |
	^ [ [ self hasUnansweredRequest
	          ifTrue: [ self answerPendingRequest ]
	          ifFalse: [ requestArgs isInteger ifTrue: [
		          Smalltalk garbageCollect < requestArgs ifTrue: [ Smalltalk growMemoryByAtLeast: requestArgs ] ] ].
	      (result := aSendBlock value) == self ] whileTrue.
	    result ] ifCurtailed: [ self close ]' ) do: [ :s | opClass compile: s ].
#( 'primOpen: path flags: flags vfs: vfs
	<primitive: ''primitiveOpen'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primPrepare: db sql: sql from: offset flags: flags timeout: ms info: infoWords op: op
	<primitive: ''primitivePrepare'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primStep: stmt into: values max: maxRows limits: limitsWords header: headerWords wide: wideProto op: op
	<primitive: ''primitiveStep'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primStep: stmt into: values max: maxRows limits: limitsWords header: headerWords wide: wideProto
	<primitive: ''primitiveStep'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primRelease: h
	<primitive: ''primitiveRelease'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primReleaseAll
	<primitive: ''primitiveReleaseAll'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primReset: stmt clear: aBoolean
	<primitive: ''primitiveReset'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primCreateFunction: db name: name arguments: n flags: flags kind: kind tag: tag
	<primitive: ''primitiveCreateFunction'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primCreateCollation: db name: name tag: tag
	<primitive: ''primitiveCreateCollation'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primSetAuthorizer: db tag: tag
	<primitive: ''primitiveSetAuthorizer'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primSetProgress: db period: ms tag: tag
	<primitive: ''primitiveSetProgress'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primCallbackClose: anOp
	<primitive: ''primitiveCallbackClose'' module: ''SQLitePlugin'' error: ec>
	^ ec'
'primCallbackInfo
	<primitive: ''primitiveCallbackInfo'' module: ''SQLitePlugin'' error: ec>
	^ ec' ) do: [ :s | (Smalltalk at: #SLCBPrimitives) class compile: s ].
prims := Smalltalk at: #SLCBPrimitives.

"(an Array's printString fails in some of these headless images: the elements one by one)"
show := [ :x | x isArray
	ifTrue: [ String streamContents: [ :s | s nextPutAll: '#('. x do: [ :e | s nextPutAll: (show value: e) ] separatedBy: [ s space ]. s nextPut: $) ] ]
	ifFalse: [ x printString ] ].
registry := Array new: 32.
tags := Dictionary new.
tag := [ :name :aBlock | | i | i := tags at: name ifAbsentPut: [ tags size + 1 ]. registry at: i put: aBlock. i ].
newOp := [ opClass new registry: registry; primitives: prims; yourself ].
check := [ :label :aBlock | | ok |
	ok := [ aBlock value ] on: Error do: [ :e | out nextPutAll: '  (error: '; nextPutAll: e description; nextPutAll: ')'; lf. false ].
	ok == true
		ifTrue: [ passed := passed + 1. out nextPutAll: 'PASS ' ]
		ifFalse: [ failed := failed + 1. out nextPutAll: 'FAIL ' ].
	out nextPutAll: label; lf; flush ].
limits := [ :sliceMs :timeoutMs | | w | w := WordArray new: 8. w at: 2 put: sliceMs; at: 3 put: timeoutMs. w ].
"prepare with an op: the handle (or a code)"
prepare := [ :aDb :sql | | op |
	op := newOp value.
	op run: [ prims primPrepare: aDb sql: sql from: 0 flags: 0 timeout: 10000 info: (WordArray new: 8) op: op ] ].
"one step with an op: { answer. header. rows (Arrays) }"
fetch := [ :aStmt :ncols :max :lims | | values header op status |
	values := Array new: max * ncols.
	header := WordArray new: 10.
	op := newOp value.
	status := op run: [ prims primStep: aStmt into: values max: max limits: lims header: header wide: WideString new op: op ].
	{ status. header. (1 to: (header at: 1)) collect: [ :i | values copyFrom: i - 1 * ncols + 1 to: i * ncols ] } ].
fetchAll := [ :aStmt :ncols :max :lims | | all one |
	all := OrderedCollection new.
	[ one := fetch value: aStmt value: ncols value: max value: lims. all addAll: (one at: 3). (one at: 1) = 100 ] whileTrue.
	{ one at: 1. all asArray } ].
run := [ :sql | | s | s := prepare value: db value: sql. (fetchAll value: s value: 1 value: 16 value: (limits value: 0 value: 0)) in: [ :a | prims primRelease: s. a first ] ].

info := prims primCallbackInfo.
out nextPutAll: 'VM: '; nextPutAll: Smalltalk vm version lines first; lf; nextPutAll: 'info: '; nextPutAll: (show value: info); lf; flush.
check value: 'primCallbackInfo: the coroutine backend, the kinds SQLite step and SQLite prepare (4 MiB)' value: [
	(info at: 1) = 'coroutine' and: [ (info at: 6) = #( #('SQLite step' 4194304) #('SQLite prepare' 4194304) ) ] ].

db := prims primOpen: ':memory:' flags: 2 vfs: nil.
run value: 'CREATE TABLE t(x INTEGER, s TEXT)'.
run value: 'INSERT INTO t VALUES (1, ''b''), (2, ''a''), (3, ''c'')'.
run value: 'CREATE TABLE g(k INTEGER, x INTEGER)'.
run value: 'WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 3000) INSERT INTO g SELECT i % 7, i FROM c'.

check value: 'DC-6: a connection without callbacks takes the old path, the op is untouched' value: [ | op values header s |
	s := prepare value: db value: 'SELECT x FROM t ORDER BY x'.
	op := newOp value. values := Array new: 4. header := WordArray new: 10.
	r := prims primStep: s into: values max: 4 limits: (limits value: 0 value: 0) header: header wide: WideString new op: op.
	prims primRelease: s.
	r = 101 and: [ values = #(1 2 3 nil) and: [ op id = 0 and: [ op buffers isNil ] ] ] ].

check value: 'functions: every kind of value both ways' value: [ | ans |
	prims primCreateFunction: db name: 'echo' arguments: 1 flags: 0 kind: 0 tag: (tag value: #echo value: [ :x | x ]).
	ans := { nil. true. false. 2 raisedTo: 62. (2 raisedTo: 63) negated. 1.0e300. 1.5. 'été'. (WideString with: (Character value: 16r4E2D) with: $x). #[0 1 255] }.
	prims primCreateFunction: db name: 'answer' arguments: 1 flags: 0 kind: 0 tag: (tag value: #answer value: [ :i | ans at: i + 1 ]).
	run value: 'CREATE TABLE v(v)'.
	run value: 'INSERT INTO v VALUES (1), (-9223372036854775808), (1152921504606846976), (2.5), (''abc''), (''été''), (''中x''), (x''00ff''), (NULL), ('''')'.
	stmt := prepare value: db value: 'SELECT v FROM v'.
	plain := (fetchAll value: stmt value: 1 value: 16 value: (limits value: 0 value: 0)) second. prims primRelease: stmt.
	stmt := prepare value: db value: 'SELECT echo(v) FROM v'.
	echoed := (fetchAll value: stmt value: 1 value: 3 value: (limits value: 0 value: 0)) second. prims primRelease: stmt.
	stmt := prepare value: db value: 'SELECT answer(0), answer(1), answer(2), answer(3), answer(4), answer(5), answer(6), answer(7), answer(8), answer(9)'.
	rows := (fetchAll value: stmt value: 10 value: 1 value: (limits value: 0 value: 0)) second. prims primRelease: stmt.
	plain = echoed and: [ (plain collect: [ :e | e first class ]) = (echoed collect: [ :e | e first class ])
		and: [ rows first = ({ nil. 1. 0 }, (ans copyFrom: 4 to: 10)) ] ] ].

check value: 'functions: 3000 calls, each allocating 1000 objects (scavenges in the blocks)' value: [ | before n |
	before := Smalltalk vm parameterAt: 9.
	prims primCreateFunction: db name: 'churn' arguments: 1 flags: 0 kind: 0 tag: (tag value: #churn value: [ :x | (1 to: 1000) collect: [ :i | Array new: 3 ]. x * 2 ]).
	stmt := prepare value: db value: 'SELECT churn(x) FROM g ORDER BY x'.
	r := fetchAll value: stmt value: 1 value: 256 value: (limits value: 0 value: 0). prims primRelease: stmt.
	n := (Smalltalk vm parameterAt: 9) - before.
	out nextPutAll: '  (scavenges during the query: '; print: n; nextPutAll: ')'; lf.
	r first = 101 and: [ (r second collect: [ :e | e first ]) = ((1 to: 3000) collect: [ :i | 2 * i ]) asArray and: [ n > 0 ] ] ].

check value: 'an aggregate across batch ends (1 row per call): the accumulators by group id' value: [ | want got |
	acc := Dictionary new.
	prims primCreateFunction: db name: 'mysum' arguments: 1 flags: 0 kind: 1 tag: (tag value: #mysum value: ((Smalltalk at: #SLCBWholeArgs) new block: [ :a |
		(a first = 1) ifTrue: [ acc at: a second put: (acc at: a second ifAbsent: [ 0 ]) + a third. nil ] ifFalse: [ acc removeKey: a second ifAbsent: [ 0 ] ] ])).
	stmt := prepare value: db value: 'SELECT k, sum(x) FROM g GROUP BY k ORDER BY k'.
	want := (fetchAll value: stmt value: 2 value: 16 value: (limits value: 0 value: 0)) second. prims primRelease: stmt.
	stmt := prepare value: db value: 'SELECT k, mysum(x) FROM g GROUP BY k ORDER BY k'.
	got := fetchAll value: stmt value: 2 value: 1 value: (limits value: 0 value: 0). prims primRelease: stmt.
	got first = 101 and: [ got second = want and: [ acc isEmpty ] ] ].

check value: 'a collation: ORDER BY s COLLATE rev of 2000 rows equals the image''s sort' value: [ | want |
	prims primCreateCollation: db name: 'rev' tag: (tag value: #rev value: [ :a :b | a reversed < b reversed ifTrue: [ -1 ] ifFalse: [ a reversed = b reversed ifTrue: [ 0 ] ifFalse: [ 1 ] ] ]).
	run value: 'CREATE TABLE c(s TEXT)'.
	run value: 'WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 2000) INSERT INTO c SELECT hex(randomblob(3)) FROM n'.
	stmt := prepare value: db value: 'SELECT s FROM c ORDER BY s COLLATE rev'.
	r := fetchAll value: stmt value: 1 value: 256 value: (limits value: 0 value: 0). prims primRelease: stmt.
	want := (r second collect: [ :e | e first ]) asSortedCollection: [ :a :b | a reversed <= b reversed ].
	r first = 101 and: [ (r second collect: [ :e | e first ]) = want asArray ] ].

check value: 'a nested statement in a function (same connection), the outer 50 ms timeout excluding 90 ms of the image' value: [ | s2 |
	prims primCreateFunction: db name: 'nest' arguments: 1 flags: 0 kind: 0 tag: (tag value: #nest value: [ :x | | inner |
		(Delay forMilliseconds: 30) wait.
		inner := prims primPrepare: db sql: 'SELECT max(x) FROM t' from: 0 flags: 0 timeout: 10000 info: (WordArray new: 8) op: nil.
		s2 := Array new: 1.
		prims primStep: inner into: s2 max: 1 limits: (limits value: 0 value: 0) header: (WordArray new: 10) wide: WideString new.
		prims primRelease: inner.
		x + s2 first ]).
	stmt := prepare value: db value: 'SELECT nest(x) FROM t ORDER BY x'.
	t0 := Time millisecondClockValue.
	r := fetch value: stmt value: 1 value: 4 value: (limits value: 0 value: 50). prims primRelease: stmt.
	out nextPutAll: '  (', (Time millisecondClockValue - t0) printString, ' ms wall, ', ((r at: 2) at: 3) printString, ' us in SQLite)'; lf.
	r first = 101 and: [ (r third collect: [ :e | e first ]) = #(4 5 6) and: [ ((r at: 2) at: 3) < 50000 ] ] ].

check value: 'DC-31: a 1-row call with a 100 ms timeout excludes a 200 ms block; a 50 ms slice ends on wall time' value: [ | a b |
	prims primCreateFunction: db name: 'slow' arguments: 1 flags: 0 kind: 0 tag: (tag value: #slow value: [ :x | (Delay forMilliseconds: 200) wait. x ]).
	stmt := prepare value: db value: 'SELECT slow(x) FROM t'.
	a := fetch value: stmt value: 1 value: 1 value: (limits value: 0 value: 100).
	b := fetch value: stmt value: 1 value: 4 value: (limits value: 50 value: 1000).
	prims primRelease: stmt.
	out nextPutAll: '  (', ((a at: 2) at: 3) printString, ' us in SQLite; the second call: ', ((b at: 2) at: 1) printString, ' row, flags ', ((b at: 2) at: 2) printString, ')'; lf.
	a first = 100 and: [ (a at: 3) size = 1 and: [ b first = 100 and: [ ((b at: 2) at: 1) = 1 and: [ ((b at: 2) at: 2) anyMask: 1 ] ] ] ] ].

check value: 'R-K6: the busy statement''s release and reset, the connection''s release, release-all: refused in the block' value: [ | codes |
	prims primCreateFunction: db name: 'busy' arguments: 1 flags: 0 kind: 0 tag: (tag value: #busy value: [ :x |
		codes := { prims primRelease: stmt. prims primReset: stmt clear: false. prims primRelease: db. prims primReleaseAll }. x ]).
	stmt := prepare value: db value: 'SELECT busy(x) FROM t'.
	r := fetchAll value: stmt value: 1 value: 4 value: (limits value: 0 value: 0).
	out nextPutAll: '  ('; nextPutAll: (show value: codes); nextPutAll: ')'; lf.
	r first = 101 and: [ (codes allSatisfy: [ :c | c = #'inappropriate operation' ]) and: [ (prims primRelease: stmt) = true ] ] ].

check value: 'an error in a block reaches the caller''s handler; the op is closed, the connection works on' value: [ | caught |
	prims primCreateFunction: db name: 'boom' arguments: 1 flags: 0 kind: 0 tag: (tag value: #boom value: [ :x | x = 2 ifTrue: [ self error: 'boom' ]. x ]).
	stmt := prepare value: db value: 'SELECT boom(x) FROM t'.
	caught := [ fetch value: stmt value: 1 value: 4 value: (limits value: 0 value: 0). false ] on: Error do: [ :e | e messageText = 'boom' ].
	ok := (prims primCallbackInfo at: 2) = 0 and: [ (prims primRelease: stmt) = true ].
	caught and: [ ok and: [ (run value: 'SELECT echo(x) FROM t') = 101 ] ] ].

check value: 'a resumable exception in a block: the handler''s resume: value returns into the block' value: [
	prims primCreateFunction: db name: 'warn' arguments: 1 flags: 0 kind: 0 tag: (tag value: #warn value: [ :x | (Warning signal: 'w') + x ]).
	stmt := prepare value: db value: 'SELECT warn(x) FROM t ORDER BY x'.
	r := [ fetchAll value: stmt value: 1 value: 4 value: (limits value: 0 value: 0) ] on: Warning do: [ :w | w resume: 100 ].
	prims primRelease: stmt.
	r first = 101 and: [ (r second collect: [ :e | e first ]) = #(101 102 103) ] ].

check value: 'terminating the caller inside a block closes the op; the statement and the connection work on' value: [
	sem := Semaphore new.
	prims primCreateFunction: db name: 'wait' arguments: 1 flags: 0 kind: 0 tag: (tag value: #wait value: [ :x | sem signal. Semaphore new wait. x ]).
	stmt := prepare value: db value: 'SELECT wait(x) FROM t'.
	proc := [ fetch value: stmt value: 1 value: 4 value: (limits value: 0 value: 0) ] forkAt: Processor userInterruptPriority.
	sem wait.
	ok := (prims primCallbackInfo at: 2) = 1.
	proc terminate.
	r := { prims primCallbackInfo at: 2. prims primReset: stmt clear: false. prims primRelease: stmt }.
	out nextPutAll: '  ('; nextPutAll: (show value: r); nextPutAll: ')'; lf.
	ok and: [ r first = 0 and: [ r last = true and: [ (run value: 'SELECT 1') = 101 ] ] ] ].

check value: 'a collation''s error: the progress path stops its statement, a second statement of the connection runs on' value: [ | s2 a b n |
	n := 0.
	prims primCreateCollation: db name: 'ab' tag: (tag value: #ab value: [ :x :y | (n := n + 1) = 5 ifTrue: [ self error: 'collation' ]. x size - y size ]).
	run value: 'CREATE TABLE big(s TEXT)'.
	run value: 'WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 30000) INSERT INTO big SELECT hex(randomblob(4)) FROM c'.
	s2 := prepare value: db value: 'SELECT x FROM t ORDER BY x'.
	a := fetch value: s2 value: 1 value: 1 value: (limits value: 0 value: 0).
	stmt := prepare value: db value: 'SELECT count(*) FROM big WHERE s > ''M'' COLLATE ab'.
	[ fetch value: stmt value: 1 value: 1 value: (limits value: 0 value: 0) ] on: Error do: [ :e | nil ].
	b := fetch value: s2 value: 1 value: 4 value: (limits value: 0 value: 0).
	prims primRelease: stmt. prims primRelease: s2.
	a first = 100 and: [ n = 5 and: [ b first = 101 and: [ (b third collect: [ :e | e first ]) = #(2 3) ] ] ] ].

check value: 'the progress block: true continues, false stops the statement (SQLITE_INTERRUPT)' value: [ | calls a b |
	calls := 0. ok := true.
	prims primSetProgress: db period: 5 tag: (tag value: #progress value: [ :us :n | calls := calls + 1. ok ]).
	stmt := prepare value: db value: 'WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 3000000) SELECT count(*) FROM c'.
	a := fetchAll value: stmt value: 1 value: 1 value: (limits value: 0 value: 0).
	ok := false.
	b := fetch value: stmt value: 1 value: 1 value: (limits value: 0 value: 0).
	prims primRelease: stmt.
	prims primSetProgress: db period: 0 tag: 0.
	out nextPutAll: '  ('; print: calls; nextPutAll: ' calls; '; nextPutAll: (show value: { a first. a second. b first }); nextPutAll: ')'; lf.
	a first = 101 and: [ a second = #(#(3000000)) and: [ b first = 9 and: [ calls > 2 ] ] ] ].

check value: 'the authorizer: a denied column fails to prepare (SQLITE_AUTH); without an op it denies' value: [ | a b |
	run value: 'CREATE TABLE au(plain, secret)'.
	prims primSetAuthorizer: db tag: (tag value: #auth value: [ :action :a1 :a2 :dbName :trigger | (action = 20 and: [ a2 = 'secret' ]) ifTrue: [ 1 ] ifFalse: [ 0 ] ]).
	a := prepare value: db value: 'SELECT secret FROM au'.
	b := prims primPrepare: db sql: 'SELECT plain FROM au' from: 0 flags: 0 timeout: 0 info: (WordArray new: 8) op: nil.
	prims primSetAuthorizer: db tag: 0.
	r := prepare value: db value: 'SELECT secret FROM au'.
	prims primRelease: r.
	a = 23 and: [ b = 23 and: [ r > (2 raisedTo: 56) ] ] ].

check value: 'no op left; the connection closes' value: [ (prims primCallbackInfo at: 2) = 0 and: [ (prims primRelease: db) = true ] ].

out nextPutAll: 'RESULT '; print: passed; nextPutAll: ' passed '; print: failed; nextPutAll: ' failed'; lf; flush.
Smalltalk quitPrimitive
