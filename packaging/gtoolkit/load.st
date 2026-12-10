"load.st - prepare a Glamorous Toolkit release image (Pharo 13.1) for standard Pharo VMs
 and the WebAssembly VM (docs/GToolkit.md)

	BATTERIES_HOME=packaging/gtoolkit GTOOLKIT_SPARTA=<sparta>/src \
	pharo --headless X.image --no-default-preferences st --save --quit packaging/gtoolkit/load.st

(build.sh runs it on a copy of GlamorousToolkit-image-without-world.zip, then smoke.st on
the image saved.)

Steps:
	1. Patch LibC>>#memCopy:to:size: to use libc memcpy (replacing gtoolkit-vm's
	   primitiveCopyFrom:at:to:at:size:) and reset FreeType handles that could not
	   initialize during the pre-patch startup.
	2. Load Sparta-Cairo from GTOOLKIT_SPARTA (feenkcom/sparta), enabling Cairo + FreeType
	   rendering whenever libSkia is absent.
	3. Install PharoGToolkit-Web (MorphicForm without SurfacePlugin, cursor handling,
	   Sparta-Cairo paragraph layout/rendering for BrTextEditorParagraphElement, UTF-8
	   SpartaCairoScaledFont, startup canvas-builder reset) and PharoGToolkit-Welcome
	   (opens GtWorld on the first graphical start and adds Help > Glamorous Toolkit).
	4. File in VM-Plugins-Primitives-Overrides-LibGit from the submodule
	   plugins/UtilsPlugin/vm-plugins-primitives.st (or GTOOLKIT_VMPLUGINSPRIMITIVES) so
	   LGit structures recompute for libgit2 1.9 on native and WebAssembly VMs.
	5. Clear cached Sparta canvas builders so every VM selects its best supported backend
	   at startup, run GC, and save."

| environment out lineEnd line fail home spartaSrc repo primitives warnings started origExitFailure origExitProtocol |
environment := OSEnvironment current.
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
line := [ :string | out nextPutAll: string; nextPutAll: lineEnd; flush ].
fail := [ :message |
	line value: 'GToolkit FAILED: ' , message.
	Smalltalk exitFailure ].

