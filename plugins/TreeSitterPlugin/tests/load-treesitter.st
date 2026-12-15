"Load BaselineOfTreeSitter from the local Tonel directory and run all TreeSitter-Tests."
| repoDir suite result |
repoDir := (OSEnvironment current at: 'TREESITTER_ST_DIR' ifAbsent: [ 'plugins/TreeSitterPlugin/treesitter.st/src' ]) asFileReference.
Metacello new
	baseline: 'TreeSitter';
	repository: 'tonel://' , repoDir fullName;
	load.

suite := TestSuite named: 'TreeSitter'.
#(TreeSitterPluginTest TSSearchEngineTest TSSpecPresentersTest) do: [ :clsName |
	(Smalltalk globals at: clsName ifAbsent: [ nil ]) ifNotNil: [ :cls |
		suite addTests: cls buildSuite tests ] ].
result := suite run.

Stdio stdout
	nextPutAll: 'TreeSitter-Tests: ';
	print: result passedCount; nextPutAll: ' passed, ';
	print: result failureCount; nextPutAll: ' failed, ';
	print: result errorCount; nextPutAll: ' errors, ';
	print: result skippedCount; nextPutAll: ' skipped';
	lf; flush.

(result hasPassed and: [ result passedCount > 0 and: [ result skippedCount = 0 ] ])
	ifTrue: [ Smalltalk exitSuccess ]
	ifFalse: [
		result failures do: [ :each | Stdio stdout nextPutAll: 'FAIL: '; print: each; lf ].
		result errors do: [ :each | Stdio stdout nextPutAll: 'ERR:  '; print: each; lf ].
		result skipped do: [ :each | Stdio stdout nextPutAll: 'SKIP: '; print: each; lf ].
		Stdio stdout flush.
		Smalltalk exitFailure ]
