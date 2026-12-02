#!/bin/sh

# Kitty passthrough interception and GPU-side shared source crop reuse.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM
[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
command -v python3 >/dev/null || exit 101

python3 -B - "$TEST_TMUX" <<'PY'
import sys
from image_test import image_test, kitty
from image_kitty import KittyTerminal

red, green, blue, white = (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)


def wrap_passthrough(seq):
    return b'\033Ptmux;' + seq.replace(b'\033', b'\033\033') + b'\033\\'


def quadrant_image():
    # 64x64 RGBA image with four distinct 32x32 colour quadrants.
    out = bytearray()
    for y in range(64):
        for x in range(64):
            if y < 32 and x < 32:
                c = red
            elif y < 32:
                c = green
            elif x < 32:
                c = blue
            else:
                c = white
            out.extend((*c, 255))
    return bytes(out)


def rect(colour, w=32, h=32):
    return {(x, y): colour for y in range(h) for x in range(w)}


with image_test(sys.argv[1]) as test:
    test.run('set-option', '-wg', 'allow-passthrough', 'on')
    client = test.attach(kitty_graphics=True)
    terminal = KittyTerminal()

    # 1. Passthrough-wrapped Kitty graphics are intercepted and rendered natively.
    upload_quad = kitty('a=t,i=42,f=32,s=64,v=64', quadrant_image())
    place_tl = kitty('a=p,i=42,p=1,x=0,y=0,w=32,h=32,c=4,r=2,C=1')
    test.emit(b'\033[H' + wrap_passthrough(upload_quad + place_tl))
    terminal.feed(client.data)
    terminal.check(rect(red))
    assert terminal.uploads == 1, terminal.uploads

    # 2. Replacing the cropped placement reuses the single uploaded GPU source.
    for x, y, colour in [(32, 0, green), (0, 32, blue), (32, 32, white)]:
        crop = kitty('a=p,i=42,p=1,x=%d,y=%d,w=32,h=32,c=4,r=2,C=1' % (x, y))
        test.emit(b'\033[H' + crop)
        terminal.feed(client.data)
        terminal.check(rect(colour))
        assert terminal.uploads == 1, (
            'cropped placement re-uploaded source pixels', terminal.uploads)

    # 3. Deleting all placements frees the shared GPU source in the terminal.
    test.emit(kitty('a=d,d=A'))
    terminal.feed(client.data)
    terminal.check({})
    assert not terminal.images and not terminal.placements, (
        terminal.images, terminal.placements)
PY
