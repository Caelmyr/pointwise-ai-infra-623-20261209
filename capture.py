from array import array
import ctypes as C
from pathlib import Path

LIB = C.CDLL(str(Path(__file__).with_name('libcapture.so')))
LIB.scan_packed.argtypes = [C.POINTER(C.c_int32), C.c_size_t, C.c_int32]
LIB.scan_packed.restype = C.c_uint32
LIB.scan_rect.argtypes = [C.POINTER(C.c_int32), C.c_size_t, C.c_size_t,
                         C.c_size_t, C.c_size_t, C.c_size_t, C.c_int32]
LIB.scan_rect.restype = C.c_uint32


def cells(source, stride, rect):
    row, col, height, width, _ = rect
    out = array('i')
    for i in range(row, row + height):
        start = i*stride + col
        out.extend(source[start:start + width])
    return out


class TicketStore:
    def __init__(self, capacity):
        self.capacity = capacity
        self.used = 0
        self.next_ticket = 1
        self.entries = {}

    def hold(self, source, stride, rect):
        payload = cells(source, stride, rect)
        if self.used + len(payload) > self.capacity:
            return None
        ticket = self.next_ticket
        self.next_ticket += 1
        self.used += len(payload)
        self.entries[ticket] = payload
        return ticket

    def read(self, ticket):
        return tuple(self.entries[ticket])

    def release(self, ticket):
        self.used -= len(self.entries.pop(ticket))


class CaptureSession:
    def __init__(self, capacity):
        if type(capacity) is not int or capacity < 0:
            raise ValueError('bad capacity')
        self.native_calls = 0
        self.store = TicketStore(capacity)

    @property
    def retained(self):
        return self.store.used

    def _scores(self, source, stride, rects):
        scores = []
        for rect in rects:
            payload = cells(source, stride, rect)
            native = (C.c_int32 * len(payload))(*payload)
            scores.append(LIB.scan_packed(native, len(payload), rect[-1]))
            self.native_calls += 1
        return scores

    def submit(self, source, rows, cols, stride, rects):
        if not isinstance(source, array) or source.typecode != 'i' or source.itemsize != 4:
            raise ValueError('source must be an array of int32')
        if not (all(type(n) is int for n in (rows, cols, stride)) and
                0 <= rows <= 2147483647 and 0 <= cols <= stride <= 2147483647 and
                len(source) == rows*stride <= 2147483647):
            raise ValueError('bad source shape')
        rects = list(rects)
        for row, col, height, width, limit in rects:
            if not (all(type(n) is int for n in (row, col, height, width, limit)) and
                    0 <= row and 0 <= col and 0 < height and 0 < width and
                    row + height <= rows and col + width <= cols and 0 <= limit <= 2147483647):
                raise ValueError('bad rectangle')
        scores = self._scores(source, stride, rects)
        results = []
        for rect, score in zip(rects, scores):
            ticket = self.store.hold(source, stride, rect) if score else None
            status = 'held' if ticket is not None else ('busy' if score else 'clear')
            results.append((score, status, ticket))
        return results

    def read(self, ticket):
        return self.store.read(ticket)

    def release(self, ticket):
        self.store.release(ticket)
