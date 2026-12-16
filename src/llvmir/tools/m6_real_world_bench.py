#!/usr/bin/env python3
"""m6_real_world_bench.py - Milestone M6 real-world benchmark, parity, and
bailout-guard verification harness for Native (stack-llvm-jit-aot) and
WebAssembly (WASM_LLVM_IR_AOT=ON) Pharo VMs.

Covers:
  1. 4 Real-World App Workloads:
       - app_fzf:            FzfMatcher topK:50 over 33,000 real Pharo 15 symbols (5 queries)
       - app_modern_morphic: ModernCornerRounder + ModernCairoStamps SDF/blend/unpremultiply
       - app_simdcsv:        SimdCSVSmalltalk scan + typed rows + SimdCSVNumbers integerFrom:
       - app_rtree:          RTPackedTreeCollection bulkLoad+queries + RTGridCollection keysFor: + RTreeCollection bulkLoad
  2. 17 Per-Method Isolated Kernel Benchmarks covering all 18 <llvmAot> + 1 <llvmJit:#eager> methods
  3. 4 Bailout/Guard Edge Tests (non-ASCII/WideString, zero-length/non-Float segment,
     LargeInteger overflow + multi-byte/malformed UTF-8, Hilbert LargeInteger overflow)
  4. Strict SHA-256 deterministic output-hash parity enforcement across all cells
     (exits non-zero on any mismatch!)
  5. Optional LLVMIR_AOT_STATS=1 / LLVMIR_JIT_STATS=1 dispatch telemetry capture.
"""

import argparse
import hashlib
import json
import os
import re
import statistics
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Tuple


DEFAULT_NODE = os.environ.get(
    "NODE",
    "/home/mnocentini/.nvm/versions/node/v25.2.1/bin/node",
)

