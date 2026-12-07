"dispatch.st - after a full GC frees an anonymous subclass of ByteString, the anonymous subclass of
 WideString that gets its class-table index must answer true to isWideString at every send site,
 also at the sites that were linked for the freed class (AnonReuseProbe>>wideOf: and the send in the
 report block).  Before the fix they answered false, as perform: (a lookup) did not.
 Prints one line per case and 'dispatch: <checks> checks, <failures> failures'."
| out probe mk report checks failures |
out := Stdio stdout.
(Object << #AnonReuseProbe) package: 'AnonReuseProbe'; install.
(Smalltalk at: #AnonReuseProbe) compile: 'wideOf: s
	^ s isWideString'.
probe := (Smalltalk at: #AnonReuseProbe) new.
mk := [ :proto | | c | c := proto copy. proto class newAnonymousSubclass adoptInstance: c. c ].
checks := failures := 0.
report := [ :label :sendIt :secondProto | | s w i1 s2 i2 r b p ok |
	s := mk value: 'ab'.
	i1 := s class identityHash >> 8.
	w := WeakArray with: s class.
	sendIt ifTrue: [ 1 to: 5 do: [ :k | probe wideOf: s ] ].
	s := nil.
	Smalltalk garbageCollect.
	s2 := mk value: secondProto.
	i2 := s2 class identityHash >> 8.
	r := probe wideOf: s2.
	b := s2 isWideString.
	p := s2 perform: #isWideString.
	ok := r = p and: [ b = p and: [ p = secondProto isWideString ] ].
	checks := checks + 1.
	ok ifFalse: [ failures := failures + 1 ].
	out nextPutAll: label, ': first class collected ', w first isNil printString, ', indices ', i1 printString, ' then ', i2 printString,
		', wideOf: -> ', r printString, ', isWideString here -> ', b printString, ', perform: -> ', p printString,
		(ok ifTrue: [ ' ok' ] ifFalse: [ ' WRONG' ]); lf; flush ].
report value: 'no send, Byte then Byte' value: false value: 'ab'.
report value: 'no send, Byte then Wide' value: false value: 'ab' asWideString.
report value: 'send, Byte then Byte' value: true value: 'ab'.
report value: 'send, Byte then Wide' value: true value: 'ab' asWideString.
report value: 'send, Byte then Wide (again)' value: true value: 'ab' asWideString.
report value: 'send, Byte then Byte (after Wide)' value: true value: 'ab'.
out nextPutAll: 'dispatch: ', checks printString, ' checks, ', failures printString, ' failures'; lf; flush.
Smalltalk quitPrimitive
