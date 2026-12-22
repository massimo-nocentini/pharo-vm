"report.st - the table of scripts/compare-cogit-hybrid.sh, from the files of
its runs in the directory CMP_DIR:

	cells.tsv              <cell>	<vm>	<ORC mode>, a line for each cell, the baseline first
	parts                  the parts that ran, one a line: micro apps kernels edges
	benchmarks             the microbenchmarks that ran, one a line
	failures               the runs whose VM failed, one a line (none: no file)
	header.md              written above the table
	micro/r<N>.<benchmark>.<cell>.out   the output of run-bench.st
	apps/r<N>.json         the JSON report of run-m6-bench.sh

	CMP_ROUNDS             the number of rounds

Writes report.md and samples.tsv (every sample) there.  Exits with 3 when a
VM failed, or a result is missing or differs between two cells or two rounds."

| dir rounds lines cells baseline parts groups rowOf add problems median iqr fixed
  overlap md samplesTsv m6Group modeRuns geomean edgeCount |
dir := (OSEnvironment current at: 'CMP_DIR') asFileReference.
rounds := (OSEnvironment current at: 'CMP_ROUNDS') asInteger.
lines := [ :file | file contents lines reject: [ :line | line trimBoth isEmpty ] ].
cells := (lines value: dir / 'cells.tsv') collect: [ :line | line splitOn: Character tab ].
baseline := cells first first.
parts := lines value: dir / 'parts'.
problems := OrderedCollection new.
(dir / 'failures') exists ifTrue: [ problems addAll: (lines value: dir / 'failures') ].
edgeCount := 0.

"The groups in order: name -> (ordered benchmark names -> (cell -> (round -> { samples. result })))"
groups := OrderedDictionary new.
rowOf := [ :group :benchmark |
	(groups at: group ifAbsentPut: [ OrderedDictionary new ])
		at: benchmark ifAbsentPut: [ Dictionary new ] ].
add := [ :group :benchmark :cell :round :samples :result |
	((rowOf value: group value: benchmark) at: cell ifAbsentPut: [ Dictionary new ])
		at: round put: { samples. result } ].