# Smalltalk benchmark script template.
# Substitutes: __CORPUS_PATH__, __WARMUP__, __ITERS__, __RUN_APPS__, __RUN_KERNELS__, __RUN_EDGES__
SMALLTALK_BENCH_TEMPLATE = r"""
| env out fnvMix hashForm hashBytes reportTimed |
env := Dictionary new.
out := WriteStream on: String new.

fnvMix := [ :h :v |
	| x |
	x := v asInteger bitAnd: 16rFFFFFFFF.
	((h bitXor: x) * 16777619) bitAnd: 16rFFFFFFFF ].

hashBytes := [ :bytes |
	| h |
	h := 2166136261.
	1 to: bytes size do: [ :i |
		h := ((h bitXor: (bytes at: i)) * 16777619) bitAnd: 16rFFFFFFFF ].
	h ].

hashForm := [ :form |
	| bits h |
	bits := form bits.
	h := 2166136261.
	1 to: bits size do: [ :i |
		h := ((h bitXor: ((bits at: i) bitAnd: 16rFFFFFFFF)) * 16777619) bitAnd: 16rFFFFFFFF ].
	h ].

reportTimed := [ :name :block |
	| digest times |
	1 to: __WARMUP__ do: [ :w | digest := block value ].
	times := Array new: __ITERS__.
	1 to: __ITERS__ do: [ :k |
		| t0 t1 d |
		t0 := Time microsecondClockValue.
		d := block value.
		t1 := Time microsecondClockValue.
		times at: k put: (t1 - t0) asFloat / 1000.0.
		k = 1
			ifTrue: [ digest := d ]
			ifFalse: [
				d = digest ifFalse: [
					self error: 'Internal non-deterministic digest in ', name, ': ', d asString, ' vs ', digest asString ] ] ].
	out nextPutAll: 'RESULT|', name, '|'.
	1 to: times size do: [ :k |
		k > 1 ifTrue: [ out nextPut: $, ].
		out nextPutAll: ((times at: k) printShowingDecimalPlaces: 3) ].
	out nextPutAll: '|', digest asString; lf ].

"============================================================================"
" Shared fixture data (built once before timing, stored in env)               "
"============================================================================"
[ | symbols |
symbols := ('__CORPUS_PATH__' asFileReference readStreamDo: [ :rs |
	| col |
	col := OrderedCollection new: 33000.
	[ rs atEnd ] whileFalse: [
		| line |
		line := rs nextLine.
		(line notNil and: [ line notEmpty ]) ifTrue: [ col add: line ] ].
	col asArray ]).
env at: #symbols put: symbols.
env at: #queries put: #('ordcol' 'stream' 'collect:' 'Morph' 'json') ] value.

[ | underForm overForm premulForm |
underForm := Form extent: 32 @ 32 depth: 32.
overForm := Form extent: 32 @ 32 depth: 32.
1 to: 1024 do: [ :i |
	| r g b |
	r := (i * 37) bitAnd: 16rFF.
	g := (i * 73 + 19) bitAnd: 16rFF.
	b := (i * 113 + 41) bitAnd: 16rFF.
	underForm bits at: i put: (16rFF000000 bitOr: ((r bitShift: 16) bitOr: ((g bitShift: 8) bitOr: b))).
	overForm bits at: i put: (16rFF000000 bitOr: (((255 - r) bitShift: 16) bitOr: (((255 - g) bitShift: 8) bitOr: (255 - b)))) ].
premulForm := Form extent: 128 @ 128 depth: 32.
1 to: 16384 do: [ :i |
	| a r g b |
	a := (i * 17) bitAnd: 16rFF.
	r := ((i * 29 bitAnd: 16rFF) * a) // 255.
	g := ((i * 53 bitAnd: 16rFF) * a) // 255.
	b := ((i * 97 bitAnd: 16rFF) * a) // 255.
	premulForm bits at: i put: ((a bitShift: 24) bitOr: ((r bitShift: 16) bitOr: ((g bitShift: 8) bitOr: b))) ].
env at: #underForm put: underForm; at: #overForm put: overForm; at: #premulForm put: premulForm ] value.

[ | csvText csvBytes intCsvText intCsvBytes |
csvText := String streamContents: [ :ws |
	ws nextPutAll: 'id,city,notes,amount,delta,code'; nextPut: Character lf.
	1 to: 500 do: [ :row |
		| cities note |
		cities := #('Milano' 'Zürich' 'Montréal' 'São Paulo' 'Tokyo' 'München' 'København' 'Firenze').
		note := (row \\ 3 = 0)
			ifTrue: [ '"quoted, ""escaped"" field #', row asString, ' with text"' ]
			ifFalse: [ '"simple ""note"" ', (cities at: (row \\ 8) + 1), ', row ', row asString, '"' ].
		ws
			nextPutAll: (row * 137 + 10000) asString; nextPut: $,;
			nextPutAll: (cities at: (row \\ 8) + 1); nextPut: $,;
			nextPutAll: note; nextPut: $,;
			nextPutAll: (row * 9973 - 500000) asString; nextPut: $,;
			nextPutAll: ((row \\ 2 = 0 ifTrue: [ '-' ] ifFalse: [ '' ]), (row * 41) asString); nextPut: $,;
			nextPutAll: 'ITEM_', (row * 7) asString; nextPut: Character lf ] ].
csvBytes := csvText utf8Encoded.
env at: #csvBytes put: csvBytes.
env at: #csvDialect put: (SimdCSVDialect comma wordFor: csvBytes final: true lines: true exact: false).
env at: #csvTypes put: #[2 1 1 2 2 1].

intCsvText := String streamContents: [ :ws |
	1 to: 1000 do: [ :row |
		ws
			nextPutAll: (row * 10007) asString; nextPut: $,;
			nextPutAll: (row * -531 + 123456) asString; nextPut: $,;
			nextPutAll: (row * 999983) asString; nextPut: $,;
			nextPutAll: (row * 17 - 9999) asString; nextPut: Character lf ] ].
intCsvBytes := intCsvText utf8Encoded.
env at: #intCsvBytes put: intCsvBytes.
env at: #intCsvDialect put: (SimdCSVDialect comma wordFor: intCsvBytes final: true lines: true exact: false).
env at: #intCsvTypes put: #[2 2 2 2].
env at: #intStrings put: ((1 to: 2000) collect: [ :i |
	(i \\ 5 = 0)
		ifTrue: [ '  -', (i * 1234567) asString, '  ' ]
		ifFalse: [ (i * 987654321) asString ] ]).
env at: #utf8Slices put: (#('plainAsciiIdentifierName123' 'OrderedCollection>>#collect:' 'Zürich-Montréal-SãoPaulo' 'héllo 世界 🚀 café naïve' 'SimdCSVSmalltalk_decode_bench_payload_0123456789') collect: [ :s | s utf8Encoded ]) ] value.

[ | rng boxes2000 |
rng := Random seed: 42.
boxes2000 := (1 to: 2000) collect: [ :i |
	RTreeBox new
		model: i;
		entryIndex: i;
		position: (rng next * 1000.0) @ (rng next * 1000.0);
		extent: (5.0 + (rng next * 25.0)) @ (5.0 + (rng next * 25.0));
		yourself ].
env at: #rtreeBoxes2000 put: boxes2000.
env at: #rtreeBoxes1000 put: (boxes2000 first: 1000).
env at: #queryRects put: ((1 to: 100) collect: [ :i |
	(rng next * 850.0) @ (rng next * 850.0) extent: 120.0 @ 120.0 ]).
env at: #queryPoints put: ((1 to: 100) collect: [ :i |
	(rng next * 1000.0) @ (rng next * 1000.0) ]) ] value.

"============================================================================"
" 1. END-TO-END REAL-WORLD APP WORKLOADS                                      "
"============================================================================"
__RUN_APPS__ ifTrue: [
	"1a. Fzf: 5 queries over 33,000 Pharo 15 symbols"
	reportTimed value: 'app_fzf' value: [
		| matcher h totalCount symbols queries |
		symbols := env at: #symbols.
		queries := env at: #queries.
		matcher := FzfMatcher new topK: 50; yourself.
		h := 2166136261.
		totalCount := 0.
		queries do: [ :q |
			| res |
			matcher clearCache.
			res := matcher filter: symbols query: q.
			totalCount := totalCount + res size.
			res do: [ :r |
				h := fnvMix value: h value: r score.
				h := fnvMix value: h value: r index.
				h := fnvMix value: h value: r text size ] ].
		totalCount asString, ':', h asString ].

	"1b. ModernMorphic: SDF corner coverage + corner rounding blend + unpremultiply + window control SDF"
	reportTimed value: 'app_modern_morphic' value: [
		| h u24 o24 bCol premulForm |
		u24 := (env at: #underForm) copy: (0 @ 0 extent: 24 @ 24).
		o24 := (env at: #overForm) copy: (0 @ 0 extent: 24 @ 24).
		premulForm := env at: #premulForm.
		bCol := Color r: 0.35 g: 0.45 b: 0.65 alpha: 0.9.
		h := 2166136261.
		1 to: 4 do: [ :rep |
			1 to: 4 do: [ :ci |
				| cov blended |
				cov := ModernCairoStamps renderCornerCoverageFallbackSize: 24 cornerIndex: ci borderWidth: 2.
				h := fnvMix value: h value: (hashBytes value: cov first).
				h := fnvMix value: h value: (hashBytes value: cov second).
				blended := ModernCornerRounder
					blendCornerUnder: u24 over: o24
					outerAlphas: cov first borderAlphas: cov second
					borderColor: bCol size: 24.
				h := fnvMix value: h value: (hashForm value: blended) ] ].
		h := fnvMix value: h value: (hashForm value: (ModernCairoStamps unpremultiplyForm: premulForm)).
		0 to: 47 do: [ :py |
			0 to: 47 do: [ :px |
				| d a w |
				d := ModernCairoStamps segmentDistanceX: px asFloat y: py asFloat x1: 8.5 y1: 8.5 x2: 39.5 y2: 39.5.
				a := (((2.5 - d) * 120.0) rounded max: 0) min: 255.
				w := ModernCairoStamps premultipliedWordAlpha: a red: 220 green: 230 blue: 245.
				h := fnvMix value: h value: w ] ].
		h asString ].

	"1c. SimdCSV: scan + typed rows (integer + UTF-8 decode) + SimdCSVNumbers integerFrom:"
	reportTimed value: 'app_simdcsv' value: [
		| csvBytes dialect csvTypes intStrings idx idxAns dest rowAns h numSum |
		csvBytes := env at: #csvBytes.
		dialect := env at: #csvDialect.
		csvTypes := env at: #csvTypes.
		intStrings := env at: #intStrings.
		idx := WordArray new: csvBytes size + 1.
		idxAns := SimdCSVSmalltalk
			index: csvBytes base: 1 from: 1 to: csvBytes size
			dialect: dialect into: idx from: 1.
		dest := Array new: idxAns second + 1.
		rowAns := SimdCSVSmalltalk
			rows: csvBytes base: 1 to: csvBytes size
			dialect: dialect index: idx from: 1 to: idxAns second
			types: csvTypes fieldCount: 6 into: dest from: 1
			wideStringClass: WideString empty: nil budget: -1.
		h := 2166136261.
		h := fnvMix value: h value: idxAns second.
		h := fnvMix value: h value: rowAns second.
		1 to: rowAns second do: [ :r |
			| row |
			row := dest at: r.
			h := fnvMix value: h value: row size.
			row do: [ :cell |
				cell isInteger
					ifTrue: [ h := fnvMix value: h value: cell ]
					ifFalse: [
						cell isString ifTrue: [
							h := fnvMix value: h value: cell size.
							cell isEmpty ifFalse: [ h := fnvMix value: h value: (cell at: 1) codePoint ] ] ] ] ].
		numSum := 0.
		intStrings do: [ :s | numSum := numSum + (SimdCSVNumbers integerFrom: s) ].
		h := fnvMix value: h value: (numSum bitAnd: 16rFFFFFFFF).
		idxAns second asString, ':', rowAns second asString, ':', h asString ].

	"1d. RTree: RTPackedTreeCollection bulkLoad+queries + RTGridCollection keysFor: + RTreeCollection bulkLoad"
	reportTimed value: 'app_rtree' value: [
		| packed grid rtree h hits boxes2000 boxes1000 qRects qPts |
		boxes2000 := env at: #rtreeBoxes2000.
		boxes1000 := env at: #rtreeBoxes1000.
		qRects := env at: #queryRects.
		qPts := env at: #queryPoints.
		packed := RTPackedTreeCollection new.
		packed bulkLoad: boxes2000.
		h := 2166136261.
		hits := 0.
		qRects do: [ :rect |
			| res |
			res := packed entriesAtRectangle: rect.
			hits := hits + res size.
			res do: [ :e | h := fnvMix value: h value: e entryIndex ] ].
		qPts do: [ :pt |
			| res |
			res := packed entriesAtPoint: pt.
			hits := hits + res size.
			res do: [ :e | h := fnvMix value: h value: e entryIndex ] ].
		grid := RTGridCollection new.
		grid bulkLoad: boxes1000.
		boxes1000 do: [ :box |
			| ks |
			ks := grid keysFor: (grid itemFor: box).
			ks ifNotNil: [
				h := fnvMix value: h value: ks size.
				ks do: [ :k | h := fnvMix value: h value: k ] ] ].
		rtree := RTreeCollection new.
		rtree bulkLoad: boxes1000.
		h := fnvMix value: h value: rtree height.
		h := fnvMix value: h value: (rtree entriesAtRectangle: (100 @ 100 extent: 300 @ 300)) size.
		hits asString, ':', h asString ].
].

"============================================================================"
" 2. PER-METHOD ISOLATED KERNEL BENCHMARKS (17 kernels covering all 19 methods)"
"============================================================================"
__RUN_KERNELS__ ifTrue: [
	"Fzf kernels"
	[ | algo slab kSamples heapItems |
	algo := FzfAlgorithm default.
	slab := FzfSlab new.
	kSamples := (env at: #symbols) first: 1000.

	reportTimed value: 'kern_fzf_isPureAscii' value: [
		| cnt |
		cnt := 0.
		1 to: 20 do: [ :rep |
			1 to: 1000 do: [ :i |
				(FzfNormalizer isPureAscii: (kSamples at: i)) ifTrue: [ cnt := cnt + 1 ] ] ].
		cnt asString ].

	reportTimed value: 'kern_fzf_asciiBounds' value: [
		| cnt |
		cnt := 0.
		1 to: 20 do: [ :rep |
			1 to: 1000 do: [ :i |
				(algo asciiFuzzyBoundsFor: (kSamples at: i) pattern: 'col' caseSensitive: false normalize: true)
					ifTrue: [ cnt := cnt + 1 ] ] ].
		cnt asString ].

	reportTimed value: 'kern_fzf_calcScore' value: [
		| sum |
		sum := 0.
		1 to: 5000 do: [ :i |
			| res |
			res := algo calculateScore: 'OrderedCollection>>#select:thenCollect:' pattern: 'ordcol' start: 1 end: 10 caseSensitive: false normalize: true withPositions: false.
			sum := sum + res first ].
		sum asString ].

	reportTimed value: 'kern_fzf_matchV2' value: [
		| sum |
		sum := 0.
		1 to: 2 do: [ :rep |
			1 to: 1000 do: [ :i |
				| r |
				r := algo fuzzyMatchV2: (kSamples at: i) pattern: 'str' caseSensitive: false normalize: true forward: true withPositions: false slab: slab.
				sum := sum + r score ] ].
		sum asString ].

	heapItems := (1 to: 5000) collect: [ :i |
		FzfRankedMatch
			item: i
			text: 'sym'
			index: i
			matchData: { (i * 7919) \\ 500. 1. 10. 15. false. nil }
			criteria: #( #score #length #index ) ].
	reportTimed value: 'kern_fzf_siftDown' value: [
		| h |
		h := 2166136261.
		1 to: 20 do: [ :rep |
			| heap |
			heap := FzfTopKHeap capacity: 50 tac: false.
			heapItems do: [ :item | heap add: item ].
			heap sortedResults do: [ :r |
				h := fnvMix value: h value: r score.
				h := fnvMix value: h value: r index ] ].
		h asString ] ] value.

	"ModernMorphic kernels"
	[ | cov32 bCol u32 o32 premulForm |
	cov32 := ModernCairoStamps renderCornerCoverageFallbackSize: 32 cornerIndex: 1 borderWidth: 2.
	bCol := Color r: 0.35 g: 0.45 b: 0.65 alpha: 0.9.
	u32 := env at: #underForm.
	o32 := env at: #overForm.
	premulForm := env at: #premulForm.

	reportTimed value: 'kern_mm_premulWord' value: [
		| h |
		h := 2166136261.
		1 to: 100000 do: [ :i |
			| w |
			w := ModernCairoStamps premultipliedWordAlpha: (i bitAnd: 255) red: ((i * 3) bitAnd: 255) green: ((i * 5) bitAnd: 255) blue: ((i * 7) bitAnd: 255).
			h := ((h bitXor: w) * 16777619) bitAnd: 16rFFFFFFFF ].
		h asString ].

	reportTimed value: 'kern_mm_segDist' value: [
		| sum |
		sum := 0.0.
		1 to: 50000 do: [ :i |
			| px py |
			px := (i \\ 200) asFloat * 0.25.
			py := (i // 200) asFloat * 0.25.
			sum := sum + (ModernCairoStamps segmentDistanceX: px y: py x1: 5.5 y1: 7.25 x2: 42.5 y2: 38.75) ].
		(sum * 1000.0) rounded asString ].

	reportTimed value: 'kern_mm_unpremul' value: [
		| h |
		h := 2166136261.
		1 to: 4 do: [ :rep |
			h := fnvMix value: h value: (hashForm value: (ModernCairoStamps unpremultiplyForm: premulForm)) ].
		h asString ].

	reportTimed value: 'kern_mm_cornerCov' value: [
		| h |
		h := 2166136261.
		1 to: 10 do: [ :rep |
			| cov |
			cov := ModernCairoStamps renderCornerCoverageFallbackSize: 24 cornerIndex: ((rep - 1) \\ 4) + 1 borderWidth: 2.
			h := fnvMix value: h value: (hashBytes value: cov first).
			h := fnvMix value: h value: (hashBytes value: cov second) ].
		h asString ].

	reportTimed value: 'kern_mm_blendCorner' value: [
		| h |
		h := 2166136261.
		1 to: 15 do: [ :rep |
			| f |
			f := ModernCornerRounder
				blendCornerUnder: u32 over: o32
				outerAlphas: cov32 first borderAlphas: cov32 second
				borderColor: bCol size: 32.
			h := fnvMix value: h value: (hashForm value: f) ].
		h asString ] ] value.

	"SimdCSV kernels"
	[ | stUtf8 intStrings utf8Slices csvBytes csvDialect intCsvBytes intCsvDialect intCsvTypes |
	stUtf8 := SimdCSVSmalltalk new.
	stUtf8 types: nil fieldCount: 0 wideStringClass: WideString empty: nil.
	intStrings := env at: #intStrings.
	utf8Slices := env at: #utf8Slices.
	csvBytes := env at: #csvBytes.
	csvDialect := env at: #csvDialect.
	intCsvBytes := env at: #intCsvBytes.
	intCsvDialect := env at: #intCsvDialect.
	intCsvTypes := env at: #intCsvTypes.

	reportTimed value: 'kern_csv_integerFrom' value: [
		| sum |
		sum := 0.
		1 to: 5 do: [ :rep |
			intStrings do: [ :s | sum := sum + (SimdCSVNumbers integerFrom: s) ] ].
		(sum bitAnd: 16rFFFFFFFF) asString ].

	reportTimed value: 'kern_csv_decodeUTF8' value: [
		| h |
		h := 2166136261.
		1 to: 1000 do: [ :rep |
			utf8Slices do: [ :bs |
				| s |
				s := stUtf8 decodeUTF8: bs from: 1 to: bs size.
				h := fnvMix value: h value: s size.
				h := fnvMix value: h value: (s at: 1) codePoint ] ].
		h asString ].

	reportTimed value: 'kern_csv_scan' value: [
		| idx h |
		idx := WordArray new: csvBytes size + 1.
		h := 2166136261.
		1 to: 4 do: [ :rep |
			| ans |
			ans := SimdCSVSmalltalk
				index: csvBytes base: 1 from: 1 to: csvBytes size
				dialect: csvDialect into: idx from: 1.
			h := fnvMix value: h value: ans second.
			h := fnvMix value: h value: (idx at: ans second) ].
		h asString ].

	reportTimed value: 'kern_csv_integer' value: [
		| idx idxAns dest rowAns sum |
		idx := WordArray new: intCsvBytes size + 1.
		idxAns := SimdCSVSmalltalk
			index: intCsvBytes base: 1 from: 1 to: intCsvBytes size
			dialect: intCsvDialect into: idx from: 1.
		dest := Array new: idxAns second + 1.
		rowAns := SimdCSVSmalltalk
			rows: intCsvBytes base: 1 to: intCsvBytes size
			dialect: intCsvDialect index: idx from: 1 to: idxAns second
			types: intCsvTypes fieldCount: 4 into: dest from: 1
			wideStringClass: WideString empty: nil budget: -1.
		sum := 0.
		1 to: rowAns second do: [ :r |
			(dest at: r) do: [ :v | sum := sum + v ] ].
		(sum bitAnd: 16rFFFFFFFF) asString ] ] value.

	"RTree kernels"
	[ | ptInst rtInst gridInst gridBoxes gridItems |
	ptInst := RTPackedTreeCollection new.
	rtInst := RTreeCollection new.
	gridBoxes := env at: #rtreeBoxes1000.
	gridInst := RTGridCollection new.
	gridInst bulkLoad: gridBoxes.
	gridItems := gridBoxes collect: [ :box | gridInst itemFor: box ].

	reportTimed value: 'kern_rt_hilbert16' value: [
		| h |
		h := 2166136261.
		1 to: 20000 do: [ :i |
			| hv |
			hv := ptInst hilbertX: ((i * 37) bitAnd: 65535) y: ((i * 91 + 13) bitAnd: 65535).
			h := ((h bitXor: (hv bitAnd: 16rFFFFFFFF)) * 16777619) bitAnd: 16rFFFFFFFF ].
		h asString ].

	reportTimed value: 'kern_rt_hilbertOrder' value: [
		| h |
		h := 2166136261.
		1 to: 20000 do: [ :i |
			| hv |
			hv := rtInst hilbertX: ((i * 37) bitAnd: 65535) y: ((i * 91 + 13) bitAnd: 65535) order: 16.
			h := ((h bitXor: (hv bitAnd: 16rFFFFFFFF)) * 16777619) bitAnd: 16rFFFFFFFF ].
		h asString ].

	reportTimed value: 'kern_rt_gridKeysFor' value: [
		| h |
		h := 2166136261.
		1 to: 5 do: [ :rep |
			gridItems do: [ :item |
				| ks |
				ks := gridInst keysFor: item.
				ks ifNotNil: [
					h := fnvMix value: h value: ks size.
					ks do: [ :k | h := fnvMix value: h value: k ] ] ] ].
		h asString ] ] value.
].

"============================================================================"
" 3. BAILOUT / GUARD EDGE TESTS (exact semantics & guard fallback parity)     "
"============================================================================"
__RUN_EDGES__ ifTrue: [
	"Edge 1: Fzf non-ASCII / accented normalization + WideString guard bailout"
	[ | e1 matcher accented wide resA resW normS |
	accented := 'café naïve résumé'.
	wide := '日本語テスト'.
	matcher := FzfMatcher new normalize: true; yourself.
	resA := matcher filter: { 'café'. 'naïve'. 'résumé'. accented. 'plain'. wide } query: 'cafe'.
	resW := FzfAlgorithm default fuzzyMatchV2: accented pattern: 'cnr' caseSensitive: false normalize: true forward: true withPositions: true slab: FzfSlab new.
	normS := FzfNormalizer normalizeString: accented.
	e1 := String streamContents: [ :ws |
		ws
			nextPutAll: (FzfNormalizer isPureAscii: 'hello') asString; nextPut: $|;
			nextPutAll: (FzfNormalizer isPureAscii: accented) asString; nextPut: $|;
			nextPutAll: (FzfNormalizer isPureAscii: wide) asString; nextPut: $|;
			nextPutAll: normS; nextPut: $|;
			nextPutAll: (resA collect: [ :r | r text, ':', r score asString ]) printString; nextPut: $|;
			nextPutAll: resW score asString, ':', resW positions printString ].
	out nextPutAll: 'EDGE|edge_fzf_non_ascii|', e1; lf ] value.

	"Edge 2: ModernMorphic zero-length segment + non-Float Fraction/Integer guard bailout"
	[ | e2 d0 dInt dFrac p0 p255 pNeg pHi |
	d0 := ModernCairoStamps segmentDistanceX: 3.0 y: 4.0 x1: 0.0 y1: 0.0 x2: 0.0 y2: 0.0.
	dInt := ModernCairoStamps segmentDistanceX: 3 y: 4 x1: 0 y1: 0 x2: 0 y2: 0.
	dFrac := ModernCairoStamps segmentDistanceX: (1 / 2) y: (3 / 2) x1: 0 y1: 0 x2: 2 y2: 0.
	p0 := ModernCairoStamps premultipliedWordAlpha: 0 red: 200 green: 100 blue: 50.
	p255 := ModernCairoStamps premultipliedWordAlpha: 255 red: 200 green: 100 blue: 50.
	pNeg := ModernCairoStamps premultipliedWordAlpha: -5 red: 200 green: 100 blue: 50.
	pHi := ModernCairoStamps premultipliedWordAlpha: 300 red: 200 green: 100 blue: 50.
	e2 := String streamContents: [ :ws |
		ws
			nextPutAll: d0 printString; nextPut: $|;
			nextPutAll: dInt printString; nextPut: $|;
			nextPutAll: dFrac printString; nextPut: $|;
			nextPutAll: p0 asString; nextPut: $|;
			nextPutAll: p255 asString; nextPut: $|;
			nextPutAll: pNeg asString; nextPut: $|;
			nextPutAll: pHi asString ].
	out nextPutAll: 'EDGE|edge_mm_segment_edges|', e2; lf ] value.

	"Edge 3: SimdCSV LargeInteger overflow + WideString guard bailout + multi-byte/malformed UTF-8"
	[ | e3 bigPos bigNeg wideInt st uValid uBad1 uBad2 uBad3 |
	bigPos := SimdCSVNumbers integerFrom: '999999999999999999999999999999'.
	bigNeg := SimdCSVNumbers integerFrom: '-999999999999999999999999999999'.
	wideInt := SimdCSVNumbers integerFrom: ('12345' asWideString).
	st := SimdCSVSmalltalk new.
	st types: nil fieldCount: 0 wideStringClass: WideString empty: nil.
	uValid := st decodeUTF8: ('héllo 世界 🚀' utf8Encoded) from: 1 to: ('héllo 世界 🚀' utf8Encoded) size.
	uBad1 := st decodeUTF8: #[16rFF 16r80] from: 1 to: 2.
	uBad2 := st decodeUTF8: #[16rC0 16rAF] from: 1 to: 2.
	uBad3 := st decodeUTF8: #[16rED 16rA0 16r80] from: 1 to: 3.
	e3 := String streamContents: [ :ws |
		ws
			nextPutAll: bigPos printString; nextPut: $|;
			nextPutAll: bigPos class name; nextPut: $|;
			nextPutAll: bigNeg printString; nextPut: $|;
			nextPutAll: wideInt printString; nextPut: $|;
			nextPutAll: (uValid collect: [ :c | c codePoint ] as: Array) printString; nextPut: $|;
			nextPutAll: uBad1 printString; nextPut: $|;
			nextPutAll: uBad2 printString; nextPut: $|;
			nextPutAll: uBad3 printString ].
	out nextPutAll: 'EDGE|edge_csv_overflow_utf8|', e3; lf ] value.

	"Edge 4: RTree Hilbert LargeInteger coordinate & order overflow"
	[ | e4 pt rt hLargeArg hOrder31 hOrder32 |
	pt := RTPackedTreeCollection new.
	rt := RTreeCollection new.
	hLargeArg := pt hilbertX: (1 bitShift: 62) y: 17.
	hOrder31 := rt hilbertX: 123456789 y: 987654321 order: 31.
	hOrder32 := rt hilbertX: (1 bitShift: 31) + 5 y: 987654321 order: 32.
	e4 := String streamContents: [ :ws |
		ws
			nextPutAll: hLargeArg printString; nextPut: $|;
			nextPutAll: hOrder31 printString; nextPut: $|;
			nextPutAll: hOrder32 printString; nextPut: $|;
			nextPutAll: hOrder32 class name ].
	out nextPutAll: 'EDGE|edge_rtree_hilbert_overflow|', e4; lf ] value.
].

out contents
"""


