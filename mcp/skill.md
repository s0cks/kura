# Kura Language Skill Card (`SKILL.md`)

Kura (`.kui`) is a statically typed, purely functional, declarative UI DSL for real-time game engines that compiles to native code via LLVM. UI trees are compiled into flat sequences of render
commands with no virtual DOM.

## 1. Toolchain & Self-Verification Loop

Always verify generated `.kui` code using the `kurac` toolchain (or MCP tools):

* `kurac check <file.kui>` — Parse, type-check, and run purity/escape/ARC analysis.
* `kurac lint <file.kui>` — Run static linter rules.
* `kurac fmt <file.kui>` — Format code to canonical style.
* `kurac test <file.kui> [--filter <str>] [--fail-fast]` — Execute inline `test "..."` blocks and concept `law` checks.
* `kurac run <file.kui> <fn> [args...]` — JIT-compile and run a function with the headless renderer.
* `kurac explain <code>` — Look up detailed diagnostics and runnable examples (e.g., `E0037`, `K0052`).

---

## 2. Lexical & Structural Rules

* **No semicolons or statement terminators:** `let a = 1 let b = 2` is valid.
* **Identifiers:**
  * Values, functions, fields, and UI props use **kebab-case** or snake_case: `clamp-int`, `on-click`, `num_items`.
  * **Gotcha (`x-1`):** A hyphen followed *only* by digits ends the identifier (`x-1` lexes as `x` minus `1`; `pos-2d` is one identifier).
  * Types and sum-type variants use **PascalCase** without hyphens: `State`, `Message`, `SelectSlot`.
* **Top-level declaration order is strict:**
  1. `use "..." [as alias]` (must come first)
  2. `mount <module>` (must come after `use` and before everything else)
  3. `type`, `concept`, `fn`, `extern fn`, `let`, `test`, `benchmark`, `set`, `static-assert`, `ghost` / `~` blocks
* **Blocks & Expressions:** `{ ... }` is a block whose value is its **last expression**. `if cond { ... } else { ... }` always requires an `else` branch; use `when cond { ... }` for
  optional/conditional UI children (evaluates to `None` when false).

---

## 3. Types, Records, Tuples & Unions

* **Primitives & Units:** `Int`, `Float`, `Bool`, `String`, `None`, `Node`, `Seq<T>`, `Bind<T>`, `Optional<T>` (`T?`), raw pointers (`T*`, `T*?`).

* **Layout units & colors:** `24px`, `100%`, `1fr`, `rgb(r, g, b)`, and named colors (`black`, `white`, `red`, `green`, `blue`, `yellow`, `cyan`, `magenta`, `gray`, `orange`, `purple`, `transparent`).

* **Algebraic Data Types (Tagged Unions):**

  ```kura
  type Tab = Inventory | Crafting | Logs
  type Message = SelectSlot(Int) | Resized(Size) | Reset
  ```

* **Records & Functional Updates:**

  ```kura
  type Item = { name: String, count: Int }
  let sword = { name: "Iron Sword", count: 1 }
  let punned = { width:, height: }              // shorthand for { width: width, height: height }
  let updated = { state | hp: 10, count += 1 }  // functional record update (supports :, +=, -=, *=, /=, %=)
  ```

* **Tuples:**
  * `(a, b)` and `(a,)` are tuples; `(a)` is grouping; `()` is an **error** in types and expressions (use `None`).
  * **No `.0` tuple indexing:** Destructure tuples with patterns (`let (x, y) = pos`, `(head, ...tail)`).

* **Second-Class Types (`&T` and `Bind<T>`):** Allowed in function parameters and local bindings, and auto-dereference on `.member` access, but **cannot** be returned from functions or stored inside
  records, tuples, variants, or `Seq<T>`.

* **Function Return Types:** If a function returns a function type, wrap it in parentheses: `fn make(): ((Int) => Int) => (x) => x`.

---

## 4. Functions, Pipes & Pattern Matching

* **Function syntax (`=>`):**

  ```kura
  fn add(a: Int, b: Int = 0): Int => a + b
  ```

