"smoke.st - a quick check of an image that load.st saved (docs/Batteries.md)

	[BATTERIES_SMOKE=native] pharo --headless Pharo15-batteries.image --no-default-preferences st --no-source packaging/batteries/smoke.st

The image starts again (so the save of load.st left nothing running), has the classes of every project and the RTree
of the fork, the page of the first opening still to show (PharoBatteriesWelcome), the icons of its UI are the Material Symbols in monochrome gray, its facades answer in Smalltalk, its standard fonts are
Noto Sans and Noto Sans Mono (drawn by FreeType with glyphs for λ/… in UI and λ/→ in code, when FreeType is on), its UI theme is ModernLightTheme (neutral Gray UI palette, with 1-call ModernDarkTheme / ModernAdwaitaLightTheme / ModernMaterial3LightTheme / Nord / Catppuccin / ModernBluecurveTheme switching), and the
tests of a few packages pass:

	basic (any VM, the default): RTree-Tests, TimSort-Smalltalk-Tests, VM-Plugins-Primitives-Tests (the
	        UtilsPlugin's Smalltalk twin, and the plugin too when the VM has it),
	        VM-Plugins-Primitives-Overrides-Tests (the methods of Pharo that the Overrides package runs on the
	        primitives of the VM, against Pharo's own code; those of a plugin the VM has not skip), SimdCSV-Tests (its Smalltalk
	        backend, and the plugin too when the VM has it; its slow tests skip), PCRE2-Tests (which skip
	        without the PCRE2Plugin, but those of the unavailable case, the escapes and the options), SQLite-Tests
	        (which skip without the SQLitePlugin, but those of the unavailable case, the packages, the limits and the
	        values; every connection of the tests has a timeout of 10 s), TreeSitter-Tests (which skip without
	        the TreeSitterPlugin), WebFetch-Tests and
	        WebFetch-Zinc-Tests (on a host made by the tests: those of a real fetch skip), Zstd-Tests (which skip without
	        the ZstdPlugin and the AsyncJobsPlugin, but those of the unavailable case), Lazy-Tests, Lazy-SQLite-Tests,
	        Lazy-SimdCSV-Tests, Lazy-PCRE2-Tests and Lazy-WebFetch-Tests (those that need a plugin skip without it), CMark-Tests, CMark-Roassal-Tests
	        and CMark-Calypso-Tests (whose tests that parse skip without the CMarkPlugin), Delimcc-Tests,
	        Delimcc-Continuation-Tests and ContinuationTest (Pharo's, with the fixes of Delimcc-Continuation),
	        MaterialSymbols-Tests and Bluecurve-Tests (which put the icons back after each test) and
	        MaterialSymbols-Protocols-Tests (the protocol symbols, in headless Calypso browsers), FontsST-Noto-Tests (Noto
	        Sans, Noto Serif, Noto Sans Mono, Noto Sans Display and Noto Sans Symbols, which put the standard fonts back after each test), FontsST-Luxi-Tests, ModernMorphic-Tests, ModernMorphic-GTK-Tests, ModernMorphic-Material3-Tests,
	        ModernMorphic-Nord-Tests, ModernMorphic-Catppuccin-Tests and ModernMorphic-Bluecurve-Tests (ModernLightTheme, ModernDarkTheme, ModernAdwaitaLightTheme, ModernMaterial3LightTheme, Nord, Catppuccin and ModernBluecurveTheme, Athens-Cairo FFI vector stamps and SHA-256 guarded HiDPI overrides,
	        which put the theme and standard fonts back after each test), Fzf-Tests (pure Smalltalk fuzzy matching engine
	        ported from junegunn/fzf and FzfSpotter index/dive-in/UI/registration tests), AI-Core-Tests,
	        AI-Gemini-Decisions-Tests and AI-Gemini-Decisions-UI-Tests (offline Gemini Decisions API wire-schema,
	        multimodal content, control-flow, batched reranker and Spec2 Inspector tests), LLVM-Compiler-Tests,
	        LLVM-Orc-Tests (whose live ORC execution tests skip without LLVMOrcPlugin), LLVM-VMBackend-Tests
	        (whose pharo-vm checkout parity tests skip without a repo checkout), and LLVM-Spec-Tests (X-Ray
	        SistaV1 <-> LLVM IR & ORC/PIC Inspector tabs and LLVMWorkbenchPresenter): CMark-Calypso-Tests
	        skipped when BATTERIES_CMARK_GROUPS, as for load.st, has not its group (CalypsoTests), the two of
	        MaterialSymbols when BATTERIES_MATERIALICONS_GROUPS has not theirs (SymbolsTests, SymbolsProtocolsTests), Bluecurve-Tests, FontsST-Luxi-Tests and ModernMorphic-Bluecurve-Tests when the groups of
	        their projects have not BluecurveTests, LuxiTests and BluecurveTests,
	        FontsST-Noto-Tests when BATTERIES_FONTS_GROUPS has not NotoTests, ModernMorphic-Tests when
	        BATTERIES_MODERNMORPHIC_GROUPS has neither Tests nor default, Fzf-Tests when BATTERIES_FZF_GROUPS has
	        neither Tests nor default, AI-Core-Tests, AI-Gemini-Decisions-Tests and AI-Gemini-Decisions-UI-Tests when
	        BATTERIES_AI_GROUPS has neither Tests nor default, and LLVM-Compiler-Tests, LLVM-Orc-Tests and LLVM-VMBackend-Tests when
	        BATTERIES_LLVM_GROUPS has neither Tests nor default, and the package is not there;
	native (BATTERIES_SMOKE=native, on a VM of this repository, whose plugins and cairo stack the tests then
	        use): also SimdJSON-Tests, TimSort-FFI-Tests, LibGLib-Tests, LibPangoCairo-Tests and
	        LibPoppler-Roassal-Tests, each of which must run tests, not only skip them; and PCRE2, SQLite, TreeSitter and Zstd must find their plugins.

One line per failure and error, then

	Batteries smoke <mode> classes <n> tests <run> passed <p> skipped <s> failed <f> errors <e> ok

ending in FAILED instead of ok when anything went wrong; exit status 0 for ok, 1 otherwise.  Nothing is saved
(--no-source keeps the .changes as it is)."

| environment out lineEnd line problems mode classes suites optional run passed skipped failed errors ok holdUI uiDone |
environment := OSEnvironment current.
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
line := [ :string | out nextPutAll: string; nextPutAll: lineEnd; flush ].
problems := OrderedCollection new.
mode := (environment at: 'BATTERIES_SMOKE' ifAbsent: [ '' ]) trimBoth ifEmpty: [ 'basic' ].
(#( 'basic' 'native' ) includes: mode) ifFalse: [
	line value: 'Batteries smoke: BATTERIES_SMOKE is ' , mode , ', not basic or native'.
	Smalltalk exitFailure ].

"The UI process waits, between two of its cycles, until the end: the checks and the tests change the theme, and lay out and
 draw the open windows, as it does, and the two of them would break each other's paragraphs and font caches (an error in the UI
 process ends the image).  Not UIManager default defer:, which runs the block at once, in this process, in an image without a UI."
holdUI := [ | held |
	held := Semaphore new.
	uiDone := Semaphore new.
	uiDone in: [ :done | MorphicRenderLoop new defer: [ held signal. done wait ] ].
	(held waitTimeoutSeconds: 60) ifTrue: [ problems add: 'the UI process did not stop between two cycles in 60 s' ] ].
holdUI value.

[
"1. a class or two of every project, the fork's RTree and Roassal"
classes := #( #LLVMCompiler #LLVMTailRecursionPlugin #LLVMInlineSelfPlugin #LLVMAOTPragmaPlugin #LLVMJitPragmaPlugin
	#LLVMAOTEligibility #LLVMAOTProfileExporter #LLVMAOTProfileAuditor #LLVMAOTSliceLowering #LLVMOrcEngine #LLVMIRVerifier
	#RSCanvas #RSPangoText #RSPdfPage #RTNaryTreeCollection #RTPackedTreeCollection #RTGridCollection
	#RTLooseQuadtreeCollection #UtilsPlugin #KnuthRandom #SplitMix64 #SimdJSONReader #NeoJSONReader #SimdUTF #SimdCSV
	#SimdCSVReader #TimSort #TimSortSmalltalk #PCRE2 #PCRE2Regex #PCRE2Match #SQLite #SQLiteConnection #SQLiteRow #TSPrimitives #TSLanguage #TSParser #TSSearchEngine #TSRewriteEngine #TSHighlightStyler #TSCodeSearchPresenter #TSPlaygroundPresenter #WebFetch #WebFetchZinc #WebFetchWebSocket #AsyncJobs #Zstd #ZstdReadStream #LazySequence #PangoLayout #PopplerDocument #BaselineOfRoassalMN #CMark #CMarkParser
	#CMarkRoassalRenderer #CTArray2D #CTKeyedValuedOrderedCollection #CTCategory #PartialContinuation #DelimccPrompt
	#MaterialIcons #MaterialSymbolsThemeIcons #FontsFamilySet #NotoFonts #NotoSansFonts #NotoSansMonoFonts #ModernMorphic #ModernLightTheme #ModernDarkTheme #ModernAdwaitaLightTheme #ModernMaterial3LightTheme
	#ModernBluecurveTheme #ModernBluecurveScheme #ModernBluecurveFonts #BluecurveThemeIcons #LuxiFonts #LuxiSansFonts #LuxiMonoFonts
	#ModernCairoStamps #ModernMorphicOverrides #FzfAlgorithm #FzfMatcher #FzfSpotter #FzfSpotterPresenter
	#AIJsonCodec #AISimdJsonCodec #AIInputBuilder #GeminiDecisionRubric #GeminiDecisionsClient #GeminiDecisionReranker #GeminiDecisionBarRenderer
	#PharoBatteriesWelcome ).
classes do: [ :name |
	(Smalltalk globals includesKey: name) ifFalse: [ problems add: 'no class ' , name ] ].
((environment at: 'BATTERIES_LLVM_GROUPS' ifAbsent: [ '' ]) substrings: ' ') in: [ :llvmGroups |
	(llvmGroups isEmpty or: [ llvmGroups includes: 'Spec' ]) ifTrue: [
		#( #LLVMXRayModel #LLVMMicroBenchmarkRunner #LLVMCompiledMethodIRPresenter #LLVMCompiledMethodDiagnosticsPresenter #LLVMWorkbenchPresenter ) do: [ :name |
			(Smalltalk globals includesKey: name) ifFalse: [ problems add: 'no class ' , name ] ] ] ].
(MCWorkingCopy allWorkingCopies select: [ :copy | copy packageName beginsWith: 'RTree' ]) do: [ :copy |
	copy modified ifTrue: [ problems add: copy packageName , ' is modified' ] ].
((IceRepository registry detect: [ :each | each name = 'RTree' ] ifNone: [ nil ])
	ifNil: [ '' ] ifNotNil: [ :repository | [ repository origin url ] on: Error do: [ '' ] ]) asString
		in: [ :url | (url includesSubstring: 'massimo-nocentini/RTree') ifFalse: [ problems add: 'RTree is not the fork: ' , url ] ].

"(load.st gives Iceberg back the settings of the stock image)"
IceCredentialsProvider providerType = IceNonInteractiveCredentialsProvider ifTrue: [
	problems add: 'Iceberg keeps the non-interactive credentials of load.st' ].

"the page of the first opening: still to show (this session has no display), it names every project and draws"
(Smalltalk at: #PharoBatteriesWelcome ifAbsent: [ nil ]) ifNotNil: [ :welcome |
	| canvas |
	welcome isPending ifFalse: [ problems add: 'the welcome page is not pending' ].
	#( 'llvm.st' 'Roassal' 'RTree' 'RoassalLayouts' 'cmark-gfm.st' 'libpangocairo.st' 'libpoppler.st' 'material-icons.st' 'simdjson.st'
		'simdcsv.st' 'simdutf.st' 'timsort.st' 'pcre2.st' 'sqlite.st' 'treesitter.st' 'web-fetch.st' 'zstd.st' 'lazy.st' 'vm-plugins-primitives.st' 'delimcc.st' 'Containers-Essentials'
		'Containers-Category' 'fonts.st' 'modern-morphic.st' 'fzf.st' 'ai.st' ) do: [ :name |
			(welcome contents includesSubstring: 'github.com/massimo-nocentini/' , name , ')') ifFalse: [
				problems add: 'the welcome page does not name ' , name ] ].
	canvas := RSCanvas new extent: 760 @ 620; yourself.
	[ welcome new drawOn: canvas ] on: Error do: [ :error | problems add: 'the welcome page: ' , error description ].
	(canvas shapes isEmpty or: [ (CMark isAvailable and: [ canvas shapes first allChildren size < 200 ]) ])
		ifTrue: [ problems add: 'the welcome page is empty' ] ].

