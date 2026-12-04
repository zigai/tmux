# tmux next

Tracking fork of [tmux/tmux](https://github.com/tmux/tmux). The `next` branch holds this fork's features and fixes on top of upstream; `master` mirrors `upstream/master`.

For what tmux does, dependencies, general usage, and license details, see the upstream [README](README) and `tmux.1` man page.

## Features

### Terminal protocols
- **Kitty graphics protocol (`--enable-images`).** Full Kitty graphics support with Unicode placeholders, animations, DCS passthrough interception, and cropped redraws (`upstream candidate`).
- **Kitty keyboard protocol.** Full decoding, encoding, key-event reporting, and per-pane protocol stacks for outer and inner terminals (`upstream candidate`).
- **Kitty clipboard (OSC 5522).** Extended clipboard protocol with MIME types, chunked transfers, and paste events (`upstream candidate`).
- **Drag and drop (OSC 30001).** Terminal drag-and-drop protocol routing and pane state tracking (`upstream candidate`).
- **Desktop notifications (OSC 9, 99, 777).** Notification forwarding and client alive-query handling across attached clients (`upstream candidate`).
- **Dynamic color control (OSC 21).** Per-pane Kitty color control forwarding and restoration across detach, respawn, and nesting (`upstream candidate`).
- **Pointer shapes (OSC 22).** Per-pane mouse cursor shape tracking and outer-terminal updates (`upstream candidate`).
- **Program status (OSC 7501).** Structured running-program status reporting, format variables, and hooks (`fork only`).

### Popups and floating panes
- **Attachable persistent popups (`display-popup -p`).** Borrows an existing pane as a modal overlay and parks it back on close without killing its process (`fork only`).
- **Popup and floating-pane performance.** Uses damage redraws, defers empty initial paint, keeps zoomed layouts intact, removes the 250 ms startup resize throttle, runs simple commands directly, and batches 64 KB pane reads (`upstream candidate`).
- **Popup and mouse drag fixes.** Captures drags from modal and mouse-reporting panes across borders, keeps bracketed paste raw in modal panes, and targets the client's visible window for `display-popup -c` (`upstream candidate`).

### Extensions and automation
- **Pane ranges.** Declarative ranges stored on grid cells with `new-range`, `set-range`, `kill-range`, and `list-ranges` commands, custom styles, text queries, and mouse hit-testing (`fork only`).
- **Pane command prefix (`pane-command-prefix`).** Prepends a launcher command such as `systemd-run --user --scope` to new and respawned panes (`fork only`).
- **Command output selection (`capture-pane -O`).** Selects and captures OSC 133 command output blocks in copy mode and `capture-pane` (`upstream candidate`).
- **Opt-in mouse motion (`mouse-motion`).** Reports hover motion without a pressed mouse button (`fork only`).
- **Hooks, control-mode lifecycle, and routing tokens.** Adds the `pane-alternate-screen-changed` hook, opt-in client lifecycle events for control clients, and per-client routing tokens (`fork only`).
- **Safe socket cleanup.** Removes the server socket on exit only if it still refers to the same inode the server created (`upstream candidate`).

## Building

Requires `autoconf`, `automake`, `pkg-config`, a C compiler, `yacc` or `bison`, `libevent` 2.x, and `ncurses`.

```sh
git clone https://github.com/zigai/tmux.git
cd tmux
sh autogen.sh
./configure --prefix="$HOME/.local"
make -j2
make install
```

Pass `--enable-images` to `./configure` to include Kitty graphics and Sixel image support.

## Branches

- `next`: default integration branch with all fork features merged.
- `master`: untouched mirror of `upstream/master`.
- `feature/*` and `fix/*`: individual branches off `master`, formatted to OpenBSD KNF.
