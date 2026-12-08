"""Reproducible inputs for activation capture replay."""
from array import array
import random

ROWS, COLS, STRIDE = 128, 320, 327
CAPACITY = 7500


def frame(version):
    source = array('i', ((i + version * 3) % 9 - 4 for i in range(ROWS * STRIDE)))
    for r0, r1, c0, c1 in [(3, 40, 5, 12), (30, 39, 5, 69), (90, 110, 241, 267)]:
        for r in range(r0, r1):
            for c in range(c0, c1):
                source[r*STRIDE+c] = (-1 if (r+c)%2 else 1)*(100+version)
    for r in range(ROWS):
        source[r*STRIDE+COLS:(r+1)*STRIDE] = array('i', [99999]*(STRIDE-COLS))
    return source


def rectangles(version):
    rng = random.Random(739+version)
    requests = []
    for index in range(1800):
        if index % 7 == 0:
            family = (index//7)%3
            if family == 0:
                requests.append((rng.randrange(2, 8), rng.randrange(4, 8),
                                 rng.randrange(30, 39), rng.randrange(3, 7), 8))
            elif family == 1:
                requests.append((rng.randrange(29, 34), rng.randrange(4, 8),
                                 rng.randrange(4, 7), rng.randrange(38, 62), 8))
            else:
                requests.append((rng.randrange(89, 100), rng.randrange(240, 249),
                                 rng.randrange(6, 10), rng.randrange(13, 21), 8))
        else:
            requests.append((rng.randrange(43, 66), rng.randrange(0, 260),
                             rng.randrange(12, 24), rng.randrange(28, 55), 8))
    return requests


def overlap():
    source = array('i', (x-64 for x in range(128)))
    requests = [(0, 1, 4, 8, 3), (0, 2, 4, 8, 3), (0, 3, 4, 8, 3)]
    return source, 4, 32, 32, requests


def followup():
    source = array('i', [8]*32)
    return source, 2, 16, 16, [(0, 0, 1, 4, 3)]
