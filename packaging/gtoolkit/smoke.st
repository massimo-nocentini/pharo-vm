"smoke.st - check the Glamorous Toolkit image that load.st saved (docs/GToolkit.md)

	pharo --headless Pharo13.1-gtoolkit.image --no-default-preferences st --no-source packaging/gtoolkit/smoke.st

(build.sh runs it natively; lane 93 runs it in the node WebAssembly VM too.)  It checks:

	1. the classes of Sparta-Cairo, Bloc, Brick, GToolkit and PharoGToolkit-Web / -Welcome,
	   the welcome pending, the PharoGToolkit-Web overrides, and cursor: leaving the hand in place;
	2. drawings by Sparta-Cairo (Cairo + FreeType through FFI):
	   - a BlElement with rounded border and BlTextElement
	   - a BrButton with label
	   - a BrEditor with multi-line code (exercising PharoGToolkitParagraph layout, cursor rect,
	     selection rects, hit-testing, up/down navigation, and Cairo painting)
	   - a GtPharoSnippetCoder element
	   - a GtInspector on 42 (both header/tabs and Preview editor)
	   - a GtWorldElement with a LeDatabasesRegistry knowledgeBase
	   - a PharoGToolkitMorphicForm drawn into directly via SpartaCairoCanvas
	3. unit tests (including Sparta-Cairo and PharoGToolkitParagraph edge cases).

It prints one line per check that failed, then

	GToolkit smoke classes <n> tests <run> passed <p> skipped <s> failed <f> errors <e> ok

or the same line ending with FAILED, and exits with status 1 when a check failed."

| out lineEnd line problems classes drawn run passed skipped failed errors globals |
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
line := [ :string | out nextPutAll: string; nextPutAll: lineEnd; flush ].
problems := OrderedCollection new.
globals := Smalltalk globals.
run := passed := skipped := failed := errors := 0.

"1. the classes and overrides"
classes := #( #SpartaCairoCanvas #SpartaCairoImageSurface #SpartaCairoScaledFont
	#BlElement #BlSpace #BlTextElement #BlMorphicWindowHost #BlMorphicFormSurfaceRenderer
	#BrButton #BrEditor #BrTextEditorParagraphElement
	#GtWorld #GtWorldElement #GtInspector #GtPharoSnippetCoder
	#PharoGToolkitMorphicForm #PharoGToolkitParagraph #PharoGToolkitWeb #PharoGToolkitWelcome ).
