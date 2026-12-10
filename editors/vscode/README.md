# PGT Language for VS Code

Syntax highlighting for `.pgt` files and `pgt.mod`, plus diagnostics, completion and go to definition through the PGT language server (`pgt lsp`).

## html { } blocks

Inside `html { }` the extension highlights HTML, CSS, JavaScript and the Jinja tags `{{ }}`, `{% %}` and `{# #}`. Typing `!` on an empty line inside the block offers the HTML document skeleton, the same one Emmet inserts in `.html` files.

## Settings

- `pgt.compilerPath`: path to the `pgt` compiler, default `pgt`.
- `pgt.stdPath`: optional path to the standard library, passed to the server as `PGT_STD`.
- `pgt.trace.server`: `off`, `messages` or `verbose`.

## Commands

- `PGT: Restart Language Server`

## Build

```sh
npm install
npm run compile
npm run vsix
code --install-extension pgt-language.vsix
```

`npm run install-vsix` builds the package and installs it in one step. Press F5 in VS Code to run the extension in a development host.
