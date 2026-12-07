# NTerminal

NTerminal is a QTerminal fork that adds a compose editor for drafting multi-line input before sending it to terminal apps. It is tuned for Claude Code, Codex CLI, Grok Build, and plain shells.

This README is the quick operator guide. For implementation details, design rationale, and edge-case behavior, see [NTERMINAL_MAINTAINER_NOTES.md](NTERMINAL_MAINTAINER_NOTES.md).

Questions and design ideas: [Discussions](https://github.com/mekineer-com/nterminal/discussions). Bugs: [Issues](https://github.com/mekineer-com/nterminal/issues).

Who should read what:
- `README.md` (this file): how to install, run, and use compose mode.
- `NTERMINAL_MAINTAINER_NOTES.md`: why behavior is implemented this way and where to patch safely.

## Quick Start

Clone with submodules:

```sh
git clone --recurse-submodules https://github.com/mekineer-com/nterminal.git
cd nterminal
```

If already cloned without submodules:

```sh
git submodule update --init
```

Build:

Qt 6.10.3 needs the [native-drag lifecycle patch](test/qt6-native-drag.patch)
to prevent a completed editor drag from starting again on a later click.
See [runtime and build notes](test/native-qt-drag.md) before building against
unpatched Qt. The compose editor uses Qt's own drag engine.

```sh
mkdir build && cd build
cmake ..
make -j$(nproc)
```

Enable compose mode at launch with `NTERMINAL_COMPOSE=1`.

## Compose Mode

- Startup: compose editor is visible at bottom and focus starts in terminal.
- Auto-grow limit: 12 lines by default (`NTERMINAL_COMPOSE_MAX_LINES` to override).
- Raw input toggle: `F6` (hide editor and type directly into terminal).
- Incoming text keeps its spacing by default. Set `CleanIncomingText=true` under
  `[General]` in `~/.config/qterminal.org/qterminal.ini` to clean pasted text,
  external drops, and Ctrl+Shift+Down transfers. Cleanup rejoins long wrapped
  prose in marked agent replies. Mixed prose and lists or code keep their line breaks.
  Moving text within the same editor never applies cleanup.
- Editor right-click: **Clean up spacing** applies the terminal-selection
  cleanup to highlighted text, or the whole editor if nothing is selected.
  Undo restores the original text.

### Editor Reflex Safety (`Ctrl+Z`)

If you are used to editor shortcuts, `Ctrl+Z` in a terminal can suspend the app by mistake.  
Remap terminal control keys in your shell startup files (for example `~/.profile` and `~/.bashrc`):

```sh
stty intr ^X
stty susp ^]
```

- `Ctrl+X` becomes interrupt (`SIGINT`) instead of `Ctrl+C`.
- `Ctrl+]` becomes suspend (`SIGTSTP`) instead of `Ctrl+Z`.
- Open a new terminal tab/window after changing these lines.

## Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+Enter` | From the editor, replace the current terminal input with the selection (or the whole draft) and submit. Unselected text stays in the editor. |
| `Ctrl+Numpad Enter` | Same as above |
| `Ctrl+Shift+Up` | Insert the selection (or the whole draft) at the terminal cursor without submitting. In programs without bracketed paste, one line transfers without its final newline; multiple lines stay in the editor. |
| `Ctrl+Shift+Down` | Pull terminal selection into editor |
| `F6` | Toggle compose/raw mode |

When Grok Build has terminal focus, `Esc` sends the `Ctrl+C` event Grok uses to
cancel its current turn. Other CLIs and the compose editor keep normal `Esc` behavior.

### Selection Note (`Ctrl+Shift+Down`)

In Claude Code fullscreen TUI, use **Shift+drag** to create a terminal-level selection before `Ctrl+Shift+Down`. In plain shells, normal drag works.

Grok Build also captures mouse input. Use **Shift+drag**, then `Ctrl+Shift+Down`.
Grok's own mouse/keyboard highlight is not a terminal selection and cannot be
read by this shortcut. Fullscreen alone does not determine selection ownership.

For Codex CLI, **Scrollback** mode supports NTerminal's normal selection and
drag-to-editor workflows. Codex's newer **Fullscreen** mode owns mouse selection:
**Shift+drag** creates a terminal-level selection for `Ctrl+Shift+Down`, but
dragging selected text into the compose editor remains unresolved (tested with
Codex 0.159.3). Disabling Codex auto-copy does not restore terminal-owned selection.
Choose Scrollback with Codex's `/tui` command, then exit and resume Codex.

## CLI Compatibility

NTerminal has internal compatibility paths for Claude Code, Codex CLI, Grok Build, and normal shells.
Users should only need the compose shortcuts above.

Implementation details live in [NTERMINAL_MAINTAINER_NOTES.md](NTERMINAL_MAINTAINER_NOTES.md).

## Vendored QTermWidget Patches

NTerminal uses [our QTermWidget fork](https://github.com/mekineer-com/qtermwidget).

- **Resize:** shrinking the window keeps the scroll position ([#638](https://github.com/lxqt/qtermwidget/pull/638)). The fork also batches resize notifications and keeps the cursor inside the resized screen.
- **Paste:** dropped text and file paths respect bracketed paste, including when the text contains a zero byte ([#704](https://github.com/lxqt/qtermwidget/pull/704)). Transfers from the editor to the terminal use the same paste markers.
- **Selection:** dragging past text and crossing a line break have different endings ([#703](https://github.com/lxqt/qtermwidget/pull/703)); selecting empty scrollback columns no longer copies the preceding letter ([#705](https://github.com/lxqt/qtermwidget/pull/705)). Locally, a drag can also start just past a full row, reversing an auto-scroll drag keeps its starting point, and transferring a selection starts with the same text as Copy before any optional cleanup.

## Architecture

| File | Purpose |
|------|---------|
| `src/compose.cpp` | Compose editor, CLI detection, submit/transfer/clear |
| `src/compose.h` | `ComposeInput` class |
| `src/updatecheck.cpp` | GitHub release update checker |
| `lib/qtermwidget/` | Vendored patched QTermWidget submodule |

## Known Limitations

- Window-edge resize still triggers one redraw after coalesced resize scheduling.
- Claude Code can clear its own scrollback; unlimited local scrollback does not prevent this.

## Upstream Base

NTerminal is based on:

- [LXQt QTerminal](https://github.com/lxqt/qterminal)
- [QTermWidget](https://github.com/lxqt/qtermwidget)
