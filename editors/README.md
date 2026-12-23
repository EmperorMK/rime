# Rime editor support

`rime.tmLanguage.json` is a TextMate grammar for the Rime language (`source.rime`,
file extension `.rime`). It is derived from the compiler's own lexer
(`compiler/lexer/lexer.cpp`, `compiler/lexer/lexer.hpp`), so keywords, operators
and literals match what the compiler actually accepts.

## VS Code

VS Code cannot load a grammar from settings alone; it needs a language
contribution. The lightest route is a tiny local extension:

1. Create a folder, e.g. `rime-vscode/`, containing the grammar and a `package.json`:

   ```json
   {
     "name": "rime-vscode",
     "version": "0.1.0",
     "engines": { "vscode": "^1.60.0" },
     "contributes": {
       "languages": [
         { "id": "rime", "aliases": ["Rime", "rime"], "extensions": [".rime"] }
       ],
       "grammars": [
         {
           "language": "rime",
           "scopeName": "source.rime",
           "path": "./rime.tmLanguage.json"
         }
       ]
     }
   }
   ```

2. Copy `editors/rime.tmLanguage.json` next to it.
3. In VS Code: `Developer: Install Extension from Location...` and pick the folder,
   then reload the window.

If a Rime extension is already installed, you can at least associate stray
files with it in `.vscode/settings.json`:

```json
{
  "files.associations": { "*.rime": "rime" }
}
```

## Sublime Text

Sublime uses its own `.sublime-syntax` format but ships a converter:

1. Install `PackageDev`.
2. Put `rime.tmLanguage.json` in a package folder, e.g. `Packages/Rime/`.
3. Run `PackageDev: Convert to Sublime Syntax` (or `New Syntax from ...`) on the
   grammar, then open a `.rime` file and pick the Rime syntax from the status bar.

Sublime also accepts TextMate grammars placed in a package for basic
highlighting, but the converted `.sublime-syntax` gives better results.

## GitHub

GitHub only highlights a language if `github/linguist` knows it, which requires a
PR to [github/linguist](https://github.com/github/linguist) adding Rime to
`languages.yml` plus sample files. Until that lands, the interim workaround is a
`.gitattributes` entry (already used in the Scooa repo):

```gitattributes
*.rime linguist-language=Rust
```

This borrows Rust's highlighter on GitHub; it is approximate, not authoritative.