"no class of the session but ExternalObject runs its startUp:, which nulls every external address of the image: run
 again after the world is drawn, it breaks what cairo made for it (an image saved with a Roassal canvas open)"
(Smalltalk at: #ExternalObject) in: [ :externalObject |
	externalObject withAllSubclassesDo: [ :each |
		((each ~~ externalObject and: [ SessionManager default hasRegistered: each name ]) and: [
			 (each class lookupSelector: #startUp:) methodClass == externalObject class ]) ifTrue: [
				problems add: each name , ' inherits startUp: of ExternalObject' ] ] ].

"the icons of the UI, as load.st left them: the Material Symbols in gray, monochrome (five keys that take the colour of
 the pack, and five status keys, which have fixed colours unless the pack is monochrome)"
((ThemeIcons classVarNamed: #Current) ifNil: [ nil ] ifNotNil: [ :pack | pack class name ]) = #MaterialSymbolsThemeIcons
	ifFalse: [ problems add: 'the icons of the UI are not MaterialSymbolsThemeIcons' ]
	ifTrue: [
		| pack gray keys |
		pack := ThemeIcons current.
		pack color = Color gray ifFalse: [ problems add: 'the Material Symbols are not gray: ' , pack color printString ].
		pack monochrome ifFalse: [ problems add: 'the Material Symbols are not monochrome' ].
		gray := (Color gray pixelValueForDepth: 32) bitAnd: 16rFFFFFF.
		keys := #( true false ) flatCollect: [ :plain |
			(((Smalltalk globals at: #MaterialSymbolsThemeIconsArt) entries select: [ :each | each fifth isNil = plain ])
				collect: [ :each | each first ]) first: 5 ].
		keys do: [ :key |
			| form |
			form := pack iconNamed: key.
			form unhibernate.
			((form bits anySatisfy: [ :pixel | (pixel bitShift: -24) > 0 ]) and: [
				(form bits reject: [ :pixel | (pixel bitShift: -24) = 0 ]) allSatisfy: [ :pixel |
					(pixel bitAnd: 16rFFFFFF) = gray ] ]) ifFalse: [ problems add: 'the icon ' , key , ' is not gray' ] ] ].

"the standard fonts, as load.st left them: Noto Sans (for the UI) and Noto Sans Mono (for code); drawn by FreeType (on any VM
 that has it: the fonts are in the image), with glyphs for λ/… in UI and λ/→ in code"
(Smalltalk globals at: #NotoSansFonts ifAbsent: [ nil ])
	ifNil: [ problems add: 'no NotoSansFonts' ]
	ifNotNil: [ :fonts |
	fonts isDefault ifFalse: [ problems add: 'the standard fonts are not Noto Sans and Noto Sans Mono' ].
	fonts isFreeTypeAvailable ifTrue: [
		{
			{ StandardFonts defaultFont. 'Noto Sans'. #( 16r3BB 16r2026 ) }.
			{ StandardFonts codeFont. 'Noto Sans Mono'. #( 16r3BB 16r2192 ) }.
			{ StandardFonts menuFont. 'Noto Sans'. #( 16r3BB 16r2026 ) }
		}
			do: [ :each |
				| font |
				font := each first realFont.
				((font isKindOf: FreeTypeFont) and: [ font familyName = each second ])
					ifFalse: [ problems add: 'the font ' , each first printString , ' is drawn by ' , font printString ]
					ifTrue: [
						(each third allSatisfy: [ :code | (font face ffiGetCharIndex: code) ~= 0 ]) ifFalse: [
							problems add: each second , ' is missing expected glyphs' ] ] ] ] ].

"the UI theme, as load.st left it: ModernLightTheme (neutral Gray UI + monochrome Color gray Material Symbols + Noto Sans / Noto Sans Mono), with ModernDarkTheme, ModernMaterial3LightTheme, ModernAdwaitaLightTheme, Nord, Catppuccin and ModernBluecurveTheme switchable in one call, and restored cleanly with its icons and its fonts"
UITheme current class name = #ModernLightTheme
	ifFalse: [ problems add: 'the UI theme is not ModernLightTheme: ' , UITheme current class name ]
	ifTrue: [
		(Smalltalk globals at: #ModernMorphic ifAbsent: [ nil ]) ifNotNil: [ :mm |
			[
			mm verify do: [ :each | problems add: 'ModernMorphic verify: ' , each ].
			mm installDark.
			UITheme current class name = #ModernDarkTheme
				ifFalse: [ problems add: 'ModernMorphic installDark did not activate ModernDarkTheme' ].
			mm installMaterial3Light.
			UITheme current class name = #ModernMaterial3LightTheme
				ifFalse: [ problems add: 'ModernMorphic installMaterial3Light did not activate ModernMaterial3LightTheme' ].
			mm installAdwaitaLight.
			UITheme current class name = #ModernAdwaitaLightTheme
				ifFalse: [ problems add: 'ModernMorphic installAdwaitaLight did not activate ModernAdwaitaLightTheme' ].
			(Smalltalk globals includesKey: #ModernBluecurveTheme) ifTrue: [
				mm installBluecurve.
				UITheme current class name = #ModernBluecurveTheme
					ifFalse: [ problems add: 'ModernMorphic installBluecurve did not activate ModernBluecurveTheme' ].
				((ThemeIcons classVarNamed: #Current) class name = #BluecurveThemeIcons and: [
					(Smalltalk globals at: #ModernBluecurveFonts) isFreeTypeAvailable not or: [ (Smalltalk globals at: #ModernBluecurveFonts) isDefault ] ])
					ifFalse: [ problems add: 'ModernBluecurveTheme has not BluecurveThemeIcons and ModernBluecurveFonts' ] ].
			(mm respondsTo: #installNordDark) ifTrue: [
				mm installNordDark.
				UITheme current class name = #ModernNordDarkTheme
					ifFalse: [ problems add: 'ModernMorphic installNordDark did not activate ModernNordDarkTheme' ] ].
			(mm respondsTo: #installCatppuccinLatte) ifTrue: [
				mm installCatppuccinLatte.
				UITheme current class name = #ModernCatppuccinLatteTheme
					ifFalse: [ problems add: 'ModernMorphic installCatppuccinLatte did not activate ModernCatppuccinLatteTheme' ] ].
			mm installLight.
			UITheme current class name = #ModernLightTheme
				ifFalse: [ problems add: 'ModernMorphic installLight did not restore ModernLightTheme' ].
			mm verify do: [ :each | problems add: 'ModernMorphic verify after round-trip: ' , each ] ]
				on: Error
				do: [ :err | problems add: 'ModernMorphic theme round-trip error: ' , err description ].
			((ThemeIcons classVarNamed: #Current)
				ifNil: [ false ]
				ifNotNil: [ :pack | pack class name = #MaterialSymbolsThemeIcons and: [ pack color = Color gray and: [ pack monochrome ] ] ])
				ifFalse: [ problems add: 'the monochrome Color gray MaterialSymbolsThemeIcons changed after ModernMorphic round-trip' ].
			((Smalltalk globals at: #NotoSansFonts ifAbsent: [ nil ]) ifNil: [ true ] ifNotNil: [ :fonts | fonts isDefault ])
				ifFalse: [ problems add: 'NotoSansFonts is no longer default after ModernMorphic round-trip' ].
			((Smalltalk globals at: #ModernMorphicOverrides ifAbsent: [ nil ])
				ifNil: [ #(  ) ]
				ifNotNil: [ :ov | ov touchedPackageNames ]) do: [ :pkgName |
				| copy |
				copy := MCWorkingCopy allWorkingCopies detect: [ :each | each packageName = pkgName ] ifNone: [ nil ].
				copy
					ifNil: [ problems add: 'no MCWorkingCopy for ' , pkgName ]
					ifNotNil: [ copy modified ifTrue: [ problems add: pkgName , ' is modified' ] ] ] ] ].

"2. the facades, in Smalltalk on any VM"
(#( 3 1 2 ) copy timSort: [ :a :b | a <= b ]) = #( 1 2 3 ) ifFalse: [ problems add: 'timSort: does not sort' ].
#( 3 1 2 ) copy timSortDescending = #( 3 2 1 ) ifFalse: [ problems add: 'timSortDescending does not sort' ].
(2.0 times: 3.0 plus: 1.0) = 7.0 ifFalse: [ problems add: 'Float>>times:plus: is not 7.0' ].
((Smalltalk globals at: #SimdCSV) rowsFrom: 'a,b' , String lf , '1,"x,y"') = #( #( 'a' 'b' ) #( '1' 'x,y' ) ) ifFalse: [
	problems add: 'SimdCSV rowsFrom: does not read' ].
"(PCRE2 has no Smalltalk engine: without its plugin it signals PCRE2Unavailable, and most of its tests skip)"
(Smalltalk globals at: #PCRE2) in: [ :pcre2 |
	pcre2 isAvailable
		ifTrue: [
			((pcre2 compile: '(\d+)') matchingRangesIn: 'a12b345') = { 2 to: 3. 5 to: 7 } ifFalse: [
				problems add: 'PCRE2 matchingRangesIn: does not match' ] ]
		ifFalse: [
			mode = 'native' ifTrue: [ problems add: 'PCRE2 finds no PCRE2Plugin' ].
			([ pcre2 compile: 'a'. false ] on: (Smalltalk globals at: #PCRE2Unavailable) do: [ :error | error return: true ])
				ifFalse: [ problems add: 'PCRE2 compile: without the plugin does not signal PCRE2Unavailable' ] ] ].
"(nor has Zstd: without its plugin, or without the AsyncJobsPlugin, it signals ZstdUnavailable)"
(Smalltalk globals at: #Zstd) in: [ :zstd |
	| bytes |
	"(300000 bytes: above maxSynchronousSize, 256 KiB, so that a VM with the plugins compresses them as jobs; the few bytes of the result decompress synchronously)"
	bytes := ((1 to: 300000) collect: [ :i | i \\ 7 ]) asByteArray.
	zstd isAvailable
		ifTrue: [
			(zstd decompress: (zstd compress: bytes) maxSize: bytes size) = bytes ifFalse: [
				problems add: 'Zstd decompress: of compress: does not answer the bytes' ] ]
		ifFalse: [
			mode = 'native' ifTrue: [ problems add: 'Zstd finds no ZstdPlugin or no AsyncJobsPlugin' ].
			([ zstd compress: bytes. false ] on: (Smalltalk globals at: #ZstdUnavailable) do: [ :error | error return: true ])
				ifFalse: [ problems add: 'Zstd compress: without the plugin does not signal ZstdUnavailable' ] ] ].
"(lazy sequences are plain Smalltalk)"
(((1 to: 1000000) lazy select: [ :x | x even ]) first: 3) asArray = #( 2 4 6 ) ifFalse: [
	problems add: 'a lazy select: first: 3 does not answer #( 2 4 6 )' ].
"(SQLite has no Smalltalk engine either: without its plugin it signals SQLiteUnavailable; the query has a timeout of 10 s,
 since a connection has none by default)"
(Smalltalk globals at: #SQLite) in: [ :sqlite |
	sqlite isAvailable
		ifTrue: [
			(sqlite open: ':memory:' do: [ :db |
				db timeout: 10 seconds.
				db valueOf: 'SELECT sqlite_version()' ]) = '3.54.1' ifFalse: [
					problems add: 'SQLite memory does not answer the version 3.54.1' ] ]
		ifFalse: [
			mode = 'native' ifTrue: [ problems add: 'SQLite finds no SQLitePlugin' ].
			([ sqlite memory. false ] on: (Smalltalk globals at: #SQLiteUnavailable) do: [ :error | error return: true ])
				ifFalse: [ problems add: 'SQLite memory without the plugin does not signal SQLiteUnavailable' ] ] ].
"(TreeSitter has no Smalltalk engine either: without its plugin it signals TSUnavailable, and its tests skip)"
(Smalltalk globals at: #TSPrimitives) in: [ :ts |
	ts isAvailable
		ifTrue: [
			((Smalltalk globals at: #TSLanguage) json parse: '{"a": 1}' namedOnly: true) root type = 'document' ifFalse: [
				problems add: 'TreeSitter json parse: did not return document root' ].
			((Smalltalk globals at: #TSLanguage) smalltalk parse: 'add: a to: b ^ a + b' namedOnly: true) root type = 'source_file' ifFalse: [
				problems add: 'TreeSitter smalltalk parse: did not return source_file root' ] ]
		ifFalse: [
			mode = 'native' ifTrue: [ problems add: 'TreeSitter finds no TreeSitterPlugin' ].
			([ (Smalltalk globals at: #TSLanguage) json. false ] on: (Smalltalk globals at: #TSUnavailable) do: [ :error | error return: true ])
				ifFalse: [ problems add: 'TreeSitter without the plugin does not signal TSUnavailable' ] ] ].

"(fzf.st fuzzy matcher is pure Smalltalk; FzfSpotter is loaded, opt-in via FzfSpotter installAsSpotter)"
(((Smalltalk globals at: #FzfMatcher) filter: #( 'OrderedCollection' 'Array' 'Dictionary' 'IdentityDictionary' ) query: 'idict') collect: #item) first = 'IdentityDictionary'
	ifFalse: [ problems add: 'FzfMatcher filter:query: did not rank IdentityDictionary first' ].
((Smalltalk globals at: #FzfSpotter) isInstalledAsSpotter)
	ifTrue: [ problems add: 'FzfSpotter is installed over stock Spotter by default' ].

"(ai.st Gemini Decisions API offline smoke: rubric + mock transport + calibrated yes/no answer)"
(Smalltalk globals at: #GeminiDecisionsClient ifAbsent: [ nil ]) ifNotNil: [ :clientClass |
	| transport client answer |
	transport := (Smalltalk globals at: #AIBlockHttpTransport)
		returningJson: '{"answers":{"q":{"type":"noul","noul":0.97,"confidence":0.97}},"usage":{"total_input_tokens":12,"total_output_tokens":0,"total_tokens":12}}'.
	client := (clientClass withApiKey: 'smoke-key')
		transport: transport;
		yourself.
	answer := client yesNo: 'Is this a smoke check?' on: 'smoke input'.
	(answer isYesNo and: [ (answer probability closeTo: 0.97) and: [ answer isYesAtThreshold: 0.9 ] ])
		ifFalse: [ problems add: 'GeminiDecisionsClient offline smoke did not return expected calibrated yes/no answer' ] ].

"(the Zinc adapter is loaded, not installed)"
(ZnNetworkingUtils default class name beginsWith: 'WebFetch') ifTrue: [ problems add: 'the Zinc adapter of WebFetch is installed' ].

"(mandatory co-bootstrapped llvm.st: LLVMCompiler installed, <llvmInlineSelf:> applied, LLVMOrcEngine resume defaults configured)"
(Smalltalk globals at: #LLVMCompiler ifAbsent: [ nil ])
	ifNil: [ problems add: 'no class LLVMCompiler' ]
	ifNotNil: [ :llvm |
		| anon cm elig compiled |
		llvm isInstalled ifFalse: [ problems add: 'LLVMCompiler is not installed' ].
		llvm aotAnnotatedMethods size >= 15 ifFalse: [
			problems add: 'LLVMCompiler aotAnnotatedMethods size is ' , llvm aotAnnotatedMethods size printString , ', expected >= 15' ].
		llvm inlineSelfAnnotatedMethods size >= 1 ifFalse: [
			problems add: 'LLVMCompiler inlineSelfAnnotatedMethods size is ' , llvm inlineSelfAnnotatedMethods size printString , ', expected >= 1' ].
		(Smalltalk globals at: #FzfAlgorithm ifAbsent: [ nil ]) ifNotNil: [ :fzfAlgo |
			| scoreMethod |
			scoreMethod := fzfAlgo
				compiledMethodAt: #calculateScore:pattern:start:end:caseSensitive:normalize:withPositions:
				ifAbsent: [ nil ].
			scoreMethod
				ifNil: [ problems add: 'no FzfAlgorithm>>#calculateScore:pattern:start:end:caseSensitive:normalize:withPositions:' ]
				ifNotNil: [
					((scoreMethod messages includes: #lowercaseCodePoint:) or: [ scoreMethod literals includes: #lowercaseCodePoint: ]) ifTrue: [
						problems add: 'FzfAlgorithm>>#calculateScore:... was not transformed by LLVMInlineSelfPlugin' ] ] ].
		anon := Object newAnonymousSubclass.
		anon compile: 'smokeSum: n | s | s := 0. 1 to: n do: [ :i | s := s + i ]. ^ s'.
		cm := anon >> #smokeSum:.
		elig := llvm aotEligibilityFor: cm.
		elig isEligible ifFalse: [ problems add: 'LLVMCompiler aotEligibilityFor: pure-Smalltalk helper is not eligible' ].
		compiled := llvm
			compile: 'smokeSumTo: n acc: a <llvmTailRecursive> ^ n <= 0 ifTrue: [ a ] ifFalse: [ self smokeSumTo: n - 1 acc: a + n ]'
			in: Object.
		(compiled isCompiledMethod and: [ (compiled valueWithReceiver: Object new arguments: #( 10 0 )) = 55 ])
			ifFalse: [ problems add: 'LLVMCompiler compile:in: did not execute tail-recursive method cleanly' ] ].

(Smalltalk globals at: #LLVMOrcEngine ifAbsent: [ nil ])
	ifNil: [ problems add: 'no class LLVMOrcEngine' ]
	ifNotNil: [ :orcClass |
		| orc report orcEnvDisabled orcEnvEnabled |
		orc := orcClass default.
		orc isAutoStartOnResumeEnabled ifTrue: [
			problems add: 'LLVMOrcEngine default isAutoStartOnResumeEnabled is true' ].
		orc isAutoStartIdleOnResumeEnabled ifTrue: [
			problems add: 'LLVMOrcEngine default isAutoStartIdleOnResumeEnabled is true' ].
		report := orc statusReport.
		(report isString and: [ report notEmpty ]) ifFalse: [
			problems add: 'LLVMOrcEngine default statusReport did not answer a non-empty String' ].
		orcEnvDisabled := #( '0' 'false' 'off' 'no' ) includes: (environment at: 'PHARO_LLVM_ORC' ifAbsent: [ '' ]) trimBoth asLowercase.
		"(the plugin starts only when the environment asks for it)"
		orcEnvEnabled := (environment at: 'PHARO_LLVM_ORC' ifAbsent: [ '' ]) = '1' or: [
			orcEnvDisabled not and: [ (environment at: 'PHARO_LLVM_ORC_IDLE' ifAbsent: [ '' ]) = '1' ] ].
		orc isAvailable ifTrue: [
			orc isEnabled = orcEnvEnabled ifFalse: [
				problems add: 'LLVMOrcEngine default isEnabled is ' , orc isEnabled printString , ' on startup' ].
			(orcEnvEnabled or: [ orc installedMethods isEmpty ]) ifFalse: [
				problems add: 'LLVMOrcEngine default has ' , orc installedMethods size printString , ' compiled methods on startup' ] ] ].

"3. the tests"
suites := #( 'RTree-Tests' 'TimSort-Smalltalk-Tests' 'VM-Plugins-Primitives-Tests' 'VM-Plugins-Primitives-Overrides-Tests' 'SimdCSV-Tests' 'PCRE2-Tests' 'SQLite-Tests' 'TreeSitter-Tests'
	'WebFetch-Tests' 'WebFetch-Zinc-Tests' 'Zstd-Tests' 'Lazy-Tests' 'Lazy-SQLite-Tests' 'Lazy-SimdCSV-Tests' 'Lazy-PCRE2-Tests'
	'Lazy-WebFetch-Tests' 'CMark-Tests' 'CMark-Roassal-Tests' 'CMark-Calypso-Tests' 'Delimcc-Tests' 'Delimcc-Continuation-Tests' 'ContinuationTest'
	'MaterialSymbols-Tests' 'MaterialSymbols-Protocols-Tests' 'Bluecurve-Tests' 'FontsST-Noto-Tests' 'FontsST-Luxi-Tests'
	'ModernMorphic-Tests' 'ModernMorphic-GTK-Tests' 'ModernMorphic-Material3-Tests' 'ModernMorphic-Nord-Tests' 'ModernMorphic-Catppuccin-Tests' 'ModernMorphic-Bluecurve-Tests' 'Fzf-Tests'
	'AI-Core-Tests' 'AI-Gemini-Decisions-Tests' 'AI-Gemini-Decisions-UI-Tests'
	'LLVM-Compiler-Tests' 'LLVM-Orc-Tests' 'LLVM-VMBackend-Tests' 'LLVM-Spec-Tests' ).
mode = 'native' ifTrue: [
	suites := suites , #( 'SimdJSON-Tests' 'TimSort-FFI-Tests' 'LibGLib-Tests' 'LibPangoCairo-Tests'
		'LibPoppler-Roassal-Tests' ) ].
"(the groups of CMark, TreeSitter, MaterialIcons, Fonts, ModernMorphic, Fzf, AI and LLVM that load.st was given may leave out their tests: the package of tests, and
 the variable whose groups lack its group)"
optional := Dictionary new.
#( #( 'BATTERIES_TREESITTER_GROUPS' 'tests' 'TreeSitter-Tests' )
	#( 'BATTERIES_CMARK_GROUPS' 'CalypsoTests' 'CMark-Calypso-Tests' )
	#( 'BATTERIES_MATERIALICONS_GROUPS' 'SymbolsTests' 'MaterialSymbols-Tests' )
	#( 'BATTERIES_MATERIALICONS_GROUPS' 'SymbolsProtocolsTests' 'MaterialSymbols-Protocols-Tests' )
	#( 'BATTERIES_FONTS_GROUPS' 'NotoTests' 'FontsST-Noto-Tests' )
	#( 'BATTERIES_MODERNMORPHIC_GROUPS' 'Tests' 'ModernMorphic-Tests' )
	#( 'BATTERIES_MODERNMORPHIC_GROUPS' 'GTKTests' 'ModernMorphic-GTK-Tests' )
	#( 'BATTERIES_MODERNMORPHIC_GROUPS' 'Material3Tests' 'ModernMorphic-Material3-Tests' )
	#( 'BATTERIES_MODERNMORPHIC_GROUPS' 'NordTests' 'ModernMorphic-Nord-Tests' )
	#( 'BATTERIES_MODERNMORPHIC_GROUPS' 'CatppuccinTests' 'ModernMorphic-Catppuccin-Tests' )
	#( 'BATTERIES_FZF_GROUPS' 'Tests' 'Fzf-Tests' )
	#( 'BATTERIES_AI_GROUPS' 'Tests' 'AI-Core-Tests' )
	#( 'BATTERIES_AI_GROUPS' 'Tests' 'AI-Gemini-Decisions-Tests' )
	#( 'BATTERIES_AI_GROUPS' 'Tests' 'AI-Gemini-Decisions-UI-Tests' )
	#( 'BATTERIES_LLVM_GROUPS' 'Tests' 'LLVM-Compiler-Tests' )
	#( 'BATTERIES_LLVM_GROUPS' 'Tests' 'LLVM-Orc-Tests' )
	#( 'BATTERIES_LLVM_GROUPS' 'Tests' 'LLVM-VMBackend-Tests' ) ) do: [ :each |
		| groups |
		groups := (environment at: each first ifAbsent: [ '' ]) substrings: ' '.
		(groups notEmpty and: [ (groups includes: each second) not and: [ (groups includes: 'default') not ] ])
			ifTrue: [ optional at: each third put: each first ] ].
((environment at: 'BATTERIES_LLVM_GROUPS' ifAbsent: [ '' ]) substrings: ' ') in: [ :llvmGroups |
	(llvmGroups notEmpty and: [ (llvmGroups includes: 'SpecTests') not ])
		ifTrue: [ optional at: 'LLVM-Spec-Tests' put: 'BATTERIES_LLVM_GROUPS' ] ].
#( #( 'BATTERIES_MATERIALICONS_GROUPS' 'BluecurveTests' 'Bluecurve-Tests' )
	#( 'BATTERIES_FONTS_GROUPS' 'LuxiTests' 'FontsST-Luxi-Tests' )
	#( 'BATTERIES_MODERNMORPHIC_GROUPS' 'BluecurveTests' 'ModernMorphic-Bluecurve-Tests' ) ) do: [ :each |
		| groups |
		"(not in the group default of their projects)"
		groups := (environment at: each first ifAbsent: [ '' ]) substrings: ' '.
		(groups notEmpty and: [ (groups includes: each second) not ]) ifTrue: [ optional at: each third put: each first ] ].
run := passed := skipped := failed := errors := 0.
suites do: [ :packageName |
	| package classes suite result ms |
	"(a package, or a class of tests)"
	package := PackageOrganizer default packageNamed: packageName ifAbsent: [ nil ].
	classes := package
		ifNil: [ (Smalltalk globals at: packageName asSymbol ifAbsent: [ nil ]) ifNotNil: [ :class | { class } ] ]
		ifNotNil: [ package definedClasses ].
	classes
		ifNil: [
			(optional includesKey: packageName)
				ifTrue: [ line value: 'Batteries smoke: ' , packageName , ' not loaded (' , (optional at: packageName) , ')' ]
				ifFalse: [ problems add: 'no package ' , packageName ] ]
		ifNotNil: [
			suite := TestSuite named: packageName.
			(classes select: [ :each | (each inheritsFrom: TestCase) and: [ each isAbstract not ] ])
				do: [ :each | suite addTests: each buildSuite tests ].
			ms := Time millisecondsToRun: [
				packageName = 'CMark-Calypso-Tests'
					ifFalse: [ result := suite run ]
					ifTrue: [ "its tests run in the UI process, and wait for it"
						uiDone signal.
						result := suite run.
						holdUI value ] ].
			line value: 'Batteries smoke: ' , packageName , ' run ' , result runCount printString , ' passed '
				, result passedCount printString , ' skipped ' , result skippedCount printString , ' failed '
				, result failureCount printString , ' errors ' , result errorCount printString , ' ('
				, (ms // 1000) printString , ' s)'.
			"(each failure and error with its message, from running the test once more: or that it passed then)"
			(result failures asArray , result errors asArray) do: [ :each |
				| kind message |
				kind := (result failures includes: each) ifTrue: [ 'failure ' ] ifFalse: [ 'error ' ].
				message := [ each runCase. 'passed when run again' ]
					on: TestFailure , Error
					do: [ :exception | exception class name , ': ' , (exception messageText ifNil: [ '' ]) asString ].
				problems add: kind , each printString , ' (' , message , ')' ].
			(mode = 'native' and: [ result runCount = 0 ]) ifTrue: [
				problems add: packageName , ' ran no test (' , result skippedCount printString , ' skipped)' ].
			run := run + result runCount.
			passed := passed + result passedCount.
			skipped := skipped + result skippedCount.
			failed := failed + result failureCount.
			errors := errors + result errorCount ] ] ]
	on: Error
	do: [ :error | problems add: 'error in smoke.st ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString ].

uiDone signal.
problems do: [ :each | line value: 'Batteries smoke: ' , each ].
ok := problems isEmpty.
line value: 'Batteries smoke ' , mode , ' classes ' , classes size printString , ' tests ' , run printString , ' passed '
	, passed printString , ' skipped ' , skipped printString , ' failed ' , failed printString , ' errors '
	, errors printString , (ok ifTrue: [ ' ok' ] ifFalse: [ ' FAILED' ]).
ok ifTrue: [ Smalltalk exitSuccess ] ifFalse: [ Smalltalk exitFailure ]
