"exit.st - leave the VM while LLVMOrcPlugin compiles; run by run.sh, which sets
   ORC_EXIT_CASE   sync, async or idle: how the compilations are started
   ORC_EXIT_HOW    quit, save or wait (for the signal of run.sh)
   ORC_EXIT_DELAY  milliseconds between the first compilation and leaving
 The compiled method takes LLVM about 2 seconds at -O3, so that every delay
 finds the compiler at work."
| env engine case how delay method artifact |
env := OSEnvironment current.
case := env at: 'ORC_EXIT_CASE'.
how := env at: 'ORC_EXIT_HOW'.
delay := (env at: 'ORC_EXIT_DELAY') asInteger.
engine := LLVMOrcEngine default.
engine enable.
method := Float >> #absPrintExactlyOn:base:.
artifact := engine
	lowerMethod: method withPicFeedback: nil speculativeEpoch: nil layout: engine vmLayout
	forceBailSupport: false forceBailAtPC: nil optLevel: 3.
case = 'async' ifTrue: [
	1 to: 6 do: [ :i | engine primitiveCompileAsync: artifact irString name: 'orc_exit_' , i printString opt: 3 semaphoreIndex: 0 ] ].
case = 'idle' ifTrue: [
	engine enableAutoCompileOnIdle.
	engine enqueueMethodsForTierUp: { method. Float >> #absPrintInexactlyOn:base:. Integer class >> #largePrimesUpTo:do: } ].
Stdio stdout << 'ORC-EXIT started'; lf; flush.
case = 'sync' ifTrue: [
	"with 'wait' the signal arrives during one of these"
	(how = 'wait' ifTrue: [ 20 ] ifFalse: [ 1 ]) timesRepeat: [
		engine primitiveCompile: artifact irString name: 'orc_exit' opt: 3 ] ].
(Delay forMilliseconds: delay) wait.
how = 'wait' ifTrue: [ (Delay forSeconds: 60) wait ].
Stdio stdout << 'ORC-EXIT leaving'; lf; flush.
Smalltalk snapshot: how = 'save' andQuit: true