* **Pipes (`|>` and `<|`) & Placeholders (`_`):**
  * Forward pipe injects into the first argument by default: `x |> f(y)` means `f(x, y)`.
  * Use `_` to place the piped value elsewhere: `10 |> add(_, 20)` or `x |> _ + 1`.
  * Do **not** mix `|>` and `<|` in the same expression without parentheses.
  * Outside pipes, `_` as a whole call argument creates a partial application: `add(_, 10)`.

* **Loops (`for`):** Go-style index/value binding:

  ```kura
  for i in xs => ...           // i is the index
  for i, item in xs => ...     // index and element
  for _, item in xs => ...     // element only
  [ x * 2 for _, x in xs if x > 0 ] // list comprehension
  ```

* **Pattern Matching (`match` and `is`):**
  * `match` arms use `pattern [if guard] => expr`.

  * **Comma gotcha:** If a `match` arm's pattern starts with `(`, put a trailing `,` on the preceding arm so `(` isn't parsed as a function call on the previous arm's body:

    ```kura
    match pair {
      (0, y) => y,
      (x, _) => x,
    }
    ```

  * In `if` / `when` / `match` conditions, `x is Variant` stops before `{`; parenthesize record patterns: `if (x is Point { x, y }) { ... }`.

---

## 5. Model-View-Update (MVU) & Declarative UI

Standard interactive Kura applications follow the MVU architecture (`type Message`, `type State`, `init`, `update`, `view`):

```kura
type Message = Increment | Decrement | SetText(String)
type State = { count: Int, text: String }

fn init(): State => { count: 0, text: "" }

fn update(msg: Message, state: State): State =>
  match msg {
    Increment => { state | count += 1 }
    Decrement => { state | count -= 1 }
    SetText(s) => { state | text: s }
    _ => state
  }

fn view(state: State): Node => {
  set text(size: 18px, color: white)
  set button(padding: 12px, radius: 8px, fill: rgb(67, 133, 190))

  #block(direction: "column", width: 1fr, height: 1fr, gap: 12px, padding: 24px){
    #text("Count: {state.count}")
    #input(placeholder: "Type here...", on-input: SetText, state.text)
    #button(on-click: Increment){ #text("+1") }
  }
}
```

### UI Element & Styling Rules

* **UI Elements start with `#`:** `#block`, `#text`, `#button`, `#input`, `#scroll`, `#list`, `#fragment`, `#line`.
* **Argument order:** Optional `:id` comes first (`#button(:save-btn, ...)`), followed by named/punned props (`width: 100%`, `width:`), followed by record spreads (`...props`), with
  **positional arguments strictly last** (`#text(size: 16px, "Hello")`).
* **Cascading `set` rules:** `set text(...)` and `set button(...)` apply default props to matching elements in the current block and any helper functions called from it. `set view(...)` is only valid
  at top level or at the start of `view`.
* **String Interpolation:** Single-line `"value: {expr}"` (no format specifiers like `{x:.2}`; escape literal braces with `\{` and `\}`).

---

## 6. Inline Unit Tests, Contracts & Ghost Code

* **Inline Tests:** Only compiled during `kurac test`; `assert(...)` is only legal directly inside a `test` body (not nested inside `if`/`for`/`match`).

  ```kura
  test "increment" {
    let s = update(Increment, init())
    assert(s.count == 1, "expected count to be 1")
  }
  ```

  Supported test directives: `@fail-fast`, `@should-fail`, `@should-fail("msg")`, `@should-panic`, `@skip`.

* **Contracts:** Functions and `#element` nodes support `requires`, `ensures` (`_` is the return value/element), `static-requires`, and `static-ensures`.

* **Ghost Verification (`~` / `ghost`):** `~fn`, `~let`, `~type`, `~{ ... }`, `~#element(...)`, and `~(expr)` are type-checked for verification and erased before runtime codegen. Ghost parameters
  (`~z: Int`) require `~(arg)` at call sites.

* **C FFI:** `use "stdio.h"` imports C declarations under the header's base name (`stdio.printf(...)`).