"The unmodified GT release image calls gtoolkit-vm's primitiveCopyFrom:at:to:at:size:
 during startup before load.st runs, which queues a deferred CommandLineUIManager>>#exitFailure
 on standard Pharo VMs. Temporarily neutralize it during this initial load and restore it
 before saving (after LibC>>#memCopy:to:size: is patched, subsequent boots start cleanly)."
origExitFailure := (CommandLineUIManager >> #exitFailure) sourceCode.
origExitProtocol := (CommandLineUIManager >> #exitFailure) protocolName.
EpMonitor disableDuring: [
	CommandLineUIManager compile: 'exitFailure ^ self' classified: origExitProtocol ].

home := ((environment at: 'BATTERIES_HOME' ifAbsent: [ '' ]) trimBoth
	ifEmpty: [ fail value: 'BATTERIES_HOME, the directory of load.st, is not set' ]) asFileReference / 'src'.
#( 'PharoGToolkit-Web' 'PharoGToolkit-Welcome' ) do: [ :name |
	(home / name) exists ifFalse: [ fail value: 'no ' , name , ' in ' , home pathString ] ].

spartaSrc := ((environment at: 'GTOOLKIT_SPARTA' ifAbsent: [ '' ]) trimBoth
	ifEmpty: [ fail value: 'GTOOLKIT_SPARTA, the src directory of feenkcom/sparta, is not set' ]) asFileReference.
(spartaSrc / 'Sparta-Cairo') exists ifFalse: [
	fail value: 'no Sparta-Cairo in ' , spartaSrc pathString ].

line value: 'GToolkit: ' , SystemVersion current printString , ', Sparta-Cairo from ' , spartaSrc pathString.

"1. Bootstrap ByteArray class>>#primitiveCopyFrom:at:to:at:size: before touching FreeType or
 loading packages, and clear any stale FreeTypeExternalMemory / FreeTypeFace handles left from
 the unpatched startup (PharoGToolkit-Web replaces this with the full implementation below)"
EpMonitor disableDuring: [
	LibC
		compile: 'gtFallbackMemcpyDest: dest src: src size: n
	^ self ffiCall: #( void* memcpy(void* dest, const void* src, size_t n) )'
		classified: '*PharoGToolkit-Web'.
	ByteArray class
		compile: 'primitiveCopyFrom: src at: srcStart to: dest at: destStart size: size
	<primitive: ''primitiveCopyFromAtToAtSize''>
	| s d |
	size = 0 ifTrue: [ ^ 0 ].
	s := ((src isMemberOf: ExternalAddress) and: [ srcStart > 1 ]) ifTrue: [ src + (srcStart - 1) ] ifFalse: [ src ].
	d := ((dest isMemberOf: ExternalAddress) and: [ destStart > 1 ]) ifTrue: [ dest + (destStart - 1) ] ifFalse: [ dest ].
	LibC uniqueInstance gtFallbackMemcpyDest: d src: s size: size.
	^ size'
		classified: '*PharoGToolkit-Web' ].
FreeTypeExternalMemory allInstances do: [ :each | each instVarNamed: #handle put: nil ].
FreeTypeFace allInstances do: [ :each | each instVarNamed: #handle put: nil ].

"2. Load Sparta-Cairo from TonelRepository"
warnings := 0.
started := Time millisecondClockValue.
[
	repo := TonelRepository new directory: spartaSrc; yourself.
	EpMonitor disableDuring: [
		[ (repo versionFromFileNamed: 'Sparta-Cairo') load ]
			on: Warning
			do: [ :warning |
				warnings := warnings + 1.
				line value: 'GToolkit: warning ' , warning class name , ': ' , (warning messageText ifNil: [ '' ]) asString.
				warning resume ] ].
	line value: 'GToolkit: loaded Sparta-Cairo in ' , ((Time millisecondClockValue - started) // 1000) printString , ' s' ]
	on: Error
	do: [ :error |
		line value: 'GToolkit FAILED: Sparta-Cairo: ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString.
		error signalerContext ifNotNil: [ :context |
			(context stack first: (context stack size min: 25)) do: [ :each | line value: '    ' , each printString ] ].
		Smalltalk exitFailure ].

"3. Install PharoGToolkit-Web and PharoGToolkit-Welcome"
#( 'PharoGToolkit-Web' 'PharoGToolkit-Welcome' ) do: [ :name |
	[
		EpMonitor disableDuring: [
			[ (TonelReader on: home fileName: name) snapshot install ]
				on: Warning
				do: [ :warning |
					warnings := warnings + 1.
					line value: 'GToolkit: warning ' , warning class name , ': ' , (warning messageText ifNil: [ '' ]) asString.
					warning resume ] ].
		line value: 'GToolkit: installed ' , name ]
		on: Error
		do: [ :error |
			line value: 'GToolkit FAILED: ' , name , ': ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString.
			error signalerContext ifNotNil: [ :context |
				(context stack first: (context stack size min: 25)) do: [ :each | line value: '    ' , each printString ] ].
			Smalltalk exitFailure ] ].

(Smalltalk at: #PharoGToolkitWeb) initialize.
(Smalltalk at: #PharoGToolkitWelcome) install.

"4. Install VM-Plugins-Primitives-Overrides-LibGit so LGit structures adapt to libgit2 1.9"
primitives := (environment at: 'GTOOLKIT_VMPLUGINSPRIMITIVES' ifAbsent: [ '' ]) trimBoth
	ifEmpty: [ home parent parent parent / 'plugins' / 'UtilsPlugin' / 'vm-plugins-primitives.st' / 'src' ]
	ifNotEmpty: [ :path | path asFileReference ].
(primitives / 'VM-Plugins-Primitives-Overrides-LibGit') exists ifFalse: [
	fail value: 'no VM-Plugins-Primitives-Overrides-LibGit in ' , primitives pathString
		, ' (git submodule update --init -- plugins/UtilsPlugin/vm-plugins-primitives.st, or GTOOLKIT_VMPLUGINSPRIMITIVES)' ].
[
	EpMonitor disableDuring: [
		(TonelReader on: primitives fileName: 'VM-Plugins-Primitives-Overrides-LibGit') snapshot install ] ]
	on: Error
	do: [ :error | fail value: 'VM-Plugins-Primitives-Overrides-LibGit: ' , error class name , ': ' , (error messageText ifNil: [ '' ]) asString ].
(LGitLibrary >> #initializeStructures) package name = 'VM-Plugins-Primitives-Overrides-LibGit'
	ifFalse: [ fail value: 'LGitLibrary>>#initializeStructures is not the one of VM-Plugins-Primitives-Overrides-LibGit' ].
line value: 'GToolkit: installed VM-Plugins-Primitives-Overrides-LibGit from ' , primitives pathString , ', layouts of libgit2 '
	, ((Smalltalk at: #VMPrimitiveLibGitOverrides) structuresVersion ifNil: [ 'none (no libgit2)' ] ifNotNil: [ :version | '.' join: (version collect: [ :each | each printString ]) ]).

"5. Clear cached Sparta canvas builders so every VM selects its best backend at startup"
BlSpartaRenderer defaultCanvasBuilder: nil.
Bloc classVarNamed: #PreferableSpartaCanvasBuilder put: nil.

"Verify key classes and overrides"
#( #SpartaCairoCanvas #SpartaCairoImageSurface #SpartaCairoScaledFont #BlElement #BlSpace #BrButton #BrEditor
	#GtWorld #GtWorldElement #GtInspector #GtPharoSnippetCoder
	#PharoGToolkitMorphicForm #PharoGToolkitParagraph #PharoGToolkitWeb #PharoGToolkitWelcome )
	do: [ :name |
		(Smalltalk globals includesKey: name) ifFalse: [ fail value: 'no ' , name , ' after the load' ] ].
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
	#BrGlamorousFonts -> #initializeFontsOn:.
	#BlSpartaSkiaCanvasBuilder -> #isSupported.
	#SkiaLibrary -> #hasModule.
	#GtHomeMultiCardGetStartedSection -> #gtBookCard.
	#GtHomeNotifications -> #availableNotifications.
	#GtHome -> #createVersionLabel.
	#GtVirtualMachine -> #primitiveAppVersion.
	#SpartaCairoScaledFont -> #makeTextRunNoRelease:
} do: [ :each |
	| cls method |
	cls := Smalltalk globals at: each key.
	method := (#( #BrGlamorousFonts #BlSpartaSkiaCanvasBuilder ) includes: each key)
		ifTrue: [ cls classSide >> each value ]
		ifFalse: [ cls >> each value ].
	method package name = 'PharoGToolkit-Web'
		ifFalse: [ fail value: each key , '>>#' , each value , ' is in ' , method package name , ', not PharoGToolkit-Web' ] ].
(ByteArray class >> #primitiveCopyFrom:at:to:at:size:) package name = 'PharoGToolkit-Web'
	ifFalse: [ fail value: 'ByteArray class>>#primitiveCopyFrom:at:to:at:size: is not in PharoGToolkit-Web' ].

"Restore CommandLineUIManager>>#exitFailure after any deferred startup error has drained"
100 milliSeconds wait.
EpMonitor disableDuring: [
	CommandLineUIManager compile: origExitFailure classified: origExitProtocol ].
(FileLocator imageDirectory / 'PharoDebug.log') ensureDelete.

line value: 'GToolkit loaded Sparta-Cairo and PharoGToolkit on Pharo '
	, SystemVersion current major printString , '.' , SystemVersion current minor printString
	, ' (' , warnings printString , ' warnings) ok'.

Smalltalk garbageCollect.
"the image is saved by st --save --quit"
