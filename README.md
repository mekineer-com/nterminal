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

On Linux, install the XCB and XCB RES development files (`libxcb-dev` on Alpine). NTerminal uses X11 to check that a clipboard update came from the Codex window you selected text in.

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

### Editor shortcuts

Right-click the lower editor and uncheck **Terminal keys** to use `Ctrl+C`
and `Ctrl+V` for Copy and Paste in the terminal. Choose **Interrupt (Break)**
to interrupt a command or send Esc to Claude Code or Codex. With the editor
hidden, right-click the terminal and look below **Clear Active Terminal**.
Check **Terminal keys** again to use the shortcuts in Preferences.

With **Terminal keys** unchecked:

- In the lower editor, `Ctrl+X` cuts, `Ctrl+Z` undoes and either `Ctrl+Y`
  or `Ctrl+Shift+Z` redoes.
- In Claude Code and Codex, `Ctrl+Z` undoes edits to the prompt. Codex
  also supports `Ctrl+Shift+Z` for Redo. `Ctrl+X` does nothing in either
  agent. If nano runs inside an agent, use F2 to exit.
- `Ctrl+V` pastes an image into Claude Code or Codex when the clipboard has
  an image but no text. Text takes priority.
- Inside tmux or SSH, NTerminal can't identify the agent. `Ctrl+Z` can
  still suspend the program there.

## Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+Enter` | From the editor, replace the current terminal input with the selection (or the whole draft) and submit. Unselected text stays in the editor. |
| `Ctrl+Numpad Enter` | Same as above |
| `Ctrl+Shift+Up` | Move focus to the terminal. If text is selected in the editor, insert it at the terminal cursor without submitting. Use `Ctrl+A` first to insert the whole draft. In programs without bracketed paste, one line transfers without its final newline; multiple lines stay in the editor. |
| `Ctrl+Shift+Down` | Pull terminal selection into editor |
| `F6` | Hide or show the lower editor |

When Grok Build has terminal focus, `Esc` sends the `Ctrl+C` event Grok uses to
cancel its current turn. Other CLIs and the compose editor keep normal `Esc` behavior.

### Selecting and dragging text

When Claude Code or Codex is running in fullscreen mode, drag to highlight text.
Then drag the highlight into another terminal, press `Ctrl+Shift+Down` to insert
it in the editor, or use **Copy Selection** to copy it. All three use the
original text without extra line breaks or quote bars. Dragging and transferring
text from Codex also update the desktop clipboard. In Claude Code, only Copy does.

Copy and `Ctrl+Shift+Down` also work after double-clicking a word, triple-clicking
a line, scrolling, or adjusting the highlight with the keyboard. To drag that
text elsewhere, first drag across it to highlight it again.

To select the text as displayed, hold **Shift** while highlighting and release
it before dragging. Grok Build requires this method. In a shell or Codex
Scrollback, drag normally.

To turn this feature off, uncheck **Preferences > Behavior > Copy and drag
selections from Claude Code and Codex**.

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
| `lib/qtermwidget/` | Vendored patched QTermWidget submodule |

## Known Limitations

- Window-edge resize still triggers one redraw after coalesced resize scheduling.
- Claude Code can clear its own scrollback; unlimited local scrollback does not prevent this.

## Upstream Base

NTerminal is based on:

- [LXQt QTerminal](https://github.com/lxqt/qterminal)
- [QTermWidget](https://github.com/lxqt/qtermwidget)
