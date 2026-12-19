# Fractal Language — VS Code Extension

Syntax highlighting for the [Fractal](https://github.com/SteliosKem/Fractal) programming language (`.frc` files).

## Features

- Token coloring for keywords, types, literals, operators, and decorators
- Recognition of `<define>` / `<!define>` blocks
- Decorator highlighting (`@external`, `@internal`, ...)
- Function / class / enum name capture
- Line (`//`) and block (`/* */`) comment support
- Bracket matching and auto-closing for `()`, `{}`, `[]`, `""`, `''`

## Installing locally

From this folder, install for the current user:

```sh
# one-time tooling install
npm install -g @vscode/vsce

# package the extension into a .vsix
vsce package

# install into your VS Code
code --install-extension fractal.fractal-language-0.1.0.vsix
```

Or for quick iteration without packaging, symlink this folder into your
VS Code extensions directory:

```sh
ln -s "$(pwd)" "$HOME/.vscode/extensions/fractal.fractal-language-0.1.0"
```

Then restart VS Code and open any `.frc` file.

## Layout

- `package.json` — extension manifest, registers the `fractal` language
- `language-configuration.json` — comments, brackets, auto-close
- `syntaxes/fractal.tmLanguage.json` — TextMate grammar (the highlighter)
