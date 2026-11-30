"Iceberg over the network with the libgit2 of the VM's cairo stack (docs/CairoStack.md, feature git),
as the CI jobs do with the VMMaker image (Pharo 14).  Self-contained: Iceberg's own clone
(IceRepositoryCreator, with the image's certificate callback, which answers 1), in a temporary
directory, with IceNonInteractiveCredentialsProvider (no dialog, no key).

As tests/cairo-stack/ci-deps.st does, it first computes the layouts of the LGit structures again for
the libgit2 that is loaded (the VMMaker image keeps those of the libgit2 1.4 it was made with: a
408-byte LGitCloneOptions for the 416 bytes that libgit2 1.9 writes) and prints the ones that
changed on a line 'IcebergNet relayout ...'.

The parts, chosen by CI_NET_PARTS (a comma list; default https,badssl,ssh):
- https: a clone of https://github.com/octocat/Hello-World.git, the real-world positive that the
  images depend on; up to CI_NET_ATTEMPTS attempts (default 3), 20 seconds apart.
- badssl: a clone of https://<host>/x.git for expired.badssl.com, self-signed.badssl.com,
  wrong.host.badssl.com and untrusted-root.badssl.com: each must fail with a certificate error
  (refused), not get past TLS to HTTP (reached: a 404, or a content-type libgit2 refuses); other
  is a network error (DNS, connection).  Before the libgit2 patch P1 of the stack, all four
  reached HTTP.
- ssh: a clone of git@github.com:octocat/Hello-World.git without any key (the CI step empties HOME
  and SSH_AUTH_SOCK): the key exchange must succeed (with no known_hosts entry the host key is
  accepted) and the authentication must fail, which Iceberg reports as IceAuthenticationError from
  libgit2's credential callback (libgit2 asks for credentials only once the SSH session is up).

Prints

	IcebergNet https ok github <head>
	IcebergNet badssl <host> refused|reached|other: <message>     (one per host)
	IcebergNet badssl refused <n>/4
	IcebergNet ssh kex ok auth refused: IceAuthenticationError

or 'IcebergNet https FAILED <reason>' / 'IcebergNet ssh FAILED <reason>', and exits 0: the CI jobs
grep the lines (https blocking, badssl and ssh not: third-party hosts).  It exits 1 only on an
internal error of this script."

| lineEnd say internal oneLine env parts attempts tmpRoot clone relayout classify |
lineEnd := OSPlatform current lineEnding.
say := [ :message | Stdio stdout nextPutAll: message; nextPutAll: lineEnd; flush ].
oneLine := [ :message | (message asString copyReplaceAll: String cr with: ' ') copyReplaceAll: String lf with: ' ' ].
internal := [ :message |
	say value: 'ci-net internal error: ' , (oneLine value: message).
	Smalltalk exitFailure ].

[
env := OSEnvironment current.
parts := ((env at: 'CI_NET_PARTS' ifAbsent: [ '' ]) ifEmpty: [ 'https,badssl,ssh' ]) substrings: ', '.
attempts := ((env at: 'CI_NET_ATTEMPTS' ifAbsent: [ '' ]) ifEmpty: [ '3' ]) asNumber.
tmpRoot := FileLocator temp asFileReference
	/ ('ci-net-' , Time millisecondClockValue printString , '-' , (SharedRandom globalGenerator nextInteger: 1000000) printString).
tmpRoot ensureCreateDirectory.
IceCredentialsProvider providerType: IceNonInteractiveCredentialsProvider.

"as in ci-deps.st: the LGit structures whose layout changes for the loaded libgit2"
relayout := [ | classes before changed |
	LGitLibrary uniqueInstance version.
	classes := (FFIStructure allSubclasses select: [ :each | each name beginsWith: 'LGit' ]) asArray.
	before := classes collect: [ :each | [ each byteSize ] on: Error do: [ :e | e return: nil ] ].
	2 timesRepeat: [
		classes do: [ :each |
			[ each compileFields: each fields withAccessors: #never ] on: Error do: [ :e | e return: nil ] ] ].
	changed := OrderedCollection new.
	classes with: before do: [ :each :old | | new |
		new := [ each byteSize ] on: Error do: [ :e | e return: nil ].
		new = old ifFalse: [ changed add: each name , ' ' , old printString , '->' , new printString ] ].
	changed asArray sort ].
say value: 'IcebergNet relayout ' , (relayout value ifEmpty: [ 'none' ] ifNotEmpty: [ :changed | ' ' join: changed ]).

"clone: url into a new directory; the repository, or the error"
clone := [ :url :name |
	[ IceRepositoryCreator new
		remote: (IceGitRemote url: url);
		location: tmpRoot / name;
		createRepository ]
		on: Error
		do: [ :error | error return: error ] ].
"classify: the error of a clone of a URL of host over TLS: #refused (a certificate error), #reached
(past TLS: HTTP answered), #other (DNS, connection...).  The host is taken out of the message first:
badssl's names contain 'ssl', 'expired' and 'self-signed'"
classify := [ :error :host | | text |
	text := ((error messageText ifNil: [ '' ]) asString asLowercase copyReplaceAll: host with: '<host>').
	(#( 'failed to connect' 'timed out' 'resolve' 'could not connect' 'connection refused' 'connection reset' 'syscall failure' 'network' ) anySatisfy: [ :each | text includesSubstring: each ])
		ifTrue: [ #other ]
		ifFalse: [
			((error isKindOf: LGit_GIT_ECERTIFICATE)
				or: [ #( 'certificate' 'x509' 'ssl' 'tls' 'trust' ) anySatisfy: [ :each | text includesSubstring: each ] ])
				ifTrue: [ #refused ]
				ifFalse: [
					(#( 'content-type' '404' 'http status' 'unexpected http' 'not found' ) anySatisfy: [ :each | text includesSubstring: each ])
						ifTrue: [ #reached ]
						ifFalse: [ #other ] ] ] ].

(parts includes: 'https') ifTrue: [ | result n |
	n := 0.
	[ n := n + 1.
	  result := clone value: 'https://github.com/octocat/Hello-World.git' value: 'https' , n printString.
	  (result isKindOf: Error) and: [ n < attempts ] ] whileTrue: [
		say value: 'IcebergNet https attempt ' , n printString , ' failed: ' , result class name , ': ' , (oneLine value: result messageText).
		(Delay forSeconds: 20) wait ].
	say value: ((result isKindOf: Error)
		ifTrue: [ 'IcebergNet https FAILED ' , result class name , ': ' , (oneLine value: result messageText) ]
		ifFalse: [ 'IcebergNet https ok github ' , result headCommit id asString ]) ].

(parts includes: 'badssl') ifTrue: [ | hosts refused |
	hosts := #( 'expired.badssl.com' 'self-signed.badssl.com' 'wrong.host.badssl.com' 'untrusted-root.badssl.com' ).
	refused := 0.
	hosts do: [ :host | | result kind |
		result := clone value: 'https://' , host , '/x.git' value: host.
		kind := (result isKindOf: Error)
			ifTrue: [ classify value: result value: host ]
			ifFalse: [ #reached ].
		kind = #refused ifTrue: [ refused := refused + 1 ].
		say value: 'IcebergNet badssl ' , host , ' ' , kind , ': ' , ((result isKindOf: Error)
			ifTrue: [ result class name , ': ' , (oneLine value: result messageText) ]
			ifFalse: [ 'cloned ' , result headCommit id asString ]) ].
	say value: 'IcebergNet badssl refused ' , refused printString , '/' , hosts size printString ].

(parts includes: 'ssh') ifTrue: [ | result |
	result := clone value: 'git@github.com:octocat/Hello-World.git' value: 'ssh'.
	"Iceberg raises IceAuthenticationError from libgit2's credential callback, which libgit2 calls
	only once the SSH session is up: the key exchange and the host key check are done"
	say value: ((result isKindOf: Error)
		ifFalse: [ 'IcebergNet ssh FAILED cloned without a key: ' , result headCommit id asString ]
		ifTrue: [
			(result isKindOf: IceAuthenticationError)
				ifTrue: [ 'IcebergNet ssh kex ok auth refused: ' , result class name ]
				ifFalse: [ 'IcebergNet ssh FAILED ' , result class name , ': ' , (oneLine value: result messageText) ] ]) ].

[ tmpRoot ensureDeleteAll ] on: Error do: [ :e | e return: nil ]
] on: Error do: [ :error | internal value: error description ].

Smalltalk snapshot: false andQuit: true.
