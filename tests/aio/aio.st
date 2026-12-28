"aio.st - sockets on a real VM.  An ICMP error used to end a UDP socket, or its wait
(src/unix/aio.c).

  connect      a connection to the loopback interface is made and accepted
  echo         round trips of 64 bytes; the median must be below 50 ms
  throughput   200 MB within 60 s
  udp          a socket that gets an ICMP error for a datagram it sent, while it waits to
               receive or before, records it, goes on waiting and receives the next datagram;
               an empty one is no end

Runs on a stock Pharo image (<vm>/pharo --headless <image> st aio.st).  Prints one line per
check, 'AIO <check> <numbers>: ok' or 'FAILED <reason>', and exits 1 when one failed."
| out failed check pair both echo throughput udp median loopback refused |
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

{ 'idle' -> nil } do: [ :load |
	check value: load key , ' connect' value: [ both value: [ :a :b | (a isConnected and: [ b isConnected ]) printString ] ].
	check value: load key , ' echo' value: [ echo value: 5000 ].
	3 timesRepeat: [
		check value: load key , ' throughput' value: [ throughput value: 200 ] ].
	check value: load key , ' udp' value: [ udp value: 5 ] ].

Smalltalk exit: (failed ifTrue: [ 1 ] ifFalse: [ 0 ])
