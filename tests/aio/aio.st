"aio.st - sockets while the image is busy, and full duplex, on a real VM.  The i/o events of
a VM (src/unix/aio.c, src/osx/aioOSX.c) used to be delivered only when no process ran, a wait
to receive cancelled a wait to send, and an ICMP error ended a UDP socket or its wait.  With
a process looping at priority 20 (below every other one here) and without:

  connect      a connection to the loopback interface is made and accepted
  refused      a connection to a port that nobody has, with a process waiting to receive on
               it: the socket is not connected, and its error says why
  echo         round trips of 64 bytes; the median must be below 50 ms
  throughput   200 MB idle, 64 MB busy, within 60 s
  sendDone     a socket with a full send buffer, and a process waiting to receive on it,
               reports that it can send again, 8 times out of 8
  udp          a socket that gets an ICMP error for a datagram it sent, while it waits to
               receive or before, records it, goes on waiting and receives the next datagram;
               an empty one is no end
  reload       after the SocketPlugin was unloaded a new socket works

Runs on a stock Pharo image (<vm>/pharo --headless <image> st aio.st).  Prints one line per
check, 'AIO <check> <numbers>: ok' or 'FAILED <reason>', and exits 1 when one failed."
| out failed check pair both echo throughput fill udp median loopback refused |
out := Stdio stdout.
failed := false.
loopback := #[127 0 0 1].
refused := #( 111 61 ).	"ECONNREFUSED on Linux and on macOS"
median := [ :values | values asArray sort at: values size // 2 + 1 ].
check := [ :name :block | | result |
	result := [ block value , ': ok' ] on: Error do: [ :e | failed := true. 'FAILED ' , e class name , ' ' , e messageText asString ].
	out nextPutAll: 'AIO ' , name , ' ' , result; lf; flush ].

"answer two connected TCP sockets"
pair := [ | listener client server |
	listener := Socket newTCP.
	[ listener listenOn: 0 backlogSize: 4 interface: loopback.
	(Delay forMilliseconds: 5) wait.
	client := Socket newTCP.
	client connectTo: loopback port: listener localPort waitForConnectionFor: 5.
	server := listener waitForAcceptFor: 5.
	server ifNil: [ Error signal: 'not accepted' ] ] ensure: [ listener destroy ].
	{ client. server } ].
"evaluate a block with such a pair, and drop it"
both := [ :block | | sockets |
	sockets := pair value.
	[ block value: sockets first value: sockets second ] ensure: [ sockets do: [ :each | each destroy ] ] ].

echo := [ :count | both value: [ :a :b | | server times message buffer |
	message := ByteArray new: 64.
	buffer := ByteArray new: 64.
	times := OrderedCollection new.
	server := [ | received |
		received := ByteArray new: 64.
		[ (b receiveDataTimeout: 10 into: received) > 0 ] whileTrue: [ b sendData: received ] ] forkAt: 45.
	[ count timesRepeat: [ | start |
		start := Time microsecondClockValue.
		a sendData: message.
		a receiveDataTimeout: 5 into: buffer.
		times add: Time microsecondClockValue - start ] ] ensure: [ server terminate ].
	(median value: times) > 50000 ifTrue: [ Error signal: 'median ' , (median value: times) printString , ' us' ].
	'median ' , (median value: times) printString , ' us, longest ' , times max printString , ' us' ] ].

throughput := [ :megabytes | both value: [ :a :b | | chunk size received done start duration |
	chunk := ByteArray new: 65536.
	size := megabytes * 1024 * 1024.
	received := 0.
	done := Semaphore new.
	start := Time microsecondClockValue.
	[ [ size // chunk size timesRepeat: [ a sendData: chunk ] ] on: Error do: [ :e | ] ] forkAt: 40.
	[ | buffer |
		buffer := ByteArray new: 65536.
		[ [ received < size ] whileTrue: [ received := received + (b receiveDataTimeout: 10 into: buffer) ] ] on: Error do: [ :e | ].
		done signal ] forkAt: 40.
	done waitTimeoutSeconds: 60.
	duration := Time microsecondClockValue - start.
	received = size ifFalse: [ Error signal: received printString , ' of ' , size printString , ' bytes' ].
	megabytes printString , ' MB at ' , (received // (duration max: 1)) printString , ' MB/s' ] ].

"write to a socket until it takes no more; answer how many bytes it took"
fill := [ :socket | | chunk sent count |
	chunk := ByteArray new: 65536.
	sent := 0.
	[ (count := socket primSocket: socket socketHandle sendData: chunk startIndex: 1 count: chunk size) > 0 ] whileTrue: [ sent := sent + count ].
	sent ].

udp := [ :timeout | | socket peer closed buffer received waiter address wait refuse |
	buffer := ByteArray new: 100.
	socket := Socket newUDP.
	peer := Socket newUDP.
	closed := Socket newUDP.
	wait := [ waiter := [ [ 2 timesRepeat: [
			socket waitForDataFor: timeout.
			received add: (socket receiveUDPDataInto: buffer) first ] ] on: Error do: [ :e | received add: e class name ] ] forkAt: 45.
		(Delay forMilliseconds: 50) wait ].
	refuse := [ socket setPeer: loopback port: address.
		socket sendData: #[ 1 ] count: 1.	"the ICMP error comes back"
		(Delay forMilliseconds: 100) wait ].
	[ socket setPort: 0.
	peer setPort: 0.
	closed setPort: 0.
	address := closed localPort.
	closed destroy.	"nobody has this port now"
	{ 'waiting' -> [ wait value. refuse value ]. 'pending' -> [ refuse value. wait value ] } do: [ :order |
		received := OrderedCollection new.
		order value value.
		received ifNotEmpty: [ Error signal: order key , ': the wait ended with ' , received first asString ].
		socket isConnected ifFalse: [ Error signal: order key , ': the socket ended' ].
		(refused includes: socket socketError) ifFalse: [ Error signal: order key , ': recorded error ' , socket socketError printString ].
		socket setPeer: loopback port: peer localPort.
		peer sendUDPData: #[ ] toHost: loopback port: socket localPort.
		(Delay forMilliseconds: 100) wait.
		peer sendUDPData: #[ 1 2 3 ] toHost: loopback port: socket localPort.
		(Delay forMilliseconds: 100) wait.
		received asArray = #( 0 3 ) ifFalse: [ Error signal: order key , ': received ' , received asArray printString ] ].
	'received #(0 3) twice' ] ensure: [ { socket. peer. closed } do: [ :each | each destroy ]. waiter ifNotNil: [ waiter terminate ] ] ].

{ 'idle' -> nil. 'busy' -> [ [ true ] whileTrue: [ ] ] } do: [ :load | | busy |
	busy := load value ifNotNil: [ :loop | loop forkAt: 20 ].
	[ check value: load key , ' connect' value: [ both value: [ :a :b | (a isConnected and: [ b isConnected ]) printString ] ].
	check value: load key , ' refused' value: [ | listener socket port |
		listener := Socket newTCP.
		[ listener listenOn: 0 backlogSize: 1 interface: loopback.
		port := listener localPort ] ensure: [ listener destroy ].
		socket := Socket newTCP.
		[ socket connectNonBlockingTo: loopback port: port.
		socket dataAvailable.	"arms the wait to receive"
		(Delay forMilliseconds: 100) wait.
		(socket isUnconnected and: [ refused includes: socket socketError ]) ifFalse: [
			Error signal: 'state ' , (socket primSocketConnectionStatus: socket socketHandle) printString , ', error ' , socket socketError printString ].
		'error ' , socket socketError printString ] ensure: [ socket destroy ] ].
	check value: load key , ' echo' value: [ echo value: (busy ifNil: [ 5000 ] ifNotNil: [ 300 ]) ].
	(busy ifNil: [ 3 ] ifNotNil: [ 1 ]) timesRepeat: [
		check value: load key , ' throughput' value: [ throughput value: (busy ifNil: [ 200 ] ifNotNil: [ 64 ]) ] ].
	check value: load key , ' sendDone' value: [ | done |
		done := (1 to: 8) count: [ :i | both value: [ :a :b | | sent received reader buffer start |
			sent := fill value: a.
			reader := [ [ a waitForDataFor: 10 ] on: Error do: [ :e | ] ] forkAt: 45.
			(Delay forMilliseconds: 20) wait.
			buffer := ByteArray new: 65536.
			received := 0.
			start := Time millisecondClockValue.
			[ received < sent and: [ (Time millisecondsSince: start) < 5000 ] ] whileTrue: [
				b dataAvailable
					ifTrue: [ received := received + (b receiveDataInto: buffer) ]
					ifFalse: [ (Delay forMilliseconds: 1) wait ] ].
			start := Time millisecondClockValue.
			[ a sendDone or: [ (Time millisecondsSince: start) > 1000 ] ] whileFalse: [ (Delay forMilliseconds: 5) wait ].
			reader terminate.
			a sendDone ] ].
		done = 8 ifFalse: [ Error signal: done printString , ' of 8' ].
		'8 of 8' ].
	check value: load key , ' udp' value: [ udp value: 5 ] ]
		ensure: [ busy ifNotNil: [ busy terminate ] ] ].

check value: 'reload' value: [
	Smalltalk vm unloadModule: 'SocketPlugin'.
	NetNameResolver initializeNetwork.
	echo value: 100 ].
Smalltalk exit: (failed ifTrue: [ 1 ] ifFalse: [ 0 ])