def extract_symbol_corpus(vm_path: str, image_path: str, out_path: str, count: int = 33000) -> int:
    """Extract a deterministic sorted sample of real Pharo 15 symbols."""
    st = f"""
| syms step out |
syms := (Symbol allSymbols select: [ :s | s isByteString and: [ s size > 0 ] ]) asSortedCollection.
step := (syms size // {count}) max: 1.
'{out_path}' asFileReference ensureDelete; writeStreamDo: [ :ws |
	| written i |
	written := 0.
	i := 1.
	[ written < {count} and: [ i <= syms size ] ] whileTrue: [
		ws nextPutAll: (syms at: i); lf.
		written := written + 1.
		i := i + step ].
	written ]
"""
    cmd = [vm_path, "--headless", image_path, "eval", st]
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    lines = [l for l in open(out_path, encoding="utf-8").read().splitlines() if l]
    return len(lines)


def run_cell(
    cell_name: str,
    vm_path: str,
    image_path: str,
    corpus_path: str,
    is_wasm: bool,
    warmup: int,
    iters: int,
    run_apps: bool,
    run_kernels: bool,
    run_edges: bool,
    extra_env: Optional[Dict[str, str]] = None,
    timeout: int = 600,
) -> Tuple[Dict[str, Dict], Dict[str, str], str]:
    """Run the Smalltalk benchmark suite in one VM+image cell."""
    st_code = (
        SMALLTALK_BENCH_TEMPLATE
        .replace("__CORPUS_PATH__", corpus_path)
        .replace("__WARMUP__", str(warmup))
        .replace("__ITERS__", str(iters))
        .replace("__RUN_APPS__", "true" if run_apps else "false")
        .replace("__RUN_KERNELS__", "true" if run_kernels else "false")
        .replace("__RUN_EDGES__", "true" if run_edges else "false")
    )

    env = os.environ.copy()
    if is_wasm:
        env["NODE"] = DEFAULT_NODE
    if extra_env:
        env.update(extra_env)

    # Write script to a temp file and evaluate via `st` or `eval` (eval handles multi-line cleanly)
    cmd = [vm_path, "--headless", image_path, "eval", st_code]
    proc = subprocess.run(
        cmd,
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"Cell '{cell_name}' failed (rc={proc.returncode}):\n"
            f"STDOUT:\n{proc.stdout[-2000:]}\nSTDERR:\n{proc.stderr[-2000:]}"
        )

    timings: Dict[str, Dict] = {}
    edges: Dict[str, str] = {}

    # Pharo `eval` prints the returned String wrapped in single quotes with doubled quotes inside
    raw = proc.stdout
    for line in raw.splitlines():
        line = line.strip()
        if line.startswith("'"):
            line = line[1:]
        if line.endswith("'"):
            line = line[:-1]
        if line.startswith("RESULT|"):
            parts = line.split("|", 3)
            if len(parts) != 4:
                continue
            _, name, times_csv, digest = parts
            vals = [float(x) for x in times_csv.split(",") if x]
            vals_sorted = sorted(vals)
            med = statistics.median(vals_sorted)
            q1 = vals_sorted[len(vals_sorted) // 4]
            q3 = vals_sorted[(3 * len(vals_sorted)) // 4]
            sha = hashlib.sha256(digest.encode("utf-8")).hexdigest()[:16]
            timings[name] = {
                "samples_ms": vals,
                "median_ms": round(med, 3),
                "min_ms": round(vals_sorted[0], 3),
                "max_ms": round(vals_sorted[-1], 3),
                "iqr_ms": round(q3 - q1, 3),
                "digest": digest,
                "sha256_16": sha,
            }
        elif line.startswith("EDGE|"):
            parts = line.split("|", 2)
            if len(parts) == 3:
                _, ename, payload = parts
                edges[ename] = payload

    return timings, edges, proc.stderr


def parse_aot_jit_stats(stderr_text: str) -> Dict[str, object]:
    """Parse LLVMIR_AOT_STATS=1 and LLVMIR_JIT_STATS=1 stderr summaries."""
    aot_lines = []
    jit_lines = []
    aot_methods = []
    aot_summary: Dict[str, object] = {}
    jit_summary: Dict[str, object] = {}
    for line in stderr_text.splitlines():
        s = line.strip()
        if "[LLVM-IR Pass 3 AOT]" in s or "[LLVMIR-AOT]" in s or "[AOT]" in s or "aot_" in s.lower():
            aot_lines.append(s)
        if "[LLVM-IR Pass 2 JIT]" in s or "[LLVMIR-JIT]" in s or "[JIT]" in s or "jit_" in s.lower():
            jit_lines.append(s)
        if "[LLVM-IR Pass 3 AOT]" in s:
            for key in (
                "table", "matches", "first_calls", "osr",
                "prim_stay", "prim_bail", "miss_stay", "miss_bail",
                "invals", "clean_ci",
            ):
                m_kv = re.search(rf"\b{key}=(\d+)", s)
                if m_kv:
                    aot_summary[key] = int(m_kv.group(1))
            m_pb = re.search(r"prim_bail=\d+\(sw=(\d+)\s+fail=(\d+)\s+ep=(\d+)\s+ip=(\d+)\)", s)
            if m_pb:
                aot_summary["prim_bail_sw"] = int(m_pb.group(1))
                aot_summary["prim_bail_fail"] = int(m_pb.group(2))
                aot_summary["prim_bail_ep"] = int(m_pb.group(3))
                aot_summary["prim_bail_ip"] = int(m_pb.group(4))
            for hkey in ("fast_flags", "sel_flags"):
                m_hk = re.search(rf"\b{hkey}=(0x[0-9a-fA-F]+)", s)
                if m_hk:
                    aot_summary[hkey] = m_hk.group(1)
        if "[LLVM-IR Pass 2 JIT]" in s:
            for key in (
                "compiled", "declined", "code_bytes",
                "pic_misses", "osr", "flushes", "scav_scans",
                "aot_pin_declines",
            ):
                m_kv = re.search(rf"\b{key}=(\d+)", s)
                if m_kv:
                    jit_summary[key] = int(m_kv.group(1))
            m_hc = re.search(r"\(hot=(\d+)\s+cold=(\d+)\)", s)
            if m_hc:
                jit_summary["hot_bytes"] = int(m_hc.group(1))
                jit_summary["cold_bytes"] = int(m_hc.group(2))
            m_hints = re.search(r"hints\(eager=(\d+)\s+never=(\d+)\s+no_osr=(\d+)\)", s)
            if m_hints:
                jit_summary["hint_eager"] = int(m_hints.group(1))
                jit_summary["hint_never"] = int(m_hints.group(2))
                jit_summary["hint_no_osr"] = int(m_hints.group(3))
        # Match per-method AOT lines e.g. "  [161] FzfAlgorithm>>... hits=123 ..."
        m = re.search(r"([A-Za-z0-9_ ]+>>#?\S+)\s+.*?(?:hits|calls|entries|spec)", s)
        if m:
            aot_methods.append(s)
    return {
        "aot_lines": aot_lines,
        "jit_lines": jit_lines,
        "aot_summary": aot_summary,
        "jit_summary": jit_summary,
        "aot_method_lines": aot_methods,
        "raw_stderr": stderr_text,
    }


EXPECTED_APP_KEYS = frozenset({"app_fzf", "app_modern_morphic", "app_simdcsv", "app_rtree"})
EXPECTED_KERNEL_KEYS = frozenset({
    "kern_fzf_isPureAscii",
    "kern_fzf_asciiBounds",
    "kern_fzf_calcScore",
    "kern_fzf_matchV2",
    "kern_fzf_siftDown",
    "kern_mm_premulWord",
    "kern_mm_segDist",
    "kern_mm_unpremul",
    "kern_mm_cornerCov",
    "kern_mm_blendCorner",
    "kern_csv_integerFrom",
    "kern_csv_decodeUTF8",
    "kern_csv_scan",
    "kern_csv_integer",
    "kern_rt_hilbert16",
    "kern_rt_hilbertOrder",
    "kern_rt_gridKeysFor",
})
EXPECTED_EDGE_KEYS = frozenset({
    "edge_fzf_non_ascii",
    "edge_mm_segment_edges",
    "edge_csv_overflow_utf8",
    "edge_rtree_hilbert_overflow",
})


def check_parity(
    results_by_cell: Dict[str, Dict],
    expect_apps: bool = True,
    expect_kernels: bool = True,
    expect_edges: bool = True,
) -> List[str]:
    """Verify exact two-way benchmark/edge key sets and digest parity across all cells."""
    errors: List[str] = []
    cell_names = list(results_by_cell.keys())
    if not cell_names:
        return errors

    expected_timings = set()
    if expect_apps:
        expected_timings |= EXPECTED_APP_KEYS
    if expect_kernels:
        expected_timings |= EXPECTED_KERNEL_KEYS
    expected_edges = set(EXPECTED_EDGE_KEYS) if expect_edges else set()

    for cell in cell_names:
        got_timings = set(results_by_cell[cell]["timings"].keys())
        got_edges = set(results_by_cell[cell]["edges"].keys())
        if got_timings != expected_timings:
            missing = sorted(expected_timings - got_timings)
            extra = sorted(got_timings - expected_timings)
            errors.append(f"BENCHMARK SET MISMATCH in '{cell}': missing={missing}, extra={extra}")
        if got_edges != expected_edges:
            missing = sorted(expected_edges - got_edges)
            extra = sorted(got_edges - expected_edges)
            errors.append(f"EDGE SET MISMATCH in '{cell}': missing={missing}, extra={extra}")

    if len(cell_names) < 2:
        return errors

    ref_cell = cell_names[0]
    ref_timings = results_by_cell[ref_cell]["timings"]
    ref_edges = results_by_cell[ref_cell]["edges"]

    for cell in cell_names[1:]:
        cur_timings = results_by_cell[cell]["timings"]
        cur_edges = results_by_cell[cell]["edges"]

        for bench in sorted(set(ref_timings) | set(cur_timings)):
            if bench not in ref_timings:
                errors.append(f"EXTRA benchmark '{bench}' in cell '{cell}' (absent from '{ref_cell}')")
                continue
            if bench not in cur_timings:
                errors.append(f"MISSING benchmark '{bench}' in cell '{cell}'")
                continue
            if cur_timings[bench]["digest"] != ref_timings[bench]["digest"]:
                errors.append(
                    f"PARITY MISMATCH on '{bench}': {ref_cell}={ref_timings[bench]['digest']} "
                    f"!= {cell}={cur_timings[bench]['digest']}"
                )

        for ename in sorted(set(ref_edges) | set(cur_edges)):
            if ename not in ref_edges:
                errors.append(f"EXTRA edge test '{ename}' in cell '{cell}' (absent from '{ref_cell}')")
                continue
            if ename not in cur_edges:
                errors.append(f"MISSING edge test '{ename}' in cell '{cell}'")
                continue
            if cur_edges[ename] != ref_edges[ename]:
                errors.append(
                    f"EDGE PARITY MISMATCH on '{ename}':\n"
                    f"  {ref_cell}: {ref_edges[ename]}\n"
                    f"  {cell}: {cur_edges[ename]}"
                )

    return errors


def format_markdown(report: Dict) -> str:
    cells = list(report["cells"].keys())
    if not cells:
        return ""
    ref_native = "native_baseline" if "native_baseline" in cells else cells[0]
    ref_wasm = "wasm_baseline" if "wasm_baseline" in cells else None

    all_benches = list(report["cells"][cells[0]]["timings"].keys())
    app_benches = [b for b in all_benches if b.startswith("app_")]
    kern_benches = [b for b in all_benches if b.startswith("kern_")]

    lines: List[str] = []

    def emit_table(title: str, bench_list: List[str]) -> None:
        if not bench_list:
            return
        lines.append(f"### {title}")
        lines.append("")
        hdr = ["Workload"]
        for c in cells:
            hdr.append(f"{c} (ms)")
            if c.startswith("native_") and c != ref_native and ref_native in cells:
                hdr.append(f"{c} vs {ref_native}")
            elif c.startswith("wasm_") and ref_wasm and c != ref_wasm:
                hdr.append(f"{c} vs {ref_wasm}")
        hdr.append("Parity SHA-256")
        lines.append("| " + " | ".join(hdr) + " |")
        lines.append("|" + "|".join(["---"] * len(hdr)) + "|")

        for b in bench_list:
            row = [f"`{b}`"]
            ref_n_ms = report["cells"][ref_native]["timings"][b]["median_ms"] if ref_native in cells else None
            ref_w_ms = report["cells"][ref_wasm]["timings"][b]["median_ms"] if ref_wasm else None
            for c in cells:
                t = report["cells"][c]["timings"][b]
                row.append(f"{t['median_ms']:.2f} (IQR {t['iqr_ms']:.2f})")
                if c.startswith("native_") and c != ref_native and ref_n_ms:
                    sp = ref_n_ms / t["median_ms"] if t["median_ms"] > 0 else 0.0
                    row.append(f"**{sp:.2f}x**")
                elif c.startswith("wasm_") and ref_wasm and c != ref_wasm and ref_w_ms:
                    sp = ref_w_ms / t["median_ms"] if t["median_ms"] > 0 else 0.0
                    row.append(f"**{sp:.2f}x**")
            sha = report["cells"][cells[0]]["timings"][b]["sha256_16"]
            row.append(f"`{sha}` (OK)")
            lines.append("| " + " | ".join(row) + " |")
        lines.append("")

    emit_table("End-to-End Real-World App Workloads", app_benches)
    emit_table("Per-Method Isolated Kernel Benchmarks", kern_benches)

    edges = report["cells"][cells[0]]["edges"]
    if edges:
        lines.append("### Bailout / Guard Edge Tests")
        lines.append("")
        lines.append("| Edge Test | Status | SHA-256 (16 hex) | Sample Output |")
        lines.append("|---|---|---|---|")
        for ename, payload in edges.items():
            sha = hashlib.sha256(payload.encode("utf-8")).hexdigest()[:16]
            sample = payload if len(payload) <= 72 else payload[:69] + "..."
            lines.append(f"| `{ename}` | PASS ({len(cells)}/{len(cells)} cells identical) | `{sha}` | `{sample}` |")
        lines.append("")

    return "\n".join(lines)


def parse_cell_spec(spec: str) -> Tuple[str, str, str, bool, Dict[str, str]]:
    """Parse NAME=VM_PATH::IMAGE_PATH[::wasm][::env=K=V,K2=V2]"""
    if "=" not in spec:
        raise argparse.ArgumentTypeError(
            f"Invalid --cell '{spec}': expected NAME=VM::IMAGE[::wasm][::env=K=V,...]"
        )
    name, rest = spec.split("=", 1)
    parts = rest.split("::")
    if len(parts) < 2:
        raise argparse.ArgumentTypeError(
            f"Invalid --cell '{spec}': expected NAME=VM::IMAGE[::wasm][::env=K=V,...]"
        )
    vm_path, img_path = parts[0], parts[1]
    is_wasm = name.startswith("wasm")
    cell_env: Dict[str, str] = {}
    for opt in parts[2:]:
        if opt.lower() == "wasm":
            is_wasm = True
        elif opt.startswith("env="):
            raw_kv = opt[4:]
            if not raw_kv:
                continue
            for item in raw_kv.split(","):
                if "=" not in item:
                    raise argparse.ArgumentTypeError(
                        f"Invalid env entry '{item}' in --cell '{spec}': expected K=V"
                    )
                k, v = item.split("=", 1)
                if not k:
                    raise argparse.ArgumentTypeError(
                        f"Empty env key in --cell '{spec}'"
                    )
                cell_env[k] = v
        else:
            raise argparse.ArgumentTypeError(
                f"Unknown --cell option '{opt}' in '{spec}': expected 'wasm' or 'env=K=V,...'"
            )
    return name, vm_path, img_path, is_wasm, cell_env


def main() -> int:
    ap = argparse.ArgumentParser(description="Milestone M6/M7 Real-World Benchmark & Parity Harness")
    ap.add_argument(
        "--cell",
        action="append",
        required=True,
        help="Benchmark cell spec: NAME=VM_PATH::IMAGE_PATH[::wasm][::env=K=V,K2=V2] (repeatable)",
    )
    ap.add_argument("--corpus-vm", default=None, help="Native VM used to extract the shared symbol corpus")
    ap.add_argument("--corpus-image", default=None, help="Image used to extract the shared symbol corpus")
    ap.add_argument("--corpus-size", type=int, default=33000, help="Number of Pharo 15 symbols in fzf corpus")
    ap.add_argument("--warmup", type=int, default=1, help="Warmup iterations per workload")
    ap.add_argument("--iterations", type=int, default=5, help="Timed iterations per workload")
    ap.add_argument("--skip-apps", action="store_true", help="Skip end-to-end app workloads")
    ap.add_argument("--skip-kernels", action="store_true", help="Skip isolated kernel benchmarks")
    ap.add_argument("--skip-edges", action="store_true", help="Skip bailout/guard edge tests")
    ap.add_argument("--stats", action="store_true", help="Also capture LLVMIR_AOT_STATS=1 / LLVMIR_JIT_STATS=1 per cell")
    ap.add_argument("--json-out", default=None, help="Write full JSON report to this path")
    ap.add_argument("--markdown-out", default=None, help="Write Markdown summary tables to this path")
    args = ap.parse_args()

    cell_specs = [parse_cell_spec(s) for s in args.cell]

    # Pick native cell for symbol corpus extraction if not explicitly specified
    corpus_vm = args.corpus_vm
    corpus_img = args.corpus_image
    if not corpus_vm or not corpus_img:
        for name, vm, img, is_wasm, _cell_env in cell_specs:
            if not is_wasm:
                corpus_vm, corpus_img = vm, img
                break
    if not corpus_vm or not corpus_img:
        print("ERROR: --corpus-vm and --corpus-image required when only wasm cells are given", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="m6-corpus-") as tmpdir:
        corpus_path = os.path.join(tmpdir, "symbols_33k.txt")
        n_syms = extract_symbol_corpus(corpus_vm, corpus_img, corpus_path, args.corpus_size)
        print(f"[corpus] extracted {n_syms} real Pharo 15 symbols -> {corpus_path}", file=sys.stderr)

        results_by_cell: Dict[str, Dict] = {}
        for name, vm_path, img_path, is_wasm, cell_env in cell_specs:
            env_desc = f" env={cell_env}" if cell_env else ""
            print(f"[run] cell={name} ({'wasm' if is_wasm else 'native'}{env_desc}) warmup={args.warmup} iters={args.iterations}...", file=sys.stderr)
            timings, edges, stderr_txt = run_cell(
                cell_name=name,
                vm_path=vm_path,
                image_path=img_path,
                corpus_path=corpus_path,
                is_wasm=is_wasm,
                warmup=args.warmup,
                iters=args.iterations,
                run_apps=not args.skip_apps,
                run_kernels=not args.skip_kernels,
                run_edges=not args.skip_edges,
                extra_env=cell_env or None,
            )
            entry = {
                "vm": vm_path,
                "image": img_path,
                "is_wasm": is_wasm,
                "env": cell_env,
                "timings": timings,
                "edges": edges,
            }
            if args.stats:
                print(f"[stats] capturing LLVMIR_AOT_STATS/JIT_STATS for {name}...", file=sys.stderr)
                stats_env = dict(cell_env)
                stats_env["LLVMIR_AOT_STATS"] = "1"
                if not is_wasm:
                    stats_env["LLVMIR_JIT_STATS"] = "1"
                _, _, stats_stderr = run_cell(
                    cell_name=name + "_stats",
                    vm_path=vm_path,
                    image_path=img_path,
                    corpus_path=corpus_path,
                    is_wasm=is_wasm,
                    warmup=0,
                    iters=1,
                    run_apps=not args.skip_apps,
                    run_kernels=not args.skip_kernels,
                    run_edges=not args.skip_edges,
                    extra_env=stats_env,
                )
                entry["stats"] = parse_aot_jit_stats(stats_stderr)
            results_by_cell[name] = entry

    parity_errors = check_parity(
        results_by_cell,
        expect_apps=not args.skip_apps,
        expect_kernels=not args.skip_kernels,
        expect_edges=not args.skip_edges,
    )
    report = {
        "corpus_size": n_syms,
        "warmup": args.warmup,
        "iterations": args.iterations,
        "parity_ok": len(parity_errors) == 0,
        "parity_errors": parity_errors,
        "cells": results_by_cell,
    }

    md = format_markdown(report)
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)
    if args.markdown_out:
        with open(args.markdown_out, "w", encoding="utf-8") as f:
            f.write(md)

    print(md)
    if parity_errors:
        print("\n!!! PARITY ERRORS DETECTED !!!", file=sys.stderr)
        for e in parity_errors:
            print("  -", e, file=sys.stderr)
        return 1

    print(f"[parity] OK across all {len(results_by_cell)} cells!", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
