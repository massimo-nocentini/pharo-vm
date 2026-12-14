"Load BaselineOfTreeSitter from the local Tonel directory and run TreeSitterPluginTest."
| repoDir result |
repoDir := (OSEnvironment current at: 'TREESITTER_ST_DIR' ifAbsent: [ 'plugins/TreeSitterPlugin/treesitter.st/src' ]) asFileReference.
Metacello new
	baseline: 'TreeSitter';
	repository: 'tonel://' , repoDir fullName;
	load.

result := (TestSuite named: 'TreeSitter')
	addTests: (Smalltalk globals at: #TreeSitterPluginTest) buildSuite tests;
	run.

Stdio stdout
	nextPutAll: 'TreeSitter-Tests: ';
	print: result passedCount; nextPutAll: ' passed, ';
	print: result failureCount; nextPutAll: ' failed, ';
	print: result errorCount; nextPutAll: ' errors, ';
	print: result skippedCount; nextPutAll: ' skipped';
	lf; flush.

result hasPassed
	ifTrue: [ Smalltalk exitSuccess ]
	ifFalse: [
		result failures do: [ :each | Stdio stdout nextPutAll: 'FAIL: '; print: each; lf ].
		result errors do: [ :each | Stdio stdout nextPutAll: 'ERR:  '; print: each; lf ].
		Stdio stdout flush.
		Smalltalk exitFailure ]
