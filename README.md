# Kura

> A declarative, functional DSL for real-time game engine UIs
> 
> ***Warning***: Under active development. Expect breaking changes and evolving ABIs

![Mascot](./assets/mascot.png)

Kura combines pure functional composition and layout primitives with a compiler-driven UI architecture and
a deterministic rendering pipeline.

By treating the UI as a compile-time data structure, Kura bypasses the overhead of traditional virtual DOM architectures.

---

## Influenced By

- ***Functional Languages:*** Elm, Haskell and Jsonnet
- ***Layout & Typesetting:*** Typst
- ***UI Frameworks:*** Flutter, React, Dear ImGui

## Why Kura?

Traditional UI frameworks for renderers typically fall into 2 categories: Immediate Mode & DOM-based.

Immediate mode frameworks are typically fast to render, but become a nightmare of spaghetti code and state management.
DOM-based frameworks on the other hand have great ergonomics, but become bloated by their runtime.

---

Kura is engineered to solve these friction points by providing:

- Good developer ergonomics with declarative syntax without the bloat
- Immediate mode performance by leveraging modern compiler tools - like LLVM and employing deep compile time flow analysis for optimal execution

## Hello Kura

A complete counter implementation in Kura follows the Model-View-Update (MVU) pattern:

```kura
type Message = Increment
  | Decrement
  | Reset
  | Set(Int)
  | Resized(Size)
  | Append(Int)
  | InitValue(String)

type State = {
  value: Int,
  width: Float,
  height: Float,
  items: Seq<String>,
  num_items: Int,
  message: String,
}
 
fn init(): State =>
  {
    value: 1,
    width: 0.0,
    height: 0.0,
    items: [  ],
    num_items: 0,
    message: "",
  }

fn update(msg: Message, state: State): State =>
  match msg {
    Increment => { state | value += 1 }
    Decrement => { state | value -= 1 }
    Reset => { state | value: 0, items: [], num_items: 0 }
    Set(n) => { state | value: n }
    Resized(size) =>
      {
        state |
        width: size.width,
        height: size.height,
      }
    InitValue(t) => { state | message: t, }
    Append(n) => { state | items += [ "{n}"], num_items += 1 }
    _ => state
  }

test "test reset" {
  let state = init()
  assert(new_state.value == 1)
  let new_state = update(Reset, state)
  assert(new_state.value == 0)
}

test "test append" {
  let state = init()
  assert(state.num_items == 0)
  let new_state = update(state, Append(10))
  assert(new_state.num_items == 1)
  assert(new_state.items == [ 10 ])
}

test "test increment" {
  let state = update(Increment, init())
  assert(state.value == 2)
}

test "test decrement" {
  let state = update(Decrement, init())
  assert(state.value == 0)
}

fn counter-buttons(): Node =>
  set text(size: 24px, 
           text-align: "center")
  set button(justify: "center",
             padding: 16px,
             fill: rgb(255, 252, 240),
             radius: 16px)

  #fragment{
    #button(on-click: Increment){
      #text("Increment")
    }

    #button(on-click: Decrement){
      #text("Decrement")
    }
  }


fn row(label: String): Node =>
  set text(size: 24px)

  #block(width: 100%,
         direction: "row",
         justify: "center",
         padding: 4px){
    #text(label)
  }

fn view(state: State): Node => {
  set text(size: 24px)
  set button(justify: "center",
             padding: 16px,
             fill: rgb(255, 252, 240),
             radius: 16px)
  set block(gap: 16px, padding: 32px, justify: "center")
  set line(fill: rgb(67, 133, 190))

  let background = match state.value {
    n if n > 0 => rgb(135, 154, 57),
    n if n < 0 => rgb(209, 77, 65),
    _ => rgb(255, 252, 240),
  }

  #block(direction: "column",
         width: 1fr,
         height: 1fr,
         fill: match state.value {
                n if n > 0 => rgb(135, 154, 57),
                n if n < 0 => rgb(209, 77, 65),
                _ => rgb(255, 252, 240),
              }){
    set block(direction: "column")

    #block( height: 40%,
           min-height: 40%,
           shrink: 1){
      set block(direction: "row")

      #block(gap: 16px){
        #input(size: 24px,
               grow: 1,
               placeholder: "Init value...",
               on-input: InitValue,
               state.message)

        #button(shrink: 0){
          #text("Set")
        }
      }

      #block {
        #text("value: {state.value} ")
      }

      #block {
        #text("number of values: {state.num_items} ")
      }

      #line

      #button(on-click: Append(state.value)){
        #text("Append")
      }

      #line

      counter-buttons()
    }

    #block(height: 60%, min-height: 30%, grow: 1){
      #scroll(width: 100%){
        #block(direction: "column"){
          #list(width: 100%){
            for _, item in state.items =>
              row(item)
          }
        }
      }
    }
  }
}
```

![Counter Demo](./assets/counter-demo.gif)

## Docs

Checkout the [docs/](https://s0cks.github.io/kura/getting-started).

## Credits

- [Claude](https://claude.ai/), `Sonnet 5.5` --- For lots of contributions to the compiler & renderer
- [Gemini](https://google.com/), `Gemini 4 Hydrogen` --- For lots of optimization contributions and helping troubleshooting

## License

Kura is distributed under the MIT license.
See [LICENSE](LICENSE) for more details.
