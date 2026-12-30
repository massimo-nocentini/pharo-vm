"load.st - load the batteries into a stock Pharo 15 image (docs/Batteries.md)

	BATTERIES_HOME=packaging/batteries \
	pharo --headless X.image --no-default-preferences st --save --quit packaging/batteries/load.st

(build.sh runs it on a copy of the image, then smoke.st on the image saved.)  The projects, in this order:

	LLVM                 github://massimo-nocentini/llvm.st:master/src           default Spec SpecTests (Core, Tests, and LLVM-Spec X-Ray UI),
	                     then LLVMCompiler install.
	RoassalMN            github://massimo-nocentini/Roassal:Pharo15/src          Full   (Roassal and RTree of the forks)
	VMPluginsPrimitives  github://massimo-nocentini/vm-plugins-primitives.st:master/src  default Overrides OverridesTests Async
	SimdJSON             github://massimo-nocentini/simdjson.st:master/src       default (NeoJSON of svenvc too)
	SimdUTF              github://massimo-nocentini/simdutf.st:master/src        default
	SimdCSV              github://massimo-nocentini/simdcsv.st:master/src        default
	TimSort              github://massimo-nocentini/timsort.st:master/src        default
	PCRE2                github://massimo-nocentini/pcre2.st:master/src          default (Core and Tests)
	SQLite               github://massimo-nocentini/sqlite.st:master/src         default (Core and Tests)
	TreeSitter           github://massimo-nocentini/treesitter.st:master/src     default (core, search, spec, tests)
	WebFetch             github://massimo-nocentini/web-fetch.st:master/src      default Zinc ZincTests WebSocket
	Zstd                 github://massimo-nocentini/zstd.st:master/src           default (Core and Tests)
	Lazy                 github://massimo-nocentini/lazy.st:master/src           default SQLite SimdCSV PCRE2 WebFetch
	LibPangoCairo        github://massimo-nocentini/libpangocairo.st:master/src  default
	LibPoppler           github://massimo-nocentini/libpoppler.st:master/src     default
	CMark                github://massimo-nocentini/cmark-gfm.st:master/src      default (CMark-Roassal on the fork)
	ContainersEssentials github://massimo-nocentini/Containers-Essentials:master default (Containers-Array2D of pharo-containers too)
	ContainersCategory   github://massimo-nocentini/Containers-Category:master/src default
	Delimcc              github://massimo-nocentini/delimcc.st:master            default (FileTree, at the root of the repository)
	MaterialIcons        github://massimo-nocentini/material-icons.st:master/src SymbolsThemePack SymbolsTests
	                     SymbolsProtocols SymbolsProtocolsTests (default: UI theme pack + 150 protocol symbols, without full 3944 catalog)
	                     BluecurveThemePack BluecurveTests (the full-colour icons of the Bluecurve theme),
	                     then MaterialSymbolsThemeIcons installColor: Color gray monochrome: true.
	FontsST              github://massimo-nocentini/fonts.st:master/src          Noto NotoTests (Noto Sans, Noto Serif, Noto Sans Mono, Noto Sans Display, Noto Sans Symbols and Tests)
	                     Luxi LuxiTests (Luxi Sans, the UI font of the Bluecurve theme, Luxi Serif and Luxi Mono),
	                     then NotoSansFonts useAsDefault.
	ModernMorphic        github://massimo-nocentini/modern-morphic.st:master/src default (Core, Overrides, GTK, Material3, Nord, Catppuccin and Tests)
	                     Bluecurve BluecurveTests, then ModernMorphic installLight.
	Fzf                  github://massimo-nocentini/fzf.st:master/src            default (Core, Spotter and Tests)
	AI                   github://massimo-nocentini/ai.st:master/src             default (Core, Gemini-Decisions, Gemini-Decisions-UI and Tests)

