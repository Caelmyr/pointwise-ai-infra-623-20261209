from array import array
import ctypes as C
from pathlib import Path

LIB = C.CDLL(str(Path(__file__).with_name('libcapture.so')))

LIB.pool_open.argtypes = [C.c_uint64]
LIB.pool_open.restype = C.c_void_p
LIB.pool_close.argtypes = [C.c_void_p]
LIB.pool_close.restype = None
LIB.pool_submit.argtypes = [
    C.c_void_p, C.POINTER(C.c_int32), C.c_size_t,
    C.POINTER(C.c_int32), C.POINTER(C.c_int32), C.POINTER(C.c_int32),
    C.POINTER(C.c_int32), C.POINTER(C.c_int32), C.c_size_t, C.c_uint64,
    C.POINTER(C.c_uint32), C.POINTER(C.c_uint32),
]
LIB.pool_submit.restype = None
LIB.pool_read.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(C.c_int32)]
LIB.pool_read.restype = C.c_int
LIB.pool_release_one.argtypes = [C.c_void_p, C.c_uint32]
LIB.pool_release_one.restype = C.c_int
LIB.pool_used.argtypes = [C.c_void_p]
LIB.pool_used.restype = C.c_uint64
LIB.pool_native_calls.argtypes = [C.c_void_p]
LIB.pool_native_calls.restype = C.c_uint64
LIB.pool_ticket_length.argtypes = [C.c_void_p, C.c_uint32]
LIB.pool_ticket_length.restype = C.c_int


class TicketStore:
    """Thin facade over the native deduplicating retention pool."""

    def __init__(self, capacity):
        self.capacity = capacity
        self.handle = LIB.pool_open(capacity)
        if not self.handle:
            raise MemoryError('cannot open retention pool')

    def __del__(self):
        handle = getattr(self, 'handle', None)
        if handle:
            LIB.pool_close(handle)
            self.handle = None

    @property
    def used(self):
        return LIB.pool_used(self.handle)

    @property
    def native_calls(self):
        return LIB.pool_native_calls(self.handle)

    def submit(self, source_buf, stride, columns, scope):
        n = len(columns[0])
        bufs = [(C.c_int32 * len(col)).from_buffer(col) for col in columns]
        scores = (C.c_uint32 * n)()
        tickets = (C.c_uint32 * n)()
        LIB.pool_submit(self.handle, source_buf, stride,
                        bufs[0], bufs[1], bufs[2], bufs[3], bufs[4],
                        n, scope, scores, tickets)
        return list(scores), list(tickets)

    def read(self, ticket):
        length = LIB.pool_ticket_length(self.handle, ticket)
        if length < 0:
            raise KeyError(ticket)
        out = (C.c_int32 * length)()
        LIB.pool_read(self.handle, ticket, out)
        return tuple(out)

    def release(self, ticket):
        if LIB.pool_release_one(self.handle, ticket):
            raise KeyError(ticket)


class CaptureSession:
    def __init__(self, capacity):
        if type(capacity) is not int or capacity < 0:
            raise ValueError('bad capacity')
        self.store = TicketStore(capacity)
        self._scope = 0

    @property
    def retained(self):
        return self.store.used

    @property
    def native_calls(self):
        return self.store.native_calls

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
        if not rects:
            return []
        # Five parallel native arrays; one zip pass, no nested flattening.
        r = array('i'); c = array('i')
        h = array('i'); w = array('i'); lim = array('i')
        for rect in rects:
            r.append(rect[0]); c.append(rect[1])
            h.append(rect[2]); w.append(rect[3]); lim.append(rect[4])
        source_buf = (C.c_int32 * len(source)).from_buffer(source)
        scope = self._scope
        self._scope += 1
        scores, tickets = self.store.submit(source_buf, stride,
                                            (r, c, h, w, lim), scope)
        results = []
        for score, ticket in zip(scores, tickets):
            if not score:
                results.append((score, 'clear', None))
            elif ticket:
                results.append((score, 'held', ticket))
            else:
                results.append((score, 'busy', None))
        return results

    def read(self, ticket):
        return self.store.read(ticket)

    def release(self, ticket):
        self.store.release(ticket)
