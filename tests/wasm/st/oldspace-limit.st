"oldspace-limit.st (lane 22-old-space): vm parameter 67, maxOldSpaceSize, in WebAssembly, where old space must fit in its window [base, 2 * base): as the VM started (the window, or a smaller --maxOldSpaceSize), then after `parameterAt: 67 put:` 0 (no limit: the window), 2 GB (beyond the window: the window) and 100,000,000 (not a whole number of WebAssembly pages: rounded down to them); one line of the four values"
| limit values |
limit := [ :value | Smalltalk vm parameterAt: 67 put: value. Smalltalk vm parameterAt: 67 ].
values := { Smalltalk vm parameterAt: 67. limit value: 0. limit value: 2147483648. limit value: 100000000 }.
Stdio stdout nextPutAll: (' ' join: (values collect: [ :each | each printString ])); lf; flush.
Smalltalk quitPrimitive
