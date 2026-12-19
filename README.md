# tmux next

Tracking fork of [tmux/tmux](https://github.com/tmux/tmux) adding modern terminal protocols, persistent popups, and scripting extensions on top of upstream tmux.

- **Full Kitty protocol support.** Native graphics, keyboard, clipboard, notifications, per-pane dynamic colors, pointer shapes, and drag and drop.
- **Attachable persistent popups.** Borrow existing panes as modal overlays with damage-tracked rendering and mouse drag fixes.
- **Scripting and server extensions.** Declarative pane ranges, [OSC 133](https://iterm2.com/documentation-escape-codes.html) command output capture, and in-place server reloads.

The `next` branch integrates all fork features and fixes on top of upstream; `master` mirrors `upstream/master`. For upstream usage, options, and license details, see [README](README) and the `tmux.1` man page.

## Building

Requires `autoconf`, `automake`, `pkg-config`, a C compiler, `yacc` or `bison`, `libevent` 2.x, and `ncurses`.

```sh
git clone https://github.com/zigai/tmux.git
cd tmux
sh autogen.sh
./configure --prefix="$HOME/.local" --enable-images
make -j2
make install
```

Omit `--enable-images` if you do not need Kitty graphics or Sixel image support.

## Features

### Kitty graphics protocol (`--enable-images`)

Full Kitty graphics support inside tmux panes, including Unicode placeholders, animated images, DCS passthrough interception, GPU crop caching, and zero-copy shared-memory frame forwarding.

![Kitty graphics protocol showing a static image and an animated GIF side by side in split tmux panes](assets/kitty-graphics.avif)

### Attachable persistent popups (`display-popup -p`)

Borrows an existing pane as a modal overlay and parks it back in its window on close without killing the running process.

![Attachable persistent popup toggling a live Python REPL without restarting it](assets/popup-attach.avif)

### Pane ranges

Declarative ranges attached to grid cells via `new-range`, `set-range`, `kill-range`, and `list-ranges`, with custom styles, text queries, copy-mode matching, and mouse hit-testing.

![Declarative styled pane ranges highlighting test output and querying ranges with list-ranges](assets/pane-ranges.avif)

### Dynamic color control ([OSC 21](https://sw.kovidgoyal.net/kitty/color-stack/))

Per-pane Kitty color control forwarding and automatic restoration across detach, respawn, and nesting.

![Per-pane OSC 21 dynamic dark and light themes side by side in split tmux panes](assets/dynamic-colors.png)

### Command output selection (`capture-pane -O`)

Selects and captures individual [OSC 133](https://iterm2.com/documentation-escape-codes.html) command output blocks in copy mode and `capture-pane` without shell prompts.

![Selecting and capturing individual OSC 133 command output blocks side by side with capture-pane -O](assets/output-select.png)

## More features

### Terminal protocols

- **Kitty keyboard protocol.** Full decoding, encoding, key-event reporting, and per-pane protocol stacks across outer and inner terminals.
- **Kitty clipboard ([OSC 5522](https://sw.kovidgoyal.net/kitty/clipboard/)).** Extended clipboard protocol with MIME types, chunked transfers, and paste events.
- **Drag and drop ([OSC 72](https://sw.kovidgoyal.net/kitty/dnd-protocol/)).** Terminal drag-and-drop protocol routing and per-pane state tracking.
- **Desktop notifications ([OSC 9](https://iterm2.com/documentation-escape-codes.html), [99](https://sw.kovidgoyal.net/kitty/desktop-notifications/), 777).** Notification forwarding and client alive-query handling across attached clients.
- **Pointer shapes ([OSC 22](https://sw.kovidgoyal.net/kitty/pointer-shapes/)).** Per-pane mouse cursor shape tracking and outer-terminal cursor updates.
- **Program status ([OSC 7501](https://www.superlogical.com/rex/docs/build/program-status)).** Structured running-program status reporting (`working`, `blocked`, `done`), format variables, and hooks.

### Popups and input

- **Popup and floating-pane performance.** Uses damage-tracked redraws on open, close, and resize, defers empty initial paint, keeps zoomed layouts intact when floating over a zoomed pane, drops the 250 ms startup resize throttle, spawns simple commands directly, and batches 64 KB pane reads.
- **Popup and mouse drag fixes.** Captures drags from modal and mouse-reporting panes across pane borders, keeps bracketed paste raw inside modal panes, and targets the client's visible window for `display-popup -c`.
- **Opt-in mouse motion (`mouse-motion`).** Reports pointer hover motion to panes even without a pressed mouse button.

### Server and automation

- **In-place server reload (`reload-server`).** Replaces the running tmux server binary in place while preserving panes, shells, attached clients, and OSC 7501 program status.
- **Pane command prefix (`pane-command-prefix`).** Prepends a launcher command such as `systemd-run --user --scope` to new and respawned panes.
- **Hooks, control-mode lifecycle, and routing tokens.** Adds the `pane-alternate-screen-changed` hook, opt-in client lifecycle events for control clients, and per-client routing tokens.
- **Safe socket cleanup.** Removes the server socket on exit only when it still refers to the same inode the server created.

## Branches

- `next`: default integration branch with all fork features merged.
- `master`: untouched mirror of `upstream/master`.
- `feature/*` and `fix/*`: individual branches off `master`, formatted to OpenBSD KNF.
