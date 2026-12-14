"Load the TreeSitterPlugin of the VM, as CI jobs do on any Pharo image without
loading the TreeSitter package.  Compiles its own primitive methods into Object
(no exclamation marks anywhere in this file: the chunk reader splits on them).
Prints:
	TreeSitterPlugin <platform> 0.27.3 1 ok
and exits 0; otherwise prints 'TreeSitterPlugin FAILED ...' and exits 1."

| lineEnd fail info langs langInfo res tape parser t1 t2 edit ranges sexp nodeAt qres qexec stats |
lineEnd := OSPlatform current lineEnding.

Object compile: 'tsCiInfo <primitive: ''primitiveInfo'' module: ''TreeSitterPlugin''> ^ nil' classified: 'probe'.
Object compile: 'tsCiStats <primitive: ''primitiveStatistics'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiSetBudgets: m timeout: t steps: s <primitive: ''primitiveSetBudgets'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiLangInfo: l <primitive: ''primitiveLanguageInfo'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiParseOneShot: l src: s flags: f maxNodes: mn maxDepth: md <primitive: ''primitiveParseOneShot'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiParserNew: l <primitive: ''primitiveParserNew'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiParserFree: p <primitive: ''primitiveParserFree'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiParserParse: p old: o src: s <primitive: ''primitiveParserParse'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiTreeEdit: t words: w <primitive: ''primitiveTreeEdit'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiTreeChanged: o new: n max: m <primitive: ''primitiveTreeChangedRanges'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiTreeSExp: t max: m <primitive: ''primitiveTreeSExp'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiTreeNodeAt: t start: s end: e named: n <primitive: ''primitiveTreeNodeAt'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiTreeFree: t <primitive: ''primitiveTreeFree'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiQueryCompile: l pat: p <primitive: ''primitiveQueryCompile'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiQueryExec: q tree: t src: s start: sb end: eb flags: f max: m <primitive: ''primitiveQueryExec'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiQueryFree: q <primitive: ''primitiveQueryFree'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.
Object compile: 'tsCiFreeAll <primitive: ''primitiveFreeAll'' module: ''TreeSitterPlugin'' error: ec> ^ ec' classified: 'probe'.

fail := [ :msg |
	Stdio stdout nextPutAll: 'TreeSitterPlugin FAILED '; nextPutAll: msg; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].

info := nil tsCiInfo.
info ifNil: [
	Stdio stdout nextPutAll: 'TreeSitterPlugin did not load'; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
(info isArray and: [ info size = 7 and: [ info first = 1 and: [ (info at: 3) = 15 ] ] ])
	ifFalse: [ fail value: 'primitiveInfo answers ' , info printString ].
langs := info at: 6.
langs = #('json' 'c' 'javascript' 'python' 'smalltalk' 'html' 'css' 'rust' 'sql' 'toml' 'yaml' 'bash' 'markdown' 'markdown_inline' 'typescript' 'tsx')
	ifFalse: [ fail value: 'unexpected languages ' , langs printString ].

"One-shot parse across all 16 bundled languages (including Smalltalk methods + Tonel)"
#(
	#('json' '{"a":[1,true,null]}')
	#('c' 'int add(int a, int b) { return a + b; }')
	#('javascript' 'const f = (x) => `hi ${x}`;')
	#('python' 'def f(x): return len(x)')
	#('smalltalk' 'add: a to: b ^ a + b')
	#('smalltalk' 'Class { #name : #Point } Point >> x [ ^ x ]')
	#('html' '<div><p>hi</p></div>')
	#('css' '.btn { color: red; }')
	#('rust' 'fn add(a: i32, b: i32) -> i32 { a + b }')
	#('sql' 'SELECT id FROM users WHERE active = TRUE;')
	#('toml' 'name = "pharo"')
	#('yaml' 'name: pharo')
	#('bash' 'for x in 1 2; do echo "$x"; done')
	#('markdown' '# Heading
')
	#('markdown_inline' 'Hello **bold**')
	#('typescript' 'const f = (x: number): number => x + 1;')
	#('tsx' 'const App = () => <div>ok</div>;')
) do: [ :pair |
	res := nil tsCiParseOneShot: pair first src: pair second flags: 0 maxNodes: 0 maxDepth: 0.
	(res isArray and: [ res size = 4 and: [ res first = 0 and: [ res second >= 2 and: [ res third == false ] ] ] ])
		ifFalse: [ fail value: 'oneShot ' , pair first , ' failed: ' , res printString ].
	tape := res fourth.
	(tape class == Bitmap and: [ tape size = (res second * 10) ])
		ifFalse: [ fail value: 'oneShot tape shape wrong for ' , pair first ] ].

