# IPSOS Edit: C editor features

`edit` now has lightweight IDE-style assistance for C source files.

## Completion

- A completion popup appears while typing an identifier.
- Suggestions include C keywords, common C library symbols, IPSOS APIs, and identifiers found in the current source file.
- `Up` / `Down` changes the selected suggestion.
- `Tab` accepts the selected suggestion. Function completions insert `()` and place the caret between the parentheses.
- `Esc` hides the suggestion popup. When no suggestion popup is active, `Tab` inserts four spaces.
- Autocomplete is suppressed inside string literals, character literals, and comments.

The completion engine is deliberately lightweight: it does not parse included header files, perform type checking, or understand arbitrary macros. Its built-in catalogue is maintained in `src/apps/edit/edit.c`; local symbols are discovered from the current file.

## Function signature hints

When the caret is inside a function call's parentheses, the status bar displays the matching built-in signature hint when one is known, for example after typing `printf(`.

## Syntax highlighting

The editor highlights:

- C language keywords and common integer types;
- function calls;
- uppercase macro-like identifiers;
- numeric literals;
- strings and character literals;
- `//` comments and multiline `/* ... */` comments;
- preprocessor lines such as `#include` and `#define`.

## Existing editing shortcuts

- `F2`: save
- `F1`: show/hide help
- `Esc`: close; unsaved documents require confirmation
- Arrow keys, `Home`, `End`, `Page Up`, `Page Down`: navigation
- `Insert`: toggle insert/overwrite mode
- `Delete` / `Backspace`: delete
- `Enter`: newline with automatic indentation
- `Tab`: completion or four-space indentation
- `{`, `(`, `[`, quotes: automatic matching closer insertion

## Current limitations

- One document at a time.
- Editor buffer limit remains 64 KiB.
- Suggestions are lightweight lexical matches, not a full language server or compiler diagnostics.
- Built-in signatures are a curated catalogue; not every function in every header is indexed yet.
- The update was compiled and self-host linked with the embedded TCC. Interactive QEMU behavior still needs runtime verification.
