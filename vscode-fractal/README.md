# Fractal Language — VS Code Extension

Language support for the [Fractal](https://github.com/SteliosKem/Fractal) programming language (`.frc` files).

## Features

- Token coloring for keywords, types, literals, operators, and decorators
- Recognition of `<define>` / `<!define>` blocks
- Decorator highlighting (`@external`, `@internal`, ...)
- Function / class / enum name capture
- Line (`//`) and block (`/* */`) comment support
- Bracket matching and auto-closing for `()`, `{}`, `[]`, `""`, `''`

## With the compiler

The extension runs the compiler's language server (`Fractal lsp`), which adds:

- errors and warnings as you type, for the whole project
- Go to Definition, Find All References, the outline and Rename Symbol
- hover: types, `///` docs, and what a keyword does

It looks for `Fractal` on the PATH; `fractal.compilerPath` in the settings
names another one. `fractal.singleFileStandardLibrary` checks files outside a
project with the standard library. After updating the compiler, run
**Fractal: Restart Language Server**. Without a compiler there's only
highlighting.

## Installing locally

From this folder, install for the current user (VS Code 1.91 or newer):

```sh
# the language client
npm install

# one-time tooling install
npm install -g @vscode/vsce

# package the extension into a .vsix
vsce package

# install into your VS Code
code --install-extension fractal-language-0.2.0.vsix
```

Or for quick iteration without packaging, symlink this folder into your
VS Code extensions directory (after `npm install`):

```sh
ln -s "$(pwd)" "$HOME/.vscode/extensions/fractal.fractal-language-0.2.0"
```

Then restart VS Code and open any `.frc` file.

## Layout

- `package.json` — extension manifest: the `fractal` language, settings and command
- `extension.js` — starts `Fractal lsp` and connects VS Code to it (plain JavaScript, no build)
- `language-configuration.json` — comments, brackets, auto-close
- `syntaxes/fractal.tmLanguage.json` — TextMate grammar (the highlighter)
