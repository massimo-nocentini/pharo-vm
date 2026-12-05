"https-clone.st (tests/libgit2/https-clone.sh runs it): clone CLONE_URL (by default
https://127.0.0.1:9/x/y.git, where nothing listens) through Iceberg (IceRepositoryCreator, as
the Iceberg UI and Metacello's github:// do) into a new directory under CLONE_DIR, and print:

	HttpsClone layout LGitCloneOptions <bytes> C <bytes> libgit2 <x.y.z>
	HttpsClone cloned <head commit>  |  HttpsClone error <class>: <message>
	HttpsClone survived

The first line gives the size of LGitCloneOptions in the image and in C: the bytes that
git_clone_init_options of the loaded libgit2 writes into a buffer filled with a pattern (it copies a
whole git_clone_options), up to the last that differs from the pattern, the larger for two patterns.
A VM that aborts (a stale 408-byte LGitCloneOptions under libgit2 1.9, then free() in libcrypto)
prints neither of the last two lines."
| env say url dir cSize |
env := OSEnvironment current.
say := [ :line | Stdio stdout nextPutAll: 'HttpsClone ' , line; lf; flush ].
url := env at: 'CLONE_URL' ifAbsent: [ 'https://127.0.0.1:9/x/y.git' ].
dir := (env at: 'CLONE_DIR') asFileReference / ('clone-' , Time microsecondClockValue printString).
cSize := [
	| probe |
	probe := Object newAnonymousSubclass.
	probe compile: 'init: buffer ^ self ffiCall: #(int git_clone_init_options (void *buffer, uint 1)) library: LGitLibrary'.
	((#( 16rA5 16r5A ) collect: [ :pattern |
		  | buffer |
		  buffer := ByteArray new: 4096 withAll: pattern.
		  probe new init: buffer.
		  (buffer size to: 1 by: -1) detect: [ :index | (buffer at: index) ~= pattern ] ifNone: [ 0 ] ]) max) printString ]
		on: Error
		do: [ :error | '?' ].
say value: 'layout LGitCloneOptions ' , LGitCloneOptions byteSize printString , ' C ' , cSize , ' libgit2 '
	, ('.' join: (LGitLibrary uniqueInstance version collect: [ :each | each printString ])).
[ | repository |
	repository := IceRepositoryCreator new
		remote: (IceGitRemote url: url);
		location: dir;
		createRepository.
	say value: 'cloned ' , repository headCommit id asString ]
	on: Error
	do: [ :error | say value: 'error ' , error class name , ': ' , (error messageText asString copyReplaceAll: String lf with: ' ') ].
say value: 'survived'.
Smalltalk quitPrimitive
