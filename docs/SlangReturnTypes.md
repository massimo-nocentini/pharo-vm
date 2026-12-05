# Slang: the return type check

Slang translates the returns of a method into C according to the method's
return type, which comes from `<returnTypeC:>` (or another declaration), else
from SlangTyper's inference, else from the default type (`sqInt`, or the
class's `implicitReturnTypeFor:`). A declared type is never compared with the
returns, and the translation changes some returns without a word:

| Smalltalk | C | when |
|---|---|---|
| `^expr` | `expr; return;` (a constant or a variable is dropped) | the method is `void` |
| `^self` | `return 0` | the method is `sqInt` (outside struct classes) |
| `^nil`, the missing branch of `^c ifTrue: [x]` | `return 0` (`NULL`, `null`) | always |
| falling off the end | `return 0` | the method is not `void` |

`SlangReturnTypeChecker` (package Slang) reports, after SlangTyper has typed the
methods of a code generator, each method whose returns disagree with its return
type, once per code generator, in the generation log:

```
return type mismatch: SpurMemoryManager>>#popObjStack: returns sqInt (inferred)
	nilAsZero: ^ nil -- C returns 0, not the nil object
```

The categories (the class comment of `SlangReturnTypeChecker` defines them):

- `valueInVoid`: a `void` method returns a constant, a variable, an operator or
  a struct field, which C drops (`^self foo`, a call, is a statement and is not
  reported);
- `selfAsZero`, `selfAsValue`: `^self` in a method that returns values;
- `nilAsZero`: `nil` returned by an integer (or float) method that returns
  something else elsewhere; right only where the callers test 0 (`isNil`,
  `ifNil:`), not the nil object;
- `voidAsValue`: a non-void method returns the call of a void function;
- `pointerAsInteger`, `integerAsPointer`, `floatAsInteger`: a return of another
  kind of type than the method's (0 and `nil` are `NULL` for pointers; casts with
  `cCoerce:to:` count);
- `fallsOffEnd`: a method that returns values can reach its end (not after a
  return on every path, an endless loop or `error:`).

`selfAsZero`, `nilAsZero` and `fallsOffEnd` are reported only for the methods
whose value is used: sent in an expression by a method of the code generator,
returned by such a method, or callable from outside (`<api>`, exported, or named
as a literal symbol); primitives (selectors starting with `primitive`), struct
accessors and macros are not checked. The check only reads the methods: the
generated C is the same with and without it.

A method accepts a mismatch it intends with a pragma that the translation
ignores, naming the category and the reason:

```smalltalk
popObjStack: objStack
	<returnMismatch: #nilAsZero because: 'nil (0) for an empty stack; the callers test notNil'>
	...
```

The interpreter, the cogits and the plugins of `PharoVMMaker` (the C of the
build) have no unaccepted mismatch: their 48 reports are accepted this way.

The reports are warnings. To make them an error (`SlangReturnTypeMismatchError`,
signalled after the reports of a code generator, which stops the generation),
set the environment variable `SLANG_RETURN_MISMATCH_ERRORS=1` for the generation
(for example `SLANG_RETURN_MISMATCH_ERRORS=1 cmake --build build --target
generate-sources`), or evaluate `SlangReturnTypeChecker mismatchesAreErrors: true`
in the VMMaker image (`false` forces warnings, `nil`, the default, follows the
environment variable).
