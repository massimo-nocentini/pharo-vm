"regen.st - run by regen.sh on a throw-away copy of the VMMaker image.
 Loads the Slang packages of the smalltalksrc directory named by PLUGREGEN_SRC
 with Monticello and translates the plugin classes named (space-separated) by
 PLUGREGEN_CLASSES as PharoVMMaker does for the 64-bit Spur interpreters, into
 PLUGREGEN_OUT/plugins/src/<module name>/<module name>.c.
 Prints PLUGREGEN-ERROR: lines and exits with a failure status on any error.
 The loading and the configuration are those of plugins/LargeIntegers/tools/regen.st."
| env out srcDir outDir classes repo loader failed vmmaker |
out := [:s | Stdio stdout nextPutAll: s; lf; flush].
env := Smalltalk os environment.
srcDir := env at: 'PLUGREGEN_SRC' ifAbsent: [nil].
outDir := env at: 'PLUGREGEN_OUT' ifAbsent: [nil].
classes := (env at: 'PLUGREGEN_CLASSES' ifAbsent: ['']) substrings collect: [:each | each asSymbol].
(srcDir isNil or: [outDir isNil or: [classes isEmpty]]) ifTrue: [
	out value: 'PLUGREGEN-ERROR: PLUGREGEN_SRC, PLUGREGEN_OUT and PLUGREGEN_CLASSES must be set'.
	Smalltalk exitFailure].
failed := false.
repo := TonelRepository new directory: srcDir asFileReference.
loader := MCVersionLoader new.
#('Printf' 'VMMakerLoadingDependencies' 'CAST' 'Slang' 'Melchor' 'VMMaker' 'FileAttributesPlugin') do: [:p |
	loader addVersion: (repo versionFromFileNamed: p)].
[[loader load]
	on: Warning
	do: [:w |
		"undeclared-variable warnings are expected: the test and tool packages are not loaded"
		(w messageText includesSubstring: 'Undeclared') ifFalse: [out value: 'PLUGREGEN-WARNING: ', w messageText].
		w resume]]
	on: Error
	do: [:e |
		out value: 'PLUGREGEN-ERROR: loading ', srcDir, ': ', e class name, ': ', e messageText.
		failed := true].
failed ifTrue: [Smalltalk exitFailure].
classes do: [:className |
	"the classes are looked up when the script runs: they are those just loaded"
	[[(Smalltalk at: #VMMakerConfiguration) initializeForPharo.
	  vmmaker := (Smalltalk at: #VMMaker)
		makerFor: (Smalltalk at: #CoInterpreter)
		and: (Smalltalk at: #StackToRegisterMappingCogit)
		with: { #ObjectMemory. #Spur64BitCoMemoryManager.
			#bytecodeTableInitializer. #initializeBytecodeTableForSistaV1.
			#ImageReader. #SpurImageReader. #ImageWriter. #SpurImageWriter }
		to: outDir asFileReference
		platformDir: outDir asFileReference
		including: #()
		configuration: (Smalltalk at: #VMMakerConfiguration).
	  vmmaker stopOnErrors: true; internal: #() external: { className }.
	  vmmaker vmmakerConfiguration interpreterPluginClass initialize.
	  vmmaker generateExternalPlugin: className] valueSupplyingAnswer: true]
		on: Error
		do: [:e |
			out value: 'PLUGREGEN-ERROR: translating ', className, ': ', e class name, ': ', e messageText.
			(e signalerContext ifNil: [#()] ifNotNil: [:c | c stack])
				detect: [:c | c receiver isKindOf: (Smalltalk at: #TMethod)]
				ifFound: [:c | out value: '  while translating ', c receiver definingClass name, '>>', c receiver selector]
				ifNone: [].
			failed := true].
	failed ifFalse: [out value: 'PLUGREGEN: translated ', className]].
failed ifTrue: [Smalltalk exitFailure].