"Incremental edit + reparse + S-exp + nodeAt"
parser := nil tsCiParserNew: 'c'.
(parser isInteger and: [ parser >= (1 bitShift: 56) ])
	ifFalse: [ fail value: 'parserNew failed: ' , parser printString ].
t1 := nil tsCiParserParse: parser old: 0 src: 'int x = 1;'.
(t1 first = 0 and: [ t1 third == false ]) ifFalse: [ fail value: 'parse t1 failed' ].
edit := WordArray withAll: #(8 9 11 0 8 0 9 0 11).
(nil tsCiTreeEdit: t1 second words: edit) == true ifFalse: [ fail value: 'treeEdit failed' ].
t2 := nil tsCiParserParse: parser old: t1 second src: 'int x = 999;'.
(t2 first = 0 and: [ t2 third == false ]) ifFalse: [ fail value: 'parse t2 failed' ].
ranges := nil tsCiTreeChanged: t1 second new: t2 second max: 0.
(ranges isArray and: [ ranges first = 0 ]) ifFalse: [ fail value: 'changedRanges failed' ].
sexp := nil tsCiTreeSExp: t2 second max: 0.
(sexp first = 0 and: [ (sexp second utf8Decoded includesSubstring: 'number_literal') ])
	ifFalse: [ fail value: 'treeSExp failed: ' , sexp printString ].
nodeAt := nil tsCiTreeNodeAt: t2 second start: 8 end: 11 named: true.
(nodeAt class == Bitmap and: [ (nodeAt at: 3) = 8 and: [ (nodeAt at: 4) = 11 ] ])
	ifFalse: [ fail value: 'nodeAt failed: ' , nodeAt printString ].

"Official highlights.scm query + predicates on Python"
langInfo := nil tsCiLangInfo: 'python'.
(langInfo isArray and: [ langInfo size = 8 and: [ (langInfo at: 8) size > 20 ] ])
	ifFalse: [ fail value: 'languageInfo python failed' ].
qres := nil tsCiQueryCompile: 'python' pat: (langInfo at: 8).
(qres isArray and: [ qres first = 0 and: [ qres second >= (1 bitShift: 56) ] ])
	ifFalse: [ fail value: 'queryCompile python highlights failed: ' , qres printString ].
(nil tsCiTreeFree: t1 second) == true ifFalse: [ fail value: 'free t1' ].
(nil tsCiTreeFree: t2 second) == true ifFalse: [ fail value: 'free t2' ].
(nil tsCiParserFree: parser) == true ifFalse: [ fail value: 'free c parser' ].
parser := nil tsCiParserNew: 'python'.
t1 := nil tsCiParserParse: parser old: 0 src: 'MAX = 10'.
qexec := nil tsCiQueryExec: qres second tree: t1 second src: 'MAX = 10' start: 0 end: 0 flags: 0 max: 0.
(qexec isArray and: [ qexec first = 0 and: [ qexec second >= 2 ] ])
	ifFalse: [ fail value: 'queryExec python highlights failed: ' , qexec printString ].

"Memory limit safety & zero leaks"
nil tsCiFreeAll.
(nil tsCiSetBudgets: 512 timeout: 5000000 steps: 2000000) == true ifFalse: [ fail value: 'setBudgets small' ].
res := nil tsCiParseOneShot: 'json' src: '[1,2,3,4,5]' flags: 0 maxNodes: 0 maxDepth: 0.
res first = 3 ifFalse: [ fail value: 'expected MEM_LIMIT (3), got ' , res first printString ].
(nil tsCiSetBudgets: 0 timeout: 0 steps: 0) == true ifFalse: [ fail value: 'resetBudgets' ].

stats := nil tsCiStats.
(stats first = 0 and: [ (stats at: 5) = 0 and: [ (stats at: 6) = 0 and: [ (stats at: 7) = 0 ] ] ])
	ifFalse: [ fail value: 'leak detected in stats: ' , stats printString ].

Stdio stdout
	nextPutAll: 'TreeSitterPlugin '; nextPutAll: (info at: 5);
	nextPutAll: ' 0.27.3 '; nextPutAll: info first printString;
	nextPutAll: ' ok'; nextPutAll: lineEnd; flush.
Smalltalk exitSuccess
