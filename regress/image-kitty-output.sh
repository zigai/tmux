#!/bin/sh

# Native Kitty uploads, geometry, placement ordering, redraw and cleanup.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM
[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
command -v python3 >/dev/null || exit 101

python3 -B - "$TEST_TMUX" <<'PY'
import glob
import os
import re
import subprocess
import sys
from image_test import image_test, kitty, sixel
from image_kitty import KittyTerminal

red, green, blue, white = (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)


def upload(id, colour):
    """Store a single pixel without placing it."""
    return kitty('a=t,i=%d,f=32,s=1,v=1' % id, bytes((*colour, 255)))


def put(id, controls=''):
    """Place two columns and one row without moving the cursor."""
    return kitty('a=p,i=%d,C=1,c=2,r=1' % id + controls)


def rectangle(colour, x=0, y=0, w=16, h=16):
    """Expected solid pixels at a terminal pixel position."""
    return {(x + xx, y + yy): colour for yy in range(h) for xx in range(w)}


with image_test(sys.argv[1]) as test:
    client = test.attach(kitty_graphics=True)
    terminal = KittyTerminal()
    test.emit(upload(200, red) + upload(100, white) + put(100))
    terminal.feed(client.data)
    terminal.check(rectangle(white))
    assert terminal.uploads == 1
    test.emit(put(200))
    terminal.feed(client.data)
    terminal.check(rectangle(white))
    assert terminal.uploads == 3, 'overlapping upper image was not replaced'
    test.redraw()
    terminal.feed(client.data)
    terminal.check(rectangle(white))
    assert terminal.uploads == 3, 'full redraw uploaded pixels again'
    # The older image keeps its order when replaced, but not when deleted.
    test.emit(upload(200, green) + put(200))
    terminal.feed(client.data)
    terminal.check(rectangle(white))
    test.emit(kitty('a=d,d=I,i=200') + upload(200, red) + put(200))
    terminal.feed(client.data)
    terminal.check(rectangle(red))
    # Native placements survive text writes, then disappear on deletion.
    test.emit(b'\033[Htext underneath')
    terminal.feed(client.data)
    terminal.check(rectangle(red))
    test.emit(kitty('a=d,d=A'))
    terminal.feed(client.data)
    terminal.check({})
    assert not terminal.images and not terminal.placements
    # SIXEL-origin images use the same backend and ordering.
    test.emit(b'\033[H' + sixel(16, 16, [(0, 0, 100)], [0] * 256))
    terminal.feed(client.data)
    terminal.check(rectangle(blue))
    test.emit(b'\033[H' + upload(300, red) + put(300))
    terminal.feed(client.data)
    terminal.check(rectangle(red))
    # A different window must not retain native placements from the first.
    client.clear()
    test.run('new-window', 'stty raw -echo; exec cat')
    client.read(0.3)
    terminal.feed(client.data)
    terminal.check({})
    assert not terminal.images, 'hidden uploads were retained in the terminal'
    client.clear()
    test.run('select-window', '-t', ':0')
    client.read(0.3)
    terminal.feed(client.data)
    terminal.check(rectangle(red))
    # Transparency is preserved across separately uploaded images.
    test.emit(kitty('a=T,i=400,f=32,s=1,v=1,c=2,r=1,C=1',
        bytes((0, 0, 255, 128))))
    terminal.feed(client.data)
    blended = rectangle((127, 0, 128))
    terminal.check(blended)
    # Detach deletes tmux's uploads before leaving the alternate screen.
    client.clear()
    test.run('detach-client', '-t', client.name)
    try:
        client.read(0.5)
    except RuntimeError as error:
        assert str(error) == 'attached client exited', error
    terminal.feed(client.data)
    terminal.check({})
    assert not terminal.images

# Source position, source size, subcell offsets, transparent padding and clips.
with image_test(sys.argv[1]) as test:
    other = test.attach(kitty_graphics=True, cw=10, ch=20)
    client = test.attach(kitty_graphics=True)
    terminal = KittyTerminal()
    term2 = KittyTerminal(cw=10, ch=20)
    data = bytes(v for y in range(8) for x in range(12)
        for v in ((red if x < 6 else green) if y < 4 else blue) + (255,))
    test.emit(kitty('a=T,i=1,f=32,s=12,v=8,x=6,y=0,w=6,h=4,'
        'c=2,r=2,X=3,Y=5,C=1', data))
    terminal.feed(client.data)
    expected = rectangle(green, x=3, y=5, w=13, h=27)
    terminal.check(expected)
    term2.feed(other.data)
    expected2 = rectangle(green, x=4, y=7, w=16, h=33)
    term2.check(expected2)
    # Inserting text cells must not move Kitty placements.
    test.emit(b'\033[1;2H\033[@')
    terminal.feed(client.data)
    terminal.check(expected)
    term2.feed(other.data)
    term2.check(expected2)
    uploads = terminal.uploads, term2.uploads
    test.redraw()
    terminal.feed(client.data)
    term2.feed(other.data)
    terminal.check(expected)
    term2.check(expected2)
    assert uploads == (terminal.uploads, term2.uploads)
    # A changed cell pixel size discards the old upload and prepares it again.
    test.resize(other, 40, 16, cw=12, ch=24)
    term2.cw, term2.ch = 12, 24
    term2.feed(other.data)
    term2.check(rectangle(green, x=5, y=8, w=19, h=40))
    assert term2.uploads > uploads[1]

# Placement layers are sent to the terminal, which draws them in layer order.
with image_test(sys.argv[1]) as test:
    client = test.attach(kitty_graphics=True)
    terminal = KittyTerminal()
    test.emit(upload(1, red) + upload(2, green) + put(2, ',z=-1') + put(1))
    terminal.feed(client.data)
    terminal.check(rectangle(red))
    layers = [fields.get(b'z', b'0') for fields in terminal.commands
        if fields.get(b'a') == b'p']
    assert sorted(layers) == [b'-1', b'0'], layers
    test.emit(kitty('a=d,d=z,z=0'))
    terminal.feed(client.data)
    terminal.check(rectangle(green))
    test.redraw()
    terminal.feed(client.data)
    terminal.check(rectangle(green))

# Pieces of an unscaled image kept around a popup start at their source pixel
# offsets, including the partial last row and column of cells.
with image_test(sys.argv[1]) as test:
    client = test.attach(kitty_graphics=True)
    terminal = KittyTerminal()
    w, h = 36, 44
    gradient = {(x, y): (x * 7, y * 5, 128) for y in range(h) for x in range(w)}
    test.emit(b'\033[2;2H' + kitty('a=T,i=1,f=32,s=%d,v=%d,C=1' % (w, h),
        bytes(v for y in range(h) for x in range(w)
            for v in (*gradient[x, y], 255))))
    shown = {(x + 8, y + 16): c for (x, y), c in gradient.items()}
    terminal.feed(client.data)
    terminal.check(shown)
    client.clear()
    # The command waits for the popup to close.
    popup = subprocess.Popen(test.server + ['display-popup', '-c', client.name,
        '-B', '-x2', '-y3', '-w2', '-h1', 'sleep 10'])
    client.read(0.5)
    terminal.feed(client.data)
    terminal.check({(x, y): c for (x, y), c in shown.items()
        if not (16 <= x < 32 and 32 <= y < 48)})
    client.clear()
    test.run('display-popup', '-c', client.name, '-C')
    popup.wait(5)
    client.read(0.5)
    terminal.feed(client.data)
    terminal.check(shown)

# A terminal on the same host reads uploads from shared memory, and images
# at its cell size are placed without scaling, including partial cells.
# Shared memory objects are only visible as files on some systems.
if os.path.isdir('/dev/shm'):
    with image_test(sys.argv[1]) as test:
        client = test.attach(kitty_graphics=True, kitty_shm=True)
        terminal = KittyTerminal()
        pid = test.run('display-message', '-p', '#{pid}')
        shm = '/dev/shm/tmux-kitty-%s-*' % pid
        test.emit(
            kitty('a=T,i=1,f=32,s=12,v=20,C=1', bytes((*red, 255)) * 240))
        terminal.feed(client.data)
        terminal.check(rectangle(red, w=12, h=20))
        assert terminal.uploads == 1 and len(terminal.shm_names) == 1
        placements = [fields for fields in terminal.commands
            if fields.get(b'a') == b'p']
        assert placements and all(b'c' not in fields for fields in placements), \
            placements
        # A replacement is shown before the image it replaces is deleted.
        start = len(terminal.commands)
        test.emit(b'\033[H' +
            kitty('a=T,i=1,f=32,s=12,v=20,C=1', bytes((*blue, 255)) * 240))
        terminal.feed(client.data)
        terminal.check(rectangle(blue, w=12, h=20))
        actions = [fields.get(b'a') for fields in terminal.commands[start:]]
        assert actions[:2] == [b't', b'p'] and b'd' in actions, actions
        assert len(terminal.shm_names) == 2 and not glob.glob(shm)
        # Objects the terminal has not read are removed on detach.
        test.emit(b'\033[H' +
            kitty('a=T,i=1,f=32,s=12,v=20,C=1', bytes((*green, 255)) * 240))
        assert glob.glob(shm), 'upload not sent in shared memory'
        test.run('detach-client', '-t', client.name)
        try:
            client.read(0.5)
        except RuntimeError as error:
            assert str(error) == 'attached client exited', error
        assert not glob.glob(shm), glob.glob(shm)
        assert not glob.glob('/dev/shm/tmux-kitty-probe-%s-*' % pid)

    # Once the terminal replies to uploads, up to two unread uploads may be in
    # flight at once before drawing waits, so no unread upload is removed to
    # make room.
    def frame(colour):
        return b'\033[H' + kitty('a=T,i=1,f=32,s=12,v=20,C=1',
            bytes((*colour, 255)) * 240)

    def sent(data):
        return re.findall(rb'\033_Ga=t,t=s,[^;]*?i=(\d+)', data)

    with image_test(sys.argv[1]) as test:
        client = test.attach(kitty_graphics=True, kitty_shm=True)
        terminal = KittyTerminal()
        pid = test.run('display-message', '-p', '#{pid}')
        shm = '/dev/shm/tmux-kitty-%s-*' % pid
        test.emit(frame(red))
        terminal.feed(client.data)
        os.write(client.fd, b'\033_Gi=%s;OK\033\\' % sent(client.data)[0])
        test.emit(frame(blue))
        unread1 = bytes(client.data)
        assert len(sent(unread1)) == 1 and len(glob.glob(shm)) == 1, unread1
        test.emit(frame((255, 255, 0)))
        unread2 = bytes(client.data)
        assert len(sent(unread2)) == 1 and len(glob.glob(shm)) == 2, unread2
        test.emit(frame(green))
        client.read(0.3)
        assert not sent(client.data), 'drew past the two-frame pipeline limit'
        start = len(client.data)
        terminal.feed(unread1 + unread2 + client.data)
        test.wait(lambda: sent(client.data[start:]))
        client.read(0.2)
        terminal.feed(client.data[start:])
        terminal.check(rectangle(green, w=12, h=20))
        # An upload the terminal failed to read is removed by tmux.
        test.emit(frame(red))
        assert glob.glob(shm)
        os.write(client.fd, b'\033_Gi=%s;ENOENT:not found\033\\' %
            sent(client.data)[0])
        test.wait(lambda: not glob.glob(shm))

    # Replies for image IDs 31 and 32 reach SHM tracking after startup probes.
    with image_test(sys.argv[1]) as test:
        client = test.attach(kitty_graphics=True, kitty_shm=True)
        terminal = KittyTerminal()
        pid = test.run('display-message', '-p', '#{pid}')
        shm = '/dev/shm/tmux-kitty-%s-*' % pid
        for idx in range(1, 33):
            test.emit(frame(red if idx % 2 else blue))
            ids = sent(client.data)
            assert ids, idx
            if int(ids[-1]) in (31, 32):
                assert glob.glob(shm), ids[-1]
                os.write(client.fd, b'\033_Gi=%s;ENOENT:not found\033\\' %
                    ids[-1])
                test.wait(lambda: not glob.glob(shm))
            else:
                terminal.feed(client.data)
                os.write(client.fd, b'\033_Gi=%s;OK\033\\' % ids[-1])

    # An incoming t=s,f=24 SHM image forwards directly as f=24 SHM and still
    # decodes cleanly for a non-SHM client from the held fd.
    with image_test(sys.argv[1]) as test:
        shm_client = test.attach(term='xterm-256color', kitty_graphics=True,
            kitty_shm=True)
        inline_client = test.attach(term='tmux-256color', kitty_graphics=True,
            kitty_shm=False)
        terminal = KittyTerminal()
        in_name = '/tmux-test-in-%d' % os.getpid()
        in_path = '/dev/shm' + in_name
        try:
            with open(in_path, 'wb') as f:
                f.write(bytes(blue) * 240)
            test.emit(b'\033[H' +
                kitty('a=T,t=s,f=24,s=12,v=20,C=1', in_name.encode()))
        finally:
            if os.path.exists(in_path):
                os.unlink(in_path)
        assert not os.path.exists(in_path), 'input SHM object not unlinked'
        assert re.search(rb'\033_Ga=t,t=s,f=24,s=12,v=20,i=\d+;',
            shm_client.data), shm_client.data
        terminal.feed(shm_client.data)
        terminal.check(rectangle(blue, w=12, h=20))
        inline_term = KittyTerminal()
        inline_term.feed(inline_client.data)
        inline_term.check(rectangle(blue, w=12, h=20))

# Graphics replies from the terminal are not passed to the pane as keys.
with image_test(sys.argv[1]) as test:
    client = test.attach(kitty_graphics=True)
    test.run('respawn-pane', '-k', 'stty raw -echo; exec cat -v')
    os.write(client.fd, b'\033_Gi=5;ENOENT: image not found\033\\'
        b'\033_Gi=31;OK\033\\x')
    test.wait(lambda: 'x' in test.run('capture-pane', '-p'))
    text = test.run('capture-pane', '-p')
    assert '_G' not in text, text
PY
