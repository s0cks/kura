# The standard library

Modules that ship with Kura, in plain `.kui` files. A program uses one with a
`use` whose path starts with `std/`:

```kura
use "std/counter.kui"
mount counter
```

## Where it is found

`std/` stands for a folder, and that folder is named by the `KURA_STD`
environment variable. Kura does not look anywhere else: a library that is not
where it was told to be would silently be some other file.

```sh
export KURA_STD=/usr/local/share/kura/std
```

The folder is this one. `cmake --install` puts it at `<prefix>/share/kura/std`.
A language server started by an editor reads `KURA_STD` from the editor's
environment, or from the `stdRoot` initialization option.

A path that starts with `std/` stays inside the folder; `std/../x.kui` is an
error, not a way out.

## How a module is written

- **One module is one file**, directly in this folder: `std/<name>.kui`. The
  name is lowercase, with `-` between words, and it is what the module is called
  where it is used (`use "std/counter.kui"` gives `counter`).
- **A module that is a piece of UI follows the UI contract**, the same five parts
  as a program, so it can be mounted:

  ```kura
  type State = ...
  type Message = ...
  fn init(): State => ...
  fn update(msg: Message, state: State): State => ...
  fn view(state: State): Node => ...
  ```

  A module that is not a piece of UI (types, helpers) has whatever it needs and
  is used by name: `use "std/color.kui"`, then `color.Rgb`.
- **A module imports other standard modules by their `std/` path**, never by a
  relative path, so that it means the same wherever it is used from.
- **No module imports its importer**, directly or not: a cycle is an error.
- **Everything is documented** in the comment above it: what it is for, and for
  a UI module, what the program has to give it (a size, a place in `view`).

`tests/module` checks that every module here that has the UI contract can be
mounted.
