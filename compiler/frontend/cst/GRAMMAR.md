# Kura v1 grammar

The hand-written parser in `parser.cc` implements this grammar. It replaces the ANTLR grammars
(`KuraLexer.g4` / `KuraParser.g4`), which this document was first derived from; if the two ever
disagree, the parser and its tests (`tests/syntax`, `tests/grammar`) win.

Notation: `x?` optional, `x*` zero or more, `x+` one or more, `a | b` alternatives, `'t'` a token,
`( ... )` grouping, and text after two or more spaces is a comment. Whitespace and `// comments`
separate tokens and mean nothing else. **There are no statement terminators**: `let a = 1 let b = 2`
is two bindings.

Rules the grammar can't say (they depend on what came before, or on the line a token is on) are
written under the rule they affect and collected again in [Context rules](#context-rules).

## Lexical rules

The lexer takes the longest match, and on a tie the keyword/literal rules come before `name`.

```text
name        = [a-z_][A-Za-z0-9_]* ( '-' segment )*             kebab-case; `a-b` is ONE name
segment     = [A-Za-z0-9_]+ with at least one non-digit        `x-1` is `x` minus `1`; `pos-2d` is one name
Name        = [A-Z][A-Za-z0-9_]*                               types and variants; no hyphens
raw-name    = '`' [^`\r\n]+ '`'                                for C names that clash with keywords
directive   = '@' [a-z][a-z0-9]* ( '-' [a-z0-9]+ )*
number      = [0-9]+ ( '.' [0-9]+ )?                           `0..10` is `0` `..` `10`
px / % / fr = number 'px' | number '%' | number 'fr'           unit literals (the suffix always wins)
string      = '"' ( text | escape | interpolation )* '"'       one line only
text        = [^"\\{\r\n]
escape      = '\' [nt"\\{}]                                    `\{` and `\}` are literal braces
interpolation = '{' ( [^{}"\r\n] | string | interpolation )* '}'
color       = black white red green blue yellow cyan magenta gray orange purple transparent
keywords    = let fn type if else match for in fold use mount as extern when is static-assert true false None
`set`       is a keyword only where a set rule can start (the name `set` followed by another name);
            anywhere else it is an ordinary name, so `fn set(...)` and `set(1)` still work
'_'         = the wildcard, on its own (`_x` is a name)
'-'         = BIN_MINUS when whitespace is on BOTH sides (`a - b`), otherwise unary MINUS
operators   = |> <| || && ?? == != <= >= < > ! + - * / % => = ... .. ..= . ?. , : ? # | ( ) { } [ ]
              += -= *= /= %=
```

`>>` and `<<` are two tokens each (`>` `>` and `<` `<`, with nothing between them), so that
`Seq<Seq<Px>>` closes both lists. Where an operator is expected the parser puts them back together
as the composition operators.

A lone `}` in a string is plain text; only `{` starts an interpolation. The text between the braces of
an interpolation is parsed as one expression, on its own (see [Strings](#strings)).

## Declarations

```text
source       = item*
item         = directive* ( typeDecl | fnDecl | externDecl | useDecl | mountDecl | binding )
             | setRule | staticAssert                           no directives on these two
binding      = 'let' ( name | recordPattern | tuplePattern ) ( ':' type )? '=' expression
             | name '=' expression                              redefinition
typeDecl     = 'type' Name ( '<' Name ( ',' Name )* '>' )? '=' type
fnDecl       = 'fn' name '(' params? ')' ( ':' type )? '=>' ( setRule* expression | '???' )
externDecl   = 'extern' string? 'fn' cName '(' externParams? ')' ':' type ( '=>' expression )?
useDecl      = 'use' string ( 'as' ( name | Name ) )?
mountDecl    = 'mount' ( name | Name )
setRule      = 'set' name '(' uiArgs? ')'                       `set button(fill: black)`
staticAssert = 'static-assert' '(' expression ( ',' string )? ','? ')'
params       = param ( ',' param )* ','?
param        = ( name | tuplePattern | recordPattern ) ':' type
externParams = params ( ',' '...' )? ','? | '...'
cName        = name | Name | raw-name
directive    = '@name' ( '(' uiArgs? ')' )?
```

The top level has no bare expressions. A function's parentheses are required. `set` rules before the body
need no braces; a `let` in a body needs one (`=> { let a = 1 ... }`). The message of a `static-assert` is a
string, written plainly or with interpolation. A string with an interpolation can't be the header of a `use`
or the symbol of an `extern`.

A `use` whose header ends in `.h` is a C header (see c-interop). One ending in `.kui` is a module: the file is
found relative to the one that has the `use`, or in the standard library when the path starts with `std/` (the
folder named by `$KURA_STD`). Its name is the `as` name, or the file's base name.

`use` lines come first in a file, then `mount` lines, then everything else: a `use` after a `mount`, or a `mount`
after any other declaration, is an error. `mount inv` puts the module a `use` named `inv` into the program: the member
`inv.Message` of `Message`, the field `inv: inv.State` of `State`, `inv: inv.init()` in the record `init` returns, an
arm `inv.Message => ...` first in the `match msg` of `update`, and `inv.view(state.inv)` where `#inv` is. It is an error
where the code is not already that shape (`kura explain K0052`).

A `typePattern` is only the pattern of a `match` arm. It stands for an arm for each variant of the type, and in the
arm the matched variable is the variant that matched, so that it can be given to the module's own functions.

A destructuring `let` has a pattern where the `name` would be:

```text
let { message, status: code, ...rest } = r
let (x, y) = point
let (head, ...tail) = items
```

A parameter can be taken apart the same way where it is declared. The type is still required, and is of the
whole parameter; the names of the pattern are what the body sees. A record pattern here has no type name
(`Point { x }: Point` is an error). `extern` functions take the same parameters.

```text
fn dist((x1, y1): (Float, Float), { x: x2, y: y2 }: Vec2): Float => ...
fn first((head, ...tail): (Int, Int, Int)): Int => head
```

`???` as the whole body of a function is a TODO: it parses, and the function panics with "function `f` is not
implemented" when it is called.

## Types

```text
type         = typeMember ( '|' typeMember )*
typeMember   = Name '(' type ')'                       variant with a payload
             | Name typeArgs?                           named type
             | ( name | Name ) '.' cName typeArgs?      from a `use`d header, or `c.int` and friends
             | 'None'
             | '{' ( field ( ',' field )* ','? )? '}'   record type
             | parenType
parenType    = '(' ( type ( ',' type )* ','? )? ')' '=>' type   function type: `(Int, Int) => Int`, `() => Int`
             | '(' type ',' ( type ( ',' type )* ','? )? ')'     tuple type: `(Int, String)`, `(Int,)`
             | '(' type ')'                                      grouping: just that type
field        = name '?'? ':' type
typeArgs     = '<' type ( ',' type )* '>'
```

What follows the `)` decides. A `=>` makes a function type. Otherwise two or more types, or one with a trailing
comma, make a **tuple type**, and a single type without a comma is only parenthesized. `()` on its own is an
error (use `None`). Tuples nest, `((Int, Int), String)`, and can be members of a union, `Int | (Int, Int)`.

In a function's **return type** a `(...)` is never a function type, anywhere outside another pair of
parentheses (inside `<...>` and `{...}` as well), because the `=>` after it is the function's own. To return a
function type, wrap it: `fn make(): ((Int) => Int) => (x) => x`, `fn all(): Seq<((Int) => Int)> => []`. The same
holds for the return type of an `extern` function.

## Expressions

Operators, loosest to tightest:

| level | operators                                                              | associativity                                                |
| ----: | ---------------------------------------------------------------------- | ------------------------------------------------------------ |
|     0 | `x \|> stage`, `f <\| x`: the pipes                                    | `\|>` left, `<\|` right; the two can't be mixed in one chain |
|     1 | `>>` `<<`: composition                                                 | left                                                         |
|     2 | `a..b` `a..=b` `a..` `..b` `..=b`: ranges                              | none                                                         |
|     3 | `??`                                                                   | right                                                        |
|     4 | `\|\|`                                                                 | left                                                         |
|     5 | `&&`                                                                   | left                                                         |
|     6 | `x is pattern`                                                         | left                                                         |
|     7 | `==` `!=`                                                              | left                                                         |
|     8 | `<` `<=` `>` `>=`                                                      | left                                                         |
|     9 | `+` and BIN_MINUS                                                      | left                                                         |
|    10 | `*` `/` `%`                                                            | left                                                         |
|    11 | prefix `-` `!`                                                         |                                                              |
|    12 | postfix `.member` `?.member` `(args)` `?.(args)` `[index]` `?.[index]` | left                                                         |

```text
expression   = operation ( pipe )*                              pipes of one direction only
pipe         = '|>' stage | '<|' operation
operation    = compose
compose      = range ( ( '>>' | '<<' ) range )*
range        = coalesce ( ( '..' | '..=' ) coalesce? )?
             | ( '..' | '..=' ) coalesce?
coalesce     = or ( '??' coalesce )?
or           = and ( '||' and )*
and          = is ( '&&' is )*
is           = equality ( 'is' pattern )*
equality     = comparison ( ( '==' | '!=' ) comparison )*
comparison   = additive ( ( '<' | '<=' | '>' | '>=' ) additive )*
additive     = multiplicative ( ( '+' | BIN_MINUS ) multiplicative )*
multiplicative = unary ( ( '*' | '/' | '%' ) unary )*
unary        = ( '-' | '!' )* postfix
postfix      = primary ( '.' member | '?.' member | args | '?.' args | index | '?.' index )*
args         = '(' ( arg ( ',' arg )* ','? )? ')'
arg          = '_' | expression                                 a whole-argument `_` is a placeholder
index        = '[' expression ']'                               the index may be a range: a slice
member       = name | Name | raw-name | keyword | color
```

A `..` that begins a line does not continue the line before it, and neither does a `[`; they start something
new (a match arm, a Seq). A range's end is left out when what follows can't start an expression.

### Pipes and placeholders

```text
stage        = operation                                        what is piped into
```

After `|>`, the stage is read as an `operation` (level 1 and tighter) and then has one of two meanings:

* It contains a `_`: `10 |> add(_, 10)`, `x |> _ + 1`. Every `_` in the stage is the piped value,
  which is computed once. (A `_` that is a whole argument of an *inner* call counts too: `x |> f(g(_))`.)
* It has no `_` and is a call whose callee is a name, a `Name`, a `name.member` chain or a parenthesized
  expression: `x |> f(y)` is `f(x, y)`, and `payload |> Click()` is `Click(payload)`. Anything else, such
  as `x |> f` or `x |> 1 + 2`, is an error.

Outside a pipe stage a `_` is only allowed as a whole argument of a call, where it makes a partial
application: `add(_, 10)` is a function waiting for its first argument. `f <| x` applies the function on
its left to `x`; `f <| g <| x` is `f(g(x))`.

### Primary expressions

```text
primary      = number | string | 'true' | 'false' | 'None' | unit | color
             | name | Name | '_'                                '_' only where the rules above allow it
             | seq | comprehension
             | record | recordUpdate | block
             | ifExpr | whenExpr | matchExpr | forExpr
             | '(' ( lambdaParam ( ',' lambdaParam )* ','? )? ')' '=>' expression      lambda
             | '(' expression ')'
             | tuple
             | uiElement
seq          = '[' ( expression ( ',' expression )* ','? )? ']'
comprehension = '[' expression 'for' forHead ']'                no `fold`
tuple        = '(' tupleElem ',' ( tupleElem ( ',' tupleElem )* ','? )? ')'
tupleElem    = expression | '...' expression                    a spread: `(...a, 0)` is a's elements, then 0
lambdaParam  = name | tuplePattern | recordPattern              `((a, b), c) => a + b + c`; lambda parameters take no types
```

`(` starts a **lambda** when the matching `)` is followed by `=>` (except in a guard, see below). Otherwise it
starts a **tuple** when there are two or more elements or one followed by a comma, `(1, 2)`, `(1,)`, and
is grouping when it is one expression, `(x)`. `()` is an error (use `None`), and so is a spread with nothing
else, `(...a)`: write `(...a,)` for a tuple that is a's elements. A tuple holds any expressions, so tuples nest
and can hold records, Seqs and lambdas. There is no `t.0`: a tuple is taken apart with a tuple pattern.

`{` starts

* a **record** when it is followed by `}`, `...`, `name :` or `name ,`;
* a **record update** when it is followed by `name ( '.' member )* |`;
* otherwise a **block**.

So `{ x }` is a block that returns `x`, and `{ x, }` is a record with one punned entry.

```text
record       = '{' ( recordEntry ( ',' recordEntry )* ','? )? '}'
recordEntry  = name ':' expression
             | name                                             a pun: `{ width, height: 4 }`; the entry is `width: width`
             | '...' expression
recordUpdate = '{' path '|' updateEntry ( ',' updateEntry )* ','? '}'
path         = name ( '.' member )*
updateEntry  = path ( ':' | '+=' | '-=' | '*=' | '/=' | '%=' ) expression
block        = '{' ( binding | setRule | staticAssert | expression )* '}'     an expression, if present, is last
ifExpr       = 'if' condition block 'else' ( ifExpr | block )   `else` is required
whenExpr     = 'when' condition block                           the value is None when the condition is false
condition    = expression                                       see the `is` rule below
matchExpr    = 'match' condition '{' arm ( ','? arm )* ','? '}'                 at least one arm
arm          = pattern ( 'if' expression )? '=>' expression     the guard comes after the pattern
forExpr      = 'for' forHead ( 'fold' name '=' expression )? '=>' expression
forHead      = ( name | '_' ) ( ',' pattern )? 'in' expression ( 'if' expression )?
```

Entries of a record update that name a nested path, `player.hp -= 1`, change that field in place.
`x += v` stands for `x: <the record>.x + v`, and likewise for the other operators.

A comprehension is a `forExpr` without `fold` that builds a Seq: `[ x + 1 for _, x in s if x > 1 ]`.

### Loop bindings

The bindings of `for` follow Go:

* `for i in xs`: the single name is the **index**,
* `for i, x in xs`: the index and the element,
* `for _, x in xs`: only the element, `for i, _ in xs`: only the index.

The element may be any pattern: `for _, { x, y } in points`, `for _, (a, b) in pairs`. The index is a name or
`_`, never a pattern. Three names are an error.

### Patterns

```text
pattern      = '_' | name | 'None' | variantPattern
             | recordPattern | tuplePattern | typePattern | rangePattern | literal
typePattern  = name '.' Name                                    `inv.Message`: any variant of a type of the module `inv`
variantPattern = Name ( '(' pattern ')' )?                       the payload may be a tuple: `Some((a, b))`
recordPattern  = Name? '{' ( fieldPattern ( ',' fieldPattern )* ','? )? '}'
fieldPattern   = name ( ':' pattern )?                           without the `:`, the field binds its own name
               | '...' name?                                    the rest of the fields; last
tuplePattern   = '(' ( tupleElemPat ( ',' tupleElemPat )* ','? )? ')'
tupleElemPat   = pattern
               | '...' name?                                    the elements no other position takes
literal        = '-'? ( number | unit | color ) | string | 'true' | 'false'
rangePattern   = rangeEnd ( '..' | '..=' ) rangeEnd?
               | ( '..' | '..=' ) rangeEnd
rangeEnd       = '-'? ( number | unit | color )
```

`match` arms, `is`, the element of a `for`, parameters and a destructuring `let` take any pattern that can be
written there; a destructuring `let` or parameter takes a record or tuple pattern, whose parts nest any pattern.

A tuple pattern is positional: `(x, y)` binds the first two elements, `(0, y)` matches a first element of `0`.
`...` stands for however many elements are left, wherever it is: `(head, ...tail)`, `(...init, last)`,
`(first, ..., last)`. `...name` binds them as a tuple, a bare `...` skips them, and a pattern has at most
one. The name of a rest is a plain name (`..._` is not accepted; use a bare `...`). Unlike in types and
expressions, `(p)` is a tuple pattern of one element, not grouping, and `()` is the empty tuple pattern. They nest:
`((a, b), c)`, `{ pos: (x, y), ...rest }`. Strings with an interpolation aren't patterns. `Name {` starts a record pattern, except in the condition of an `if`, a
`when` or a `match`, where that `{` is the block, so `if x is Point { 1 } else { 2 }` tests `x is Point`;
parenthesize to use a record pattern there: `if (x is Point { x, y }) { ... }`.

## Strings

A string with no `{` is a plain string. Otherwise it is a template: texts and expressions in alternation,
`"x is {pos.x}"` is `"x is "`, `pos.x`, `""`. Each interpolation holds exactly one expression, which can
contain strings (and so more interpolations). `{}` and `{ a b }` are errors, and so is `{a:.2}`: format
specifiers are reserved. Tokens inside an interpolation keep their offsets in the file, so diagnostics
point into the braces.

## UI elements

```text
uiElement    = directive* '#' name ( '(' elementArgs? ')' )? ( '{' uiChild* '}' )?
elementArgs  = uiId ( ',' uiArgs )? | uiArgs                    the id is the first argument, and there is one
uiId         = ':' name                                         what the element is called: `#button(:my-button, fill: red)`
uiArgs       = uiArg ( ',' uiArg )* ','?
uiArg        = name ':' expression
             | name                                             when a comma follows: a pun, `#button(width,)`
             | '...' expression                                 the entries of a record; a later entry wins
             | expression                                       positional
uiChild      = uiElement | binding | setRule
             | string                                           a text node, `#text("...")`
             | unit                                             a spacer: `1fr`, `10px`, `50%`
             | whenExpr | ifExpr | forExpr | matchExpr
             | expression starting with a name                  a call such as `helper(1, 2)`
```

Positional arguments come last: `#text(fill: red, "hi")`. A name followed by a comma is a pun (`#button(width,)`
is `#button(width: width)`); a name that is the last argument, with no comma after it, is positional, as in
`#text(label)`. Adjacent strings stay separate text nodes.

## Context rules

These are decided by the parser from the tokens around them.

| rule                                                                                                                                              | where                                                         |
| ------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------- |
| `x-1` is a subtraction, so it needs spaces: the diagnostic says "did you mean `x - 1`?"                                                           | the lexer ends a name before a hyphen followed only by digits |
| a `[` or a `..` at the start of a line begins something new                                                                                       | postfix `[`, infix `..`                                       |
| a `(` after an operand always starts a call, **even at the start of a line**: `let t = f` then `(1, 2)` on the next line is `let t = f(1, 2)`      | postfix `(args)`                                              |
| so a match arm whose pattern starts with `(` needs a `,` after the arm before it, whatever that arm's body is; without it the `=>` is an error      | tuple patterns in `match`                                     |
| `(x)` is grouping and `(x,)` a tuple, in types and in expressions; `()` is an error there, but in a pattern `()` and `(p)` are tuple patterns        | tuples                                                        |
| in a function's return type, `(...)` is never a function type; wrap it in more parentheses                                                         | `fn f(): ((Int) => Int) => ...`                               |
| `(...)` followed by `=>` is a lambda, except in a guard (`pattern if guard =>`, `for ... if guard =>`), where the `=>` belongs to the arm or loop | lambdas                                                       |
| in the condition of `if`, `when` and `match`, `Name {` ends the pattern                                                                           | `is`                                                          |
| `_` outside a pipe stage must be a whole argument of a call                                                                                       | placeholders                                                  |
| `\|>` and `<\|` can't be mixed without parentheses                                                                                                | pipes                                                         |
| positional arguments of an element come last                                                                                                      | `#element(...)`                                               |
| a record update lists at least one field                                                                                                          | `{ p \| ... }`                                                |
| only `let` bindings, `set` rules, `static-assert`s and one final expression may be in a block                                                     | blocks                                                        |

## What the compiler builds today

The parser accepts all of the above. `ExprBuilder` turns this much into Expr IR:

* puns (in records and element arguments; directive arguments are never puns), `when`, strings as text
  children, `|>` with `_`, `<|`;
* loops over a Seq with the index, the element or both (`for i in xs`, `for _, x in xs`, `for i, x in xs`),
  also as `[ ... for ... ]`, with a guard and with `fold`;
* `s[i]`, `a?.b`, `a?.[i]` and `a?.(args)`; an index out of range panics when the program runs, and a
  constant index that can't be in range is a compile error;
* `a ?? b`, which is `match a { Some(x) => x, _ => b }`;
* `add(_, 10)` as a function of its `_`s, and `f >> g` and `f << g` as functions of one argument, where each
  operand is a stage as after a `|>`: `add(10) >> mul(2)` is `(x) => mul(add(x, 10), 2)`;
* patterns: variants, `None`, literals, ranges (`0..10`, `0..=9`, `..5`, `7..`), records (`{ x, y: 0 }`, also
  with a type name, which is only checked to exist, and nested), and guards (`pattern if guard =>`); they work
  in `match` and after `is`;
* `let { a, b: c, p: { x } } = value`, with `_` to skip a field; the names must be fields of the value;
* record updates with every operator and nested paths; a field can be updated only once per update, because
  `x += 1` means `x: <the record>.x + 1`;
* `static-assert` with a condition made of literals and of earlier `let`s that are themselves computable;
* everything that was part of v1 before. `%` now builds a modulus; it used to be built as `||`.

It reports "valid v1 syntax but the Expr IR has no node for it yet" for the rest: ranges outside
patterns, slices, `...rest` and type names in a destructuring `let`, `...rest` in a record pattern, and spacer
children.

Strings with `{...}` are built as the pieces joined with `+`, each interpolated value turned into text as it is
written (a string stays as it is). `set` rules are built into the properties of the elements below them, as the
defaults they give: see the guide on UI elements.