"What a cell does not run is no missing result: run-m6-bench.sh has no hook for the modes that install methods by hand"
modeRuns := [ :group :mode | group = 'micro' or: [ (#( 'kernel' 'adaptive' ) includes: mode) not ] ].

(parts includes: 'micro') ifTrue: [
	(lines value: dir / 'benchmarks') do: [ :benchmark |
		rowOf value: 'micro' value: benchmark.
		cells do: [ :cell |
			1 to: rounds do: [ :round |
				| file |
				file := dir / 'micro' / ('r' , round printString , '.' , benchmark , '.' , cell first , '.out').
				file exists ifTrue: [
					((lines value: file) select: [ :line | line beginsWith: 'RESULT' , String tab ]) do: [ :line |
						| fields |
						fields := line splitOn: Character tab.
						add valueWithArguments: {
							'micro'. benchmark. cell first. round.
							((fields at: 4) splitOn: $,) collect: [ :each | each asNumber asFloat ].
							fields at: 5 } ] ] ] ] ] ].

(parts includesAny: #( 'apps' 'kernels' 'edges' )) ifTrue: [
	m6Group := [ :benchmark | (benchmark beginsWith: 'app_') ifTrue: [ 'apps' ] ifFalse: [ 'kernels' ] ].
	1 to: rounds do: [ :round |
		| file |
		file := dir / 'apps' / ('r' , round printString , '.json').
		file exists
			ifFalse: [ problems add: 'run-m6-bench.sh left no report in round ' , round printString ]
			ifTrue: [
				(STONJSON fromString: file contents) in: [ :report |
					| names |
					names := ((report at: 'cells') values first at: 'timings') keys sorted.
					names do: [ :benchmark |
						(report at: 'cells') keysAndValuesDo: [ :cell :entry |
							(entry at: 'timings') at: benchmark ifPresent: [ :timing |
								add valueWithArguments: {
									m6Group value: benchmark. benchmark. cell. round.
									timing at: 'samples_ms'. timing at: 'digest' } ] ] ].
					edgeCount := edgeCount max: ((report at: 'cells') values first at: 'edges') size.
					(report at: 'parity_errors') do: [ :each |
						problems add: 'run-m6-bench.sh, round ' , round printString , ': ' , each asString ] ] ] ].
	(parts includes: 'apps') ifTrue: [ groups at: 'apps' ifAbsent: [ problems add: 'no result of the applications' ] ].
	(parts includes: 'kernels') ifTrue: [ groups at: 'kernels' ifAbsent: [ problems add: 'no result of the kernels' ] ].
	((parts includes: 'edges') and: [ edgeCount = 0 ]) ifTrue: [ problems add: 'no result of the edge tests' ] ].

median := [ :numbers |
	| sorted n |
	sorted := numbers asArray sorted.
	n := sorted size.
	n odd
		ifTrue: [ sorted at: n // 2 + 1 ]
		ifFalse: [ (sorted at: n // 2) + (sorted at: n // 2 + 1) / 2 ] ].
"The quartiles of run-m6-bench.sh"
iqr := [ :numbers |
	| sorted n |
	sorted := numbers asArray sorted.
	n := sorted size.
	(sorted at: 3 * n // 4 + 1) - (sorted at: n // 4 + 1) ].
fixed := [ :number | number printShowingDecimalPlaces: 2 ].
overlap := [ :runs1 :runs2 |
	| medians1 medians2 |
	medians1 := runs1 values collect: [ :run | median value: run first ].
	medians2 := runs2 values collect: [ :run | median value: run first ].
	medians1 min <= medians2 max and: [ medians2 min <= medians1 max ] ].
geomean := [ :ratios | ((ratios inject: 0 into: [ :sum :each | sum + each ln ]) / ratios size) exp ].

md := WriteStream on: String new.
samplesTsv := WriteStream on: String new.
samplesTsv nextPutAll: (String tab join: #( 'group' 'benchmark' 'cell' 'round' 'samples_ms' 'result' )); lf.
md nextPutAll: (dir / 'header.md') contents; lf.
md nextPutAll: '| Group | Benchmark | ' , baseline , ' (ms) |'.
cells allButFirstDo: [ :cell | md nextPutAll: ' ' , cell first , ' (ms) | ' , cell first , ' / ' , baseline , ' |' ].
md nextPutAll: ' Results |'; lf; nextPutAll: '|---|---|---:|'.
cells allButFirstDo: [ :cell | md nextPutAll: '---:|---:|' ].
md nextPutAll: '---|'; lf.

groups keysAndValuesDo: [ :group :rows |
	| ratios |
	ratios := Dictionary new.
	rows keysAndValuesDo: [ :benchmark :row |
		| base results missing |
		results := Set new.
		missing := false.
		base := row at: baseline ifAbsent: [ Dictionary new ].
		md nextPutAll: '| ' , group , ' | `' , benchmark , '` |'.
		cells do: [ :cell |
			| runs pooled |
			runs := row at: cell first ifAbsent: [ Dictionary new ].
			pooled := runs values flatCollect: [ :run | run first ].
			runs keysAndValuesDo: [ :round :run |
				results add: run second.
				samplesTsv nextPutAll: (String tab join: {
					group. benchmark. cell first. round printString.
					(',' join: (run first collect: [ :each | each printString ])). run second }); lf ].
			(modeRuns value: group value: cell third)
				ifFalse: [ md nextPutAll: ' n/a | n/a |' ]
				ifTrue: [
					runs size < rounds ifTrue: [
						missing := true.
						problems add: benchmark , ', ' , cell first , ': '
							, (rounds - runs size) printString , ' of ' , rounds printString , ' runs gave no result' ].
					runs isEmpty
						ifTrue: [ md nextPutAll: ' FAILED |' ]
						ifFalse: [
							md nextPutAll: ' ' , (fixed value: (median value: pooled))
								, ' (IQR ' , (fixed value: (iqr value: pooled)) , ') |' ].
					cell first = baseline ifFalse: [
						(runs isEmpty or: [ base isEmpty ])
							ifTrue: [ md nextPutAll: ' - |' ]
							ifFalse: [
								| ratio |
								ratio := (median value: pooled)
									/ (median value: (base values flatCollect: [ :run | run first ])).
								(ratios at: cell first ifAbsentPut: [ OrderedCollection new ]) add: ratio.
								md nextPutAll: ' ' , (fixed value: ratio)
									, ((overlap value: runs value: base) ifTrue: [ ' ~' ] ifFalse: [ '' ]) , ' |' ] ] ] ].
		results size > 1 ifTrue: [
			problems add: benchmark , ': ' , results size printString , ' different results (samples.tsv)' ].
		md nextPutAll: (results size > 1
			ifTrue: [ ' **DIFFERENT** |' ]
			ifFalse: [ missing ifTrue: [ ' incomplete |' ] ifFalse: [ ' identical |' ] ]); lf ].
	md nextPutAll: '| ' , group , ' | geometric mean | |'.
	cells allButFirstDo: [ :cell |
		| cellRatios |
		cellRatios := ratios at: cell first ifAbsent: [ #(  ) ].
		md nextPutAll: ' | ' , (cellRatios isEmpty
			ifTrue: [ 'n/a' ]
			ifFalse: [
				(fixed value: (geomean value: cellRatios))
				, (cellRatios size < rows size
					ifTrue: [ ' (' , cellRatios size printString , ' of ' , rows size printString , ')' ]
					ifFalse: [ '' ]) ]) , ' |' ].
	md nextPutAll: ' |'; lf ].

md lf; nextPutAll: 'Median of the samples of all rounds, and their interquartile range. Ratio: time / time of '
	, baseline , ', below 1 is faster; `~`: the ranges of the medians of the rounds overlap, so the difference is within the noise.'; lf.
edgeCount > 0 ifTrue: [
	md lf; nextPutAll: 'Edge tests of run-m6-bench.sh: ' , edgeCount printString , ' ran'
		, ((problems anySatisfy: [ :each | each beginsWith: 'run-m6-bench.sh' ])
			ifTrue: [ '; see the problems.' ]
			ifFalse: [ ', identical in every cell.' ]); lf ].
problems isEmpty
	ifTrue: [ md lf; nextPutAll: 'Every run ended well, with the same result in every cell and round.'; lf ]
	ifFalse: [
		md lf; nextPutAll: '**Problems (' , problems size printString , ')**'; lf; lf.
		problems do: [ :each | md nextPutAll: '- ' , each; lf ] ].

{ 'report.md' -> md. 'samples.tsv' -> samplesTsv } do: [ :each |
	(dir / each key) ensureDelete; writeStreamDo: [ :stream | stream nextPutAll: each value contents ] ].
problems isEmpty
	ifTrue: [ Smalltalk snapshot: false andQuit: true ]
	ifFalse: [ Smalltalk exit: 3 ].