LLVM comes first: BaselineOfLLVM has zero external dependencies, and installing LLVMCompiler right after it means every
subsequent Batteries project (RoassalMN, RTree, SimdCSV, ModernMorphic, Fzf, ...) is compiled natively through
LLVMCompiler (<llvmInlineSelf:>, <llvmTailRecursive>, <llvmAot*>, <llvmJit*>) from birth.  Roassal comes next: Pharo 15
ships Roassal and RTree, which the forks replace, and the Roassal packages of
LibPangoCairo and LibPoppler then build on the fork.  LibPangoCairo comes before LibPoppler, whose baseline
needs its GLib group: once loaded, every project is locked to the repository it came from, so that the
reference of BaselineOfLibPoppler to github://massimo-nocentini/libpangocairo.st:master/src is honoured from
there.  Zstd and Lazy come right after WebFetch: Zstd needs the AsyncJobs of the group Async of VMPluginsPrimitives
(loaded with it above, so that the reference of BaselineOfZstd to vm-plugins-primitives.st is the locked one), and the
packages of Lazy for SQLite, SimdCSV, PCRE2 and WebFetch build on those projects, which BaselineOfLazy does not name.
CMark comes next: its renderer uses only the Roassal API of the stock images, and draws on the fork here.
ContainersEssentials and ContainersCategory, which Delimcc needs, come before it for the same reason as LibPangoCairo:
BaselineOfContainersEssentials names RoassalMN, VMPluginsPrimitives, LibPangoCairo and LibPoppler by the repositories
above, which their locks hold (so a BATTERIES_<KEY> repository is the one they get, and Roassal is loaded once, by
BaselineOfRoassalMN: nothing loads BaselineOfRoassal).  MaterialIcons comes next, with its pack of Pharo's UI icons
(375 mapped keys in MaterialSymbolsThemeIconsArt), the 150 symbols of the common method protocols in the browsers
(MaterialProtocolSymbols + MaterialProtocolSymbolsArt) and their tests — without the full 3944-symbol catalog
(SymbolsRoundedSmall), their 192-pixel masters, Material Icons Rounded, or the filled symbols — and the expression
after it makes the pack the icons of the UI, every key in gray,
the status keys of tests, errors and warnings too (monochrome): the image is saved with it (and BluecurveThemeIcons loaded for
ModernBluecurveTheme).  FontsST
comes next, with Google Noto (`Noto Sans` for the UI, `Noto Sans Mono` for code, plus `Noto Serif`,
`Noto Sans Display` and `Noto Sans Symbols`, SIL Open Font License 1.1 with no Reserved Font Name),
embedded in the image, its tests (`FontsST-Noto-Tests`), and `Luxi` (`Luxi Sans`, `Luxi Serif`, `Luxi Mono` and `FontsST-Luxi-Tests`);
the expression after it makes Noto the standard fonts:
the UI in Noto Sans, code in Noto Sans Mono, at the point sizes of the stock image.  ModernMorphic comes last (after FontsST, whose lock its
baseline honours), with ModernLightTheme (neutral Gray UI palette + monochrome Color gray Material Symbols), ModernDarkTheme,
ModernAdwaitaLightTheme (GTK4 / Libadwaita Light), ModernMaterial3LightTheme (Google Material 3 Light),
ModernNordDarkTheme / ModernNordLightTheme, ModernCatppuccinLatteTheme..MochaTheme, and ModernBluecurveTheme (Red Hat Bluecurve,
GPL-3.0-or-later as its icons, using BluecurveThemeIcons and Luxi Sans + Noto Sans Mono), Athens-Cairo FFI
vector stamps and SHA-256 guarded HiDPI overrides; the expression after it makes ModernLightTheme the active theme of the UI, with
monochrome Color gray MaterialSymbolsThemeIcons and Noto Sans / Noto Sans Mono (NotoSansFonts).

After the projects, the package PharoBatteries-Welcome of welcome/ is installed, with the text welcome/welcome.md: the
page that the image shows the first time that it is opened with a display (PharoBatteriesWelcome).

WebFetch is loaded with its Zinc adapter, which is not installed: WebFetchZinc install does that; and with
WebFetch-WebSocket, the WebSocket clients of the WebSocketPlugin (WebFetchWebSocket), without its tests.