classes do: [ :name | (globals includesKey: name) ifFalse: [ problems add: 'no class ' , name ] ].
problems ifEmpty: [
	(globals at: #PharoGToolkitWelcome) isPending ifFalse: [ problems add: 'the welcome window is not pending' ].
	{
		#LibC -> #gtFallbackMemcpyDest:src:size:.
		#BlMorphicFormSurfaceRenderer -> #initializeSurface:.
		#BlMorphicSpaceHostMorph -> #initialize.
		#BlMorphicSpaceHostMorph -> #handleTextInputEvent:.
		#BlMorphicEventHandler -> #convertKeyFromEvent:.
		#BlMorphicEventHandler -> #handleKeyDown:.
		#BlMorphicEventHandler -> #handleTextInputEvent:.
		#BlMorphicWindowHostSpace -> #cursor:.
		#BlMorphicHostSpace -> #cursor:.
		#BrTextEditorParagraphElement -> #buildParagraph.
		#SkiaLibrary -> #hasModule.
		#GtHomeMultiCardGetStartedSection -> #gtBookCard.
		#GtHomeNotifications -> #availableNotifications.
		#GtHome -> #createVersionLabel.
		#GtVirtualMachine -> #primitiveAppVersion.
		#SpartaCairoScaledFont -> #makeTextRunNoRelease:
	} do: [ :each |
		((globals at: each key) >> each value) package name = 'PharoGToolkit-Web'
			ifFalse: [ problems add: each key , '>>#' , each value , ' is not the one of PharoGToolkit-Web' ] ].
	{
		#BrGlamorousFonts -> #initializeFontsOn:.
		#BlSpartaSkiaCanvasBuilder -> #isSupported.
		#ByteArray -> #primitiveCopyFrom:at:to:at:size:
	} do: [ :each |
		((globals at: each key) classSide >> each value) package name = 'PharoGToolkit-Web'
			ifFalse: [ problems add: each key , ' class>>#' , each value , ' is not the one of PharoGToolkit-Web' ] ].
	((globals at: #LGitLibrary) >> #initializeStructures) package name = 'VM-Plugins-Primitives-Overrides-LibGit'
		ifFalse: [ problems add: 'LGitLibrary>>#initializeStructures is not the one of VM-Plugins-Primitives-Overrides-LibGit' ].

	"the hand keeps its point when a space of a Morphic host changes the cursor (including nil)"
	#( #BlMorphicWindowHostSpace #BlMorphicHostSpace ) do: [ :name |
		| hand before |
		hand := World currentHand.
		before := hand position.
		hand position: 499 @ 249.
		(globals at: name) basicNew cursor: Cursor normal.
		hand position = (499 @ 249) ifFalse: [
			problems add: name , '>>#cursor: moved the hand to ' , hand position printString ].
		(globals at: name) basicNew cursor: nil.
		hand position = (499 @ 249) ifFalse: [
			problems add: name , '>>#cursor: nil moved the hand to ' , hand position printString ].
		hand position: before ].

	line value: 'GToolkit smoke: ' , SystemVersion current printString
		, ', canvas: ' , (globals at: #Bloc) preferableSpartaCanvas printString
		, ', PharoGToolkitMorphicForm needed: ' , (globals at: #PharoGToolkitMorphicForm) isNeeded printString
		, ' (the VM ' , ((globals at: #PharoGToolkitMorphicForm) isNeeded ifTrue: [ 'has no' ] ifFalse: [ 'has' ]) , ' SurfacePlugin)' ].

"2. the drawings"
drawn := [ :name :form :extent |
	| colours |
	colours := Set new.
	0 to: form height - 1 by: 2 do: [ :y |
		0 to: form width - 1 by: 2 do: [ :x | colours add: (form pixelValueAt: x @ y) ] ].
	(extent isNil or: [ form extent = extent ]) ifFalse: [
		problems add: name , ' drawn as ' , form extent printString , ', not ' , extent printString ].
	colours size > 1 ifFalse: [ problems add: name , ' drawn in one colour' ].
	line value: 'GToolkit smoke: drew ' , name , ', ' , form extent printString , ', ' , colours size printString , ' colours' ].

problems ifEmpty: [
	[
	| element button editor coder inspector world form canvas |
	element := (globals at: #BlElement) new
		size: 220 @ 80;
		background: Color red;
		border: ((globals at: #BlBorder) paint: Color blue width: 4);
		geometry: ((globals at: #BlRoundedRectangleGeometry) cornerRadius: 12);
		yourself.
	element addChild: (((globals at: #BlTextElement) new text: ('Hello GT →' asRopedText fontSize: 20))
		relocate: 16 @ 24;
		yourself).
	drawn value: 'a BlElement' value: element asSpartaForm value: 220 @ 80.

	button := (globals at: #BrButton) new
		aptitude: (globals at: #BrGlamorousButtonWithLabelAptitude);
		label: 'Glamorous Toolkit';
		yourself.
	drawn value: 'a BrButton' value: button asSpartaForm value: nil.

	editor := (globals at: #BrEditor) new
		aptitude: (globals at: #BrGlamorousCodeEditorAptitude);
		text: ('3 + 4' , String cr , '100 factorial "café → ok"');
		size: 360 @ 100;
		yourself.
	drawn value: 'a BrEditor' value: editor asSpartaForm value: 360 @ 100.

	coder := (globals at: #GtPharoSnippetCoder) forSource: '1 to: 5 collect: [ :i | i * i ]'.
	drawn value: 'a GtPharoSnippetCoder' value: ((coder asExpandedOnlyElement size: 420 @ 120) asSpartaForm) value: 420 @ 120.

	(globals at: #LeDatabasesRegistry) uniqueInstance ensureDatabase.
	inspector := ((globals at: #GtInspector) newOn: 42) size: 640 @ 420; yourself.
	drawn value: 'a GtInspector' value: inspector asSpartaForm value: 640 @ 420.

	world := (globals at: #GtWorldElement) new
		size: 800 @ 500;
		yourself.
	drawn value: 'a GtWorldElement' value: world asSpartaForm value: 800 @ 500.

	"Direct Sparta-Cairo drawing into PharoGToolkitMorphicForm (what BlMorphicWindowHost uses without SurfacePlugin)"
	form := (globals at: #PharoGToolkitMorphicForm) newExtent: 64 @ 32.
	canvas := (globals at: #SpartaCairoCanvas)
		createForData: form pointer
		extent: form extent
		stride: form stride
		format: (globals at: #SpartaCairoSurfaceFormat) CAIRO_FORMAT_ARGB32.
	canvas fill
		paint: Color green;
		path: (8 @ 8 extent: 24 @ 16);
		draw.
	canvas flush.
	drawn value: 'a PharoGToolkitMorphicForm' value: form value: 64 @ 32.
	(form colorAt: 16 @ 16) = Color green ifFalse: [
		problems add: 'cairo drew ' , (form colorAt: 16 @ 16) printString , ' into a PharoGToolkitMorphicForm, not green' ] ]
		on: Error
		do: [ :error |
			problems add: 'drawing: ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString.
			error signalerContext ifNotNil: [ :context |
				(context stack first: (context stack size min: 15)) do: [ :each | line value: '    ' , each printString ] ] ] ].

"3. PharoGToolkitParagraph unit assertions (empty, wrapping, tabs, cursor, selection, hit-test, up/down)"
problems ifEmpty: [
	[
	| check para emptyPara rect rects offset |
	check := [ :label :cond |
		run := run + 1.
		cond
			ifTrue: [ passed := passed + 1 ]
			ifFalse: [ failed := failed + 1. problems add: 'paragraph check failed: ' , label ] ].

	emptyPara := (globals at: #PharoGToolkitParagraph) new.
	emptyPara layoutWithWidth: 200.
	check value: 'empty charCount = 0' value: emptyPara charCount = 0.
	check value: 'empty lineCount = 1' value: emptyPara lineCount = 1.
	check value: 'empty height > 0' value: emptyPara height > 0.
	check value: 'empty cursor rect' value: (emptyPara cursorRectangleForCharacter: 0) height > 0.
	check value: 'empty hit-test = 0' value: (emptyPara charOffsetForPoint: 5 @ 5) = 0.
	check value: 'empty selection rects empty' value: (emptyPara rectanglesForChars: (0 to: 0) width: nil height: nil) isEmpty.

	para := (globals at: #PharoGToolkitParagraph) new.
	para
		addString: 'Hello world from Glamorous Toolkit on Sparta-Cairo'
		font: (globals at: #BlFont) new
		color: Color black
		background: nil.
	para layoutWithWidth: 120.
	check value: 'wrapped lineCount > 1' value: para lineCount > 1.
	check value: 'wrapped longestLine > 0' value: para longestLine > 0.
	check value: 'wrapped height > 20' value: para height > 20.
	rect := para cursorRectangleForCharacter: 5.
	check value: 'cursor at 5 has x > 0' value: rect left > 0.
	offset := para charOffsetForPoint: (rect left + 1) @ (rect top + 4).
	check value: 'hit-test roundtrip near 5' value: (offset - 5) abs <= 1.
	rects := para rectanglesForChars: (0 to: 11) width: nil height: nil.
	check value: 'selection rects non-empty' value: rects notEmpty.
	check value: 'charOffsetBelow from 0 found' value: ((para charOffsetBelow: 0 ifFound: [ :o | o > 0 ] ifNone: [ false ])).
	check value: 'charOffsetAbove from 0 none' value: ((para charOffsetAbove: 0 ifFound: [ :o | false ] ifNone: [ true ])).

	"Wrapped line boundary: start of line 2 belongs to line 2, cursor is at x=0, Up moves to line 1"
	[
		| line2Start r2 upOff line1End |
		line1End := para lineEndAt: 1.
		line2Start := line1End.
		check value: 'line1End > 0 and < charCount' value: (line1End > 0 and: [ line1End < para charCount ]).
		check value: 'lineIndexForCharacter: line2Start = 2' value: (para lineIndexForCharacter: line2Start) = 2.
		r2 := para cursorRectangleForCharacter: line2Start.
		check value: 'cursor at line2Start has x = 0 and y > 0' value: (r2 left = 0 and: [ r2 top > 0 ]).
		upOff := para charOffsetAbove: line2Start ifFound: [ :o | o ] ifNone: [ -1 ].
		check value: 'charOffsetAbove: line2Start finds line 1' value: (upOff >= 0 and: [ (para lineIndexForCharacter: upOff) = 1 ]).
		check value: 'charOffsetAbove: charCount does not get stuck on last line' value: (
			(para charOffsetAbove: para charCount ifFound: [ :o | (para lineIndexForCharacter: o) < para lineCount ] ifNone: [ false ])).
		check value: 'lineHeightAt: 1 > 0' value: (para lineHeightAt: 1) > 0.
		check value: 'lineWidthAt: 1 > 0' value: (para lineWidthAt: 1) > 0.
		check value: 'lineHeightForCharacter: 0 > 0' value: (para lineHeightForCharacter: 0) > 0.
		check value: 'lineIndexForPoint: (0@0) = 1' value: (para lineIndexForPoint: 0 @ 0) = 1.
		check value: 'charOffsetForPoint:lineIndex:' value: ((para charOffsetForPoint: 0 @ 0 lineIndex: 2) = line2Start) ] value.

	"Mid-word wrapping for a long unbroken token and wavy underline decoration painting"
	[
		| longPara dec decPara surf c |
		longPara := (globals at: #PharoGToolkitParagraph) new.
		longPara
			addString: 'SupercalifragilisticexpialidociousSelectorName'
			font: (globals at: #BlFont) new
			color: Color black
			background: nil.
		longPara layoutWithWidth: 90.
		check value: 'long token wraps to > 1 line' value: longPara lineCount > 1.
		check value: 'long token longestLine <= 95' value: longPara longestLine <= 95.

		dec := (globals at: #BlTextDecoration) new
			color: Color red;
			wavy;
			withUnderline;
			yourself.
		decPara := (globals at: #PharoGToolkitParagraph) new.
		decPara
			addString: 'underlined error'
			font: (globals at: #BlFont) new
			color: Color black
			background: nil
			decoration: dec.
		decPara layoutWithWidth: 300.
		surf := (globals at: #SpartaCairoCanvas) extent: 200 @ 40.
		decPara paintOn: surf at: 0 @ 0.
		check value: 'decorated paragraph painted cleanly' value: decPara height > 0 ] value.

	"Tab handling preserves 1-char offset"
	para := (globals at: #PharoGToolkitParagraph) new.
	para
		addString: (String with: Character tab) , 'abc'
		font: (globals at: #BlFont) new
		color: Color black
		background: nil.
	para layoutWithWidth: 400.
	check value: 'tab charCount = 4' value: para charCount = 4.
	check value: 'tab advances cursor' value: (para cursorRectangleForCharacter: 1) left > 0.

	"BlMorphicEventHandler Pharo 13 keyboard & Unicode text input checks"
	[
		| handler makeKeyEvt osSyms |
		handler := (globals at: #BlMorphicEventHandler) new.
		osSyms := globals at: #OSKeySymbols.
		makeKeyEvt := [ :sym |
			| kv |
			kv := (globals at: #OSWindowMorphicEventHandler) new mapSymbolToKeyValue: sym.
			(globals at: #KeyboardEvent) new
				setType: #keyDown buttons: 0 position: 0 @ 0 keyValue: kv charCode: kv hand: nil stamp: 0;
				key: (osSyms mapKeySymbolValueToKeyboardKey: sym);
				yourself ].
		check value: 'SHIFT_L -> shiftLeft' value: ((handler convertKeyFromEvent: (makeKeyEvt value: (osSyms classPool at: #OSK_LSHIFT))) = (globals at: #BlKeyboardKey) shiftLeft).
		check value: 'CONTROL_L -> controlLeft' value: ((handler convertKeyFromEvent: (makeKeyEvt value: (osSyms classPool at: #OSK_LCTRL))) = (globals at: #BlKeyboardKey) controlLeft).
		check value: 'ALT_L -> altLeft' value: ((handler convertKeyFromEvent: (makeKeyEvt value: (osSyms classPool at: #OSK_LALT))) = (globals at: #BlKeyboardKey) altLeft).
		check value: 'SUPER_L -> metaLeft' value: ((handler convertKeyFromEvent: (makeKeyEvt value: (osSyms classPool at: #OSK_LGUI))) = (globals at: #BlKeyboardKey) metaLeft).
		check value: 'PAGE_UP -> pageUp' value: ((handler convertKeyFromEvent: (makeKeyEvt value: (osSyms classPool at: #OSK_PAGEUP))) = (globals at: #BlKeyboardKey) pageUp).
		check value: 'PAGE_DOWN -> pageDown' value: ((handler convertKeyFromEvent: (makeKeyEvt value: (osSyms classPool at: #OSK_PAGEDOWN))) = (globals at: #BlKeyboardKey) pageDown).
		check value: 'F1 -> F1' value: ((handler convertKeyFromEvent: (makeKeyEvt value: (osSyms classPool at: #OSK_F1))) = (globals at: #BlKeyboardKey) F1).
		check value: 'BACKSPACE -> backspace' value: ((handler convertKeyFromEvent: (makeKeyEvt value: 8)) = (globals at: #BlKeyboardKey) backspace).
		check value: 'DELETE -> delete' value: ((handler convertKeyFromEvent: (makeKeyEvt value: 127)) = (globals at: #BlKeyboardKey) delete).
		check value: 'TextInputEvent with nil buttons handled cleanly' value: ([
			| tiEvt |
			tiEvt := (globals at: #TextInputEvent) new text: 'é → λ'; yourself.
			[ handler handleTextInputEvent: tiEvt. true ] on: Error do: [ :e | false ] ] value).
		check value: 'GtVirtualMachine bundleVersion non-empty' value: (globals at: #GtVirtualMachine) instance bundleVersion notEmpty.
		check value: 'GtHomeNotifications empty without GT Book' value: ((globals at: #GtHomeNotifications) new availableNotifications isEmpty) ] value.

	"ByteArray primitiveCopyFrom:at:to:at:size: fallback checks (offsets, WideString, ExternalAddress, bad args)"
	[
		| src dst ea ws wsCopy copied badRaised |
		src := #[ 10 20 30 40 50 60 70 80 ].
		ea := ExternalAddress allocate: 16.
		[
			copied := ByteArray primitiveCopyFrom: src at: 2 to: ea at: 5 size: 5.
			check value: 'ba->ea offset copied = 5' value: copied = 5.
			dst := ByteArray new: 8 withAll: 0.
			copied := ByteArray primitiveCopyFrom: ea at: 5 to: dst at: 3 size: 5.
			check value: 'ea->ba offset copied = 5' value: copied = 5.
			check value: 'ba->ea->ba roundtrip' value: dst = #[ 0 0 20 30 40 50 60 0 ].
			check value: 'ExternalAddress>>copyFrom:to:' value: (ea copyFrom: 5 to: 9) = #[ 20 30 40 50 60 ].

			ws := String with: (Character value: 16r2192) with: $A with: (Character value: 16r2022).
			check value: 'ws isWideString' value: ws isWideString.
			copied := ByteArray primitiveCopyFrom: ws at: 1 to: ea at: 1 size: ws byteSize.
			wsCopy := WideString new: ws size.
			ByteArray primitiveCopyFrom: ea at: 1 to: wsCopy at: 1 size: ws byteSize.
			check value: 'WideString roundtrip' value: (copied = ws byteSize and: [ wsCopy = ws ]).

			badRaised := [ ByteArray primitiveCopyFrom: src at: 1 to: ea at: 1 size: -1. false ]
				on: PrimitiveFailed do: [ :e | true ].
			check value: 'negative size raises PrimitiveFailed' value: badRaised.
			badRaised := [ ByteArray primitiveCopyFrom: src at: 1 to: ExternalAddress null at: 1 size: 4. false ]
				on: PrimitiveFailed do: [ :e | true ].
			check value: 'null ExternalAddress raises PrimitiveFailed' value: badRaised.
			badRaised := [ ByteArray primitiveCopyFrom: src at: 5 to: ea at: 1 size: 8. false ]
				on: PrimitiveFailed do: [ :e | true ].
			check value: 'buffer overflow raises PrimitiveFailed' value: badRaised
		] ensure: [ ea free ] ] value.

	line value: 'GToolkit smoke: unit checks ' , passed printString , '/' , run printString ]
		on: Error
		do: [ :error |
			errors := errors + 1.
			problems add: 'paragraph check error: ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString.
			error signalerContext ifNotNil: [ :context |
				(context stack first: (context stack size min: 12)) do: [ :each | line value: '    ' , each printString ] ] ] ].

problems do: [ :each | line value: 'GToolkit smoke problem: ' , each ].
line value: 'GToolkit smoke classes ' , classes size printString , ' tests ' , run printString , ' passed '
	, passed printString , ' skipped ' , skipped printString , ' failed ' , failed printString , ' errors '
	, errors printString , (problems isEmpty ifTrue: [ ' ok' ] ifFalse: [ ' FAILED' ]).
problems isEmpty
	ifTrue: [ Smalltalk exit: 0 ]
	ifFalse: [ Smalltalk exitFailure ]
