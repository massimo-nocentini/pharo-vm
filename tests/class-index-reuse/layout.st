"layout.st - a jitted send site linked for a class of 8 inst vars must not run that class's
 accessors for the instances of the class that gets its class-table index after a full GC frees it.

 AnonLayoutSite>>get: and put: send h and h: to anonymous subclasses of AnonLayoutP (8 inst vars,
 h reads and h: writes the 8th); the subclass is then freed by a full GC, and an anonymous subclass
 of AnonLayoutQ (no inst var; h and h: answer symbols) gets its index.  Before the fix, the send
 sites kept the freed class's index as their tag: get: answered bytes past the end of the object
 and put: wrote there (heap corruption; the image could crash later).
 Prints one line per run and 'layout: <runs> runs, <failures> failures'."
| out P Q site run failures runs |
out := Stdio stdout.
P := (Object << #AnonLayoutP) slots: { #a. #b. #c. #d. #e. #f. #g. #h }; package: 'AnonLayout'; install.
P compile: 'h ^ h'. P compile: 'h: x h := x'.
Q := (Object << #AnonLayoutQ) package: 'AnonLayout'; install.
Q compile: 'h ^ #qAnswer'. Q compile: 'h: x ^ #qSetter'.
site := (Object << #AnonLayoutSite) package: 'AnonLayout'; install.
site compile: 'get: o ^ o h'. site compile: 'put: o ^ o h: 16r7777'.
site := site new.
failures := 0. runs := 8.
run := [ :label | | p pi w q qi r1 r2 ok |
	Smalltalk garbageCollect.
	p := P newAnonymousSubclass basicNew.
	p h: 42.
	pi := p class identityHash >> 8.
	1 to: 5 do: [ :k | site get: p. site put: p ].
	w := WeakArray with: p class.
	p := nil.
	Smalltalk garbageCollect.
	q := Q newAnonymousSubclass basicNew.
	qi := q class identityHash >> 8.
	r1 := site get: q.
	r2 := site put: q.
	ok := r1 == #qAnswer and: [ r2 == #qSetter ].
	ok ifFalse: [ failures := failures + 1 ].
	out nextPutAll: label, ': first class collected ', w first isNil printString, ', indices ', pi printString, ' then ', qi printString,
		', get: -> ', r1 printString, ', put: -> ', r2 printString, (ok ifTrue: [ ' ok' ] ifFalse: [ ' WRONG (expected #qAnswer #qSetter)' ]); lf; flush ].
1 to: runs do: [ :i | run value: 'run ', i printString ].
Smalltalk garbageCollect.
out nextPutAll: 'layout: ', runs printString, ' runs, ', failures printString, ' failures'; lf; flush.
Smalltalk quitPrimitive