Environment:
	BATTERIES_HOME           the directory of this script, which the script cannot find by itself
	BATTERIES_<KEY>          the repository of a project instead of the one above, any Metacello repository
	                         (github://..., gitlocal://..., tonel:///<checkout>/src for a local checkout); the keys
	                         are LLVM, ROASSAL, VMPLUGINSPRIMITIVES, SIMDJSON, SIMDUTF, SIMDCSV, TIMSORT, PCRE2, SQLITE, TREESITTER, WEBFETCH, ZSTD, LAZY, LIBPANGOCAIRO,
	                         LIBPOPPLER, CMARK, CONTAINERSESSENTIALS, CONTAINERSCATEGORY, DELIMCC, MATERIALICONS,
	                         FONTS, MODERNMORPHIC, FZF, AI
	BATTERIES_<KEY>_GROUPS   its groups, separated by blanks, instead of the ones above
	BATTERIES_ICEBERG_REMOTE the protocol of the clones of github:// repositories, httpsUrl by default (no SSH key
	                         needed) or scpUrl

Pharo ships BaselineOfRoassal and the Roassal and RTree packages, which Monticello counts as modified: Metacello
asks whether to load the new versions over them (MCMergeOrLoadWarning), and the answer is Load (a plain resume
would keep the methods of the image).  Any other warning is printed and resumed.  Any error stops the script with
exit status 1, before the image is saved.  After the load: the fork's RTree must be there (RTNaryTreeCollection,
and no RTree package left modified), the icons of the UI must be MaterialSymbolsThemeIcons in monochrome Color gray, the standard fonts
Noto Sans and Noto Sans Mono (NotoSansFonts isDefault), the UI theme ModernLightTheme (with no core Pharo package left
modified), LGitLibrary>>#initializeStructures must be the
override of VM-Plugins-Primitives-Overrides-LibGit (VMPluginsPrimitives' group Overrides: the layouts of the LGit
structures computed again when the image starts under another libgit2 than the one it was built on, docs/CairoStack.md),
no load may leave a new Undeclared variable, and one line per repository gives what was loaded:

	Batteries project <name> <repository> groups <groups>
	Batteries repository <name> <remote> <branch> <commit>     (the clones of Iceberg: github:// repositories)
	Batteries loaded <n> projects on Pharo <version> ok"

| environment out lineEnd line fail home projects remoteType remoteTypeBefore providerBefore repositoriesBefore
  undeclaredBefore newUndeclared warnings loaded |
environment := OSEnvironment current.
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
line := [ :string | out nextPutAll: string; nextPutAll: lineEnd; flush ].
fail := [ :message |
	line value: 'Batteries FAILED: ' , message.
	Smalltalk exitFailure ].

home := ((environment at: 'BATTERIES_HOME' ifAbsent: [ '' ]) trimBoth
	ifEmpty: [ fail value: 'BATTERIES_HOME, the directory of load.st, is not set' ]) asFileReference / 'welcome'.
(home / 'welcome.md') exists ifFalse: [ fail value: 'no welcome.md in ' , home pathString ].

"{ key. baseline. default repository. default groups [. post-load expression] }"
projects := {
	{ 'LLVM'. 'LLVM'. 'github://massimo-nocentini/llvm.st:master/src'. #( 'default' 'Spec' 'SpecTests' ). 'Smalltalk globals at: #LLVMCompiler ifPresent: [ :c | c install ].' }.
	{ 'ROASSAL'. 'RoassalMN'. 'github://massimo-nocentini/Roassal:Pharo15/src'. #( 'Full' ) }.
	{ 'VMPLUGINSPRIMITIVES'. 'VMPluginsPrimitives'. 'github://massimo-nocentini/vm-plugins-primitives.st:master/src'. #( 'default' 'Overrides' 'OverridesTests' 'Async' ) }.
	{ 'SIMDJSON'. 'SimdJSON'. 'github://massimo-nocentini/simdjson.st:master/src'. #( 'default' ) }.
	{ 'SIMDUTF'. 'SimdUTF'. 'github://massimo-nocentini/simdutf.st:master/src'. #( 'default' ) }.
	{ 'SIMDCSV'. 'SimdCSV'. 'github://massimo-nocentini/simdcsv.st:master/src'. #( 'default' ) }.
	{ 'TIMSORT'. 'TimSort'. 'github://massimo-nocentini/timsort.st:master/src'. #( 'default' ) }.
	{ 'PCRE2'. 'PCRE2'. 'github://massimo-nocentini/pcre2.st:master/src'. #( 'default' ) }.
	{ 'SQLITE'. 'SQLite'. 'github://massimo-nocentini/sqlite.st:master/src'. #( 'default' ) }.
	{ 'TREESITTER'. 'TreeSitter'. 'github://massimo-nocentini/treesitter.st:master/src'. #( 'default' ) }.
	{ 'WEBFETCH'. 'WebFetch'. 'github://massimo-nocentini/web-fetch.st:master/src'. #( 'default' 'Zinc' 'ZincTests' 'WebSocket' ) }.
	{ 'ZSTD'. 'Zstd'. 'github://massimo-nocentini/zstd.st:master/src'. #( 'default' ) }.
	{ 'LAZY'. 'Lazy'. 'github://massimo-nocentini/lazy.st:master/src'. #( 'default' 'SQLite' 'SimdCSV' 'PCRE2' 'WebFetch' ) }.
	{ 'LIBPANGOCAIRO'. 'LibPangoCairo'. 'github://massimo-nocentini/libpangocairo.st:master/src'. #( 'default' ) }.
	{ 'LIBPOPPLER'. 'LibPoppler'. 'github://massimo-nocentini/libpoppler.st:master/src'. #( 'default' ) }.
	{ 'CMARK'. 'CMark'. 'github://massimo-nocentini/cmark-gfm.st:master/src'. #( 'default' ) }.
	{ 'CONTAINERSESSENTIALS'. 'ContainersEssentials'. 'github://massimo-nocentini/Containers-Essentials:master'. #( 'default' ) }.
	{ 'CONTAINERSCATEGORY'. 'ContainersCategory'. 'github://massimo-nocentini/Containers-Category:master/src'. #( 'default' ) }.
	{ 'DELIMCC'. 'Delimcc'. 'github://massimo-nocentini/delimcc.st:master'. #( 'default' ) }.
	{ 'MATERIALICONS'. 'MaterialIcons'. 'github://massimo-nocentini/material-icons.st:master/src'.
		#( 'SymbolsThemePack' 'SymbolsTests' 'SymbolsProtocols' 'SymbolsProtocolsTests' 'BluecurveThemePack' 'BluecurveTests' ). 'MaterialSymbolsThemeIcons installColor: Color gray monochrome: true.' }.
	{ 'FONTS'. 'FontsST'. 'github://massimo-nocentini/fonts.st:master/src'. #( 'Noto' 'NotoTests' 'Luxi' 'LuxiTests' ). 'Smalltalk globals at: #NotoSansFonts ifPresent: [ :fonts | fonts useAsDefault ].' }.
	{ 'MODERNMORPHIC'. 'ModernMorphic'. 'github://massimo-nocentini/modern-morphic.st:master/src'. #( 'default' 'Bluecurve' 'BluecurveTests' ). 'Smalltalk globals at: #ModernMorphic ifPresent: [ :mm | mm installLight. ModernCairoStamps flushCache ].' }.
	{ 'FZF'. 'Fzf'. 'github://massimo-nocentini/fzf.st:master/src'. #( 'default' ) }.
	{ 'AI'. 'AI'. 'github://massimo-nocentini/ai.st:master/src'. #( 'default' ) } }.
"{ key. baseline. repository. groups. the expression evaluated after the load, or nil. whether BATTERIES_<KEY> gave the repository }"
projects := projects collect: [ :each |
	| key repository groups |
	key := each first.
	repository := (environment at: 'BATTERIES_' , key ifAbsent: [ '' ]) trimBoth ifEmpty: [ each third ].
	groups := ((environment at: 'BATTERIES_' , key , '_GROUPS' ifAbsent: [ '' ]) substrings: ' ') asArray
		ifEmpty: [ each fourth ].
	{ key. each second. repository. groups. each size >= 5 ifTrue: [ each fifth ] ifFalse: [ nil ]. repository ~= each third } ].

remoteType := ((environment at: 'BATTERIES_ICEBERG_REMOTE' ifAbsent: [ '' ]) trimBoth ifEmpty: [ 'httpsUrl' ]) asSymbol.
remoteTypeBefore := Iceberg remoteTypeSelector.
providerBefore := IceCredentialsProvider providerType.
Iceberg remoteTypeSelector: remoteType.
"(GitHub answers 401 for a repository that does not exist, or not yet: an error, not a prompt that waits forever)"
IceCredentialsProvider providerType: IceNonInteractiveCredentialsProvider.
line value: 'Batteries: ' , SystemVersion current printString , ', clones by ' , remoteType.

repositoriesBefore := IceRepository registry copy.
undeclaredBefore := Undeclared keys asSet.
warnings := 0.
[
projects do: [ :project |
	| started |
	started := Time millisecondClockValue.
	line value: 'Batteries: loading ' , project second , ' ' , project fourth printString , ' from ' , project third.
	"(the baseline of an earlier project may have loaded this one from its default repository, as RoassalMN does
	VMPluginsPrimitives: Metacello would keep that baseline over the one of the repository of BATTERIES_<KEY>)"
	project sixth ifTrue: [ Metacello new baseline: project second; repository: project third; get ].
	[ Metacello new
		baseline: project second;
		repository: project third;
		onConflictUseIncoming;
		onUpgrade: [ :ex | ex useIncoming ];
		onLock: [ :ex | ex honor ];
		onWarning: [ :warning |
			(warning isKindOf: MCMergeOrLoadWarning)
				ifTrue: [ warning load ]
				ifFalse: [
					warnings := warnings + 1.
					line value: 'Batteries: warning ' , warning class name , ': ' , (warning messageText ifNil: [ '' ]) asString.
					warning resume ] ];
		load: project fourth ]
		on: Warning
		do: [ :warning |
			warnings := warnings + 1.
			line value: 'Batteries: warning ' , warning class name , ': ' , (warning messageText ifNil: [ '' ]) asString.
			warning resume ].
	"(a lock alone does not do: Metacello skips a locked project that is not loaded yet)"
	Metacello new
		baseline: project second;
		repository: project third;
		lock.
	"(compiled now: its classes are there only after the load)"
	project fifth ifNotNil: [ :expression |
		line value: 'Batteries: evaluating ' , expression.
		Smalltalk compiler evaluate: expression ].
	line value: 'Batteries: loaded ' , project second , ' in '
		, ((Time millisecondClockValue - started) // 1000) printString , ' s' ] ]
	on: Error
	do: [ :error |
		line value: 'Batteries FAILED: ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString.
		error signalerContext ifNotNil: [ :context |
			(context stack first: (context stack size min: 25)) do: [ :each | line value: '    ' , each printString ] ].
		Smalltalk exitFailure ].

"The page of the first opening (a snapshot, as prepare-web-image.st installs OSWindow-Web)"
[
(TonelReader on: home fileName: 'PharoBatteries-Welcome') snapshot install.
(Smalltalk at: #PharoBatteriesWelcome) install: (home / 'welcome.md') contents.
line value: 'Batteries: installed PharoBatteries-Welcome' ]
	on: Error
	do: [ :error | fail value: 'PharoBatteries-Welcome: ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString ].

"LLVM co-bootstrap: verify LLVMCompiler is installed, deterministically recompile annotated methods, and configure LLVMOrcEngine (inert on stock/Wasm/zero-LLVM VMs; on LLVMOrcPlugin-enabled VMs it does not start by itself: enableAutoStartOnResume or PHARO_LLVM_ORC_IDLE=1 opt in)"
[
	| llvm orc summary |
	llvm := Smalltalk globals at: #LLVMCompiler ifAbsent: [ fail value: 'LLVMCompiler is not loaded' ].
	llvm isInstalled ifFalse: [ fail value: 'LLVMCompiler is not installed' ].
	llvm recompileAnnotatedMethods.
	summary := llvm coBootstrapSummary.
	line value: 'Batteries: LLVM co-bootstrap installed=' , (summary at: #compilerInstalled) printString
		, ' aot=' , (summary at: #aotMethodCount) printString
		, ' jit=' , (summary at: #jitMethodCount) printString
		, ' inlineSelf=' , (summary at: #inlineSelfMethodCount) printString
		, ' tailRecursive=' , (summary at: #tailRecursiveMethodCount) printString.
	orc := Smalltalk globals at: #LLVMOrcEngine ifAbsent: [ fail value: 'LLVMOrcEngine is not loaded' ].
	orc default configureCoBootstrappedDefaults.
	(orc default isAutoStartOnResumeEnabled or: [ orc default isAutoStartIdleOnResumeEnabled ])
		ifTrue: [ fail value: 'LLVMOrcEngine default starts by itself after configureCoBootstrappedDefaults' ].
	line value: 'Batteries: LLVMOrcEngine autoStartOnResume=' , orc default isAutoStartOnResumeEnabled printString
		, ' autoStartIdleOnResume=' , orc default isAutoStartIdleOnResumeEnabled printString ]
	on: Error
	do: [ :error | fail value: 'LLVM co-bootstrap: ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString ].

"The fork's RTree: its classes, and no RTree package left modified (the stock methods kept)"
#( #RTNaryTreeCollection #RTPackedTreeCollection #RTGridCollection #RTLooseQuadtreeCollection ) do: [ :name |
	(Smalltalk globals includesKey: name) ifFalse: [ fail value: 'no ' , name , ': the RTree of the fork is not loaded' ] ].
(MCWorkingCopy allWorkingCopies select: [ :copy |
	(copy packageName beginsWith: 'RTree') or: [ copy packageName beginsWith: 'Roassal' ] ])
		do: [ :copy | copy modified ifTrue: [ fail value: copy packageName , ' is modified after the load' ] ].

"BEGIN libgit2 layouts.  The override of LGitLibrary>>#initializeStructures (VM-Plugins-Primitives-Overrides-LibGit of
 VMPluginsPrimitives, in its group Overrides, Pharo 13 to 15): the image is built on a VM whose libgit2 is 1.4 and runs on
 VMs whose libgit2 is 1.9, and without it its LGit structures keep the layouts of 1.4 (a 408-byte LGitCloneOptions,
 into which git_clone_options_init of 1.9 writes 416 bytes: the first https clone aborts the VM in free())"
(LGitLibrary >> #initializeStructures) package name = 'VM-Plugins-Primitives-Overrides-LibGit'
	ifFalse: [ fail value: 'LGitLibrary>>#initializeStructures is not the one of VM-Plugins-Primitives-Overrides-LibGit (the group Overrides of VMPluginsPrimitives)' ].
line value: 'Batteries: LGitLibrary>>#initializeStructures of VM-Plugins-Primitives-Overrides-LibGit, layouts of libgit2 '
	, ((Smalltalk at: #VMPrimitiveLibGitOverrides) structuresVersion ifNil: [ 'none (no libgit2)' ] ifNotNil: [ :version | '.' join: (version collect: [ :each | each printString ]) ]).
"END libgit2 layouts"

"The icons of the UI: Material Symbols, in monochrome Color gray (ThemeIcons current would load the default pack when none is)"
((ThemeIcons classVarNamed: #Current)
	ifNil: [ false ]
	ifNotNil: [ :pack | pack class name = #MaterialSymbolsThemeIcons and: [ pack color = Color gray and: [ pack monochrome ] ] ])
	ifFalse: [ fail value: 'the icons of the UI are not monochrome Color gray MaterialSymbolsThemeIcons' ].

"The standard fonts: Noto Sans (for the UI) and Noto Sans Mono (for code), embedded (so they need no file at the next start)"
((Smalltalk globals at: #NotoSansFonts ifAbsent: [ nil ]) ifNil: [ false ] ifNotNil: [ :fonts | fonts isDefault ])
	ifFalse: [ fail value: 'the standard fonts are not Noto Sans and Noto Sans Mono' ].

"The UI theme: ModernLightTheme (neutral Gray UI palette + monochrome gray Material Symbols) of modern-morphic.st, with its guarded overrides consistent, stamp cache flushed before snapshot, and zero touched core Pharo packages marked modified"
UITheme current class name = #ModernLightTheme
	ifFalse: [ fail value: 'the UI theme is not ModernLightTheme: ' , UITheme current class name ].
((Smalltalk globals at: #ModernMorphic ifAbsent: [ nil ]) ifNil: [ #( 'no ModernMorphic' ) ] ifNotNil: [ :mm | mm verify ])
	ifNotEmpty: [ :problems | fail value: 'ModernMorphic verify: ' , ('; ' join: problems) ].
(Smalltalk globals at: #ModernCairoStamps ifAbsent: [ nil ]) ifNotNil: [ :stamps |
	stamps flushCache.
	stamps cacheSize = 0 ifFalse: [ fail value: 'ModernCairoStamps cache not empty before save' ] ].
((Smalltalk globals at: #ModernMorphicOverrides ifAbsent: [ nil ])
	ifNil: [ #(  ) ]
	ifNotNil: [ :ov | ov touchedPackageNames ]) in: [ :pkgNames |
		pkgNames isEmpty ifTrue: [ fail value: 'ModernMorphicOverrides touchedPackageNames is empty' ].
		pkgNames do: [ :pkgName |
			| copy |
			copy := MCWorkingCopy allWorkingCopies detect: [ :each | each packageName = pkgName ] ifNone: [ nil ].
			copy
				ifNil: [ fail value: 'no MCWorkingCopy for core package ' , pkgName ]
				ifNotNil: [ copy modified ifTrue: [ fail value: pkgName , ' is modified after ModernMorphic install' ] ] ] ].

"Three are known, and only printed: classes of Pharo 12 that Pharo 15 has no more, in the fork of Roassal as
 upstream (RSThemedMapBuilder>>#showMenu: names ClyCommandRegistry, RSUMLPackageCalypso
 class>>#classUmlTapActivation2 RPackage), and LibLua, of a binding of Lua that the batteries do not load
 (CTNotebookKeyedValuedOrderedCollection>>#liblua of Containers-Essentials-Outliner)"
newUndeclared := Undeclared keys asSet reject: [ :each | undeclaredBefore includes: each ].
newUndeclared do: [ :name |
	(SystemNavigation default allReferencesTo: (Undeclared associationAt: name)) do: [ :method |
		line value: 'Batteries: Undeclared ' , name , ' in ' , method printString ] ].
newUndeclared := newUndeclared reject: [ :each | #( #ClyCommandRegistry #RPackage #LibLua ) includes: each ].
newUndeclared ifNotEmpty: [
	fail value: 'new Undeclared variables ' , newUndeclared asSortedCollection asArray printString ].

"What was loaded"
projects do: [ :project |
	line value: 'Batteries project ' , project second , ' ' , project third , ' groups ' , (' ' join: project fourth) ].
(IceRepository registry reject: [ :each | repositoriesBefore includes: each ]) , (IceRepository registry select: [ :each |
	(repositoriesBefore includes: each) and: [ each location notNil and: [ each location exists ] ] ])
	do: [ :repository |
		| remote branch commit |
		remote := [ repository origin url ] on: Error do: [ '?' ].
		branch := [ repository branchName ] on: Error do: [ '?' ].
		commit := [ repository headCommit id ] on: Error do: [ '?' ].
		line value: 'Batteries repository ' , repository name , ' ' , remote asString , ' ' , branch asString , ' '
			, commit asString ].
loaded := projects size.
line value: 'Batteries loaded ' , loaded printString , ' projects on Pharo ' , SystemVersion current major printString , '.'
	, SystemVersion current minor printString , ' (' , warnings printString , ' warnings) ok'.

"The settings of Iceberg as the stock image has them"
Iceberg remoteTypeSelector: remoteTypeBefore.
IceCredentialsProvider providerType: providerBefore.
Smalltalk garbageCollect.
"the image is saved by st --save --quit"
