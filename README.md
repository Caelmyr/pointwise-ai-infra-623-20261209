# Activation Capture

Activation Capture is a local capture library for inspecting signed activation buffers. The producer can reuse a buffer as soon as a submission returns. The inspector may retrieve selected data later, before acknowledging its ticket.

## Build and run

Use a 64-bit Linux host with Python 3.11 or newer, `make`, and a C11 compiler. There are no package dependencies. From this directory:

```sh
make clean
make
python3 -m unittest -v
python3 benchmark.py --repeat 5
```

## Library API

`CaptureSession(capacity)` creates an independent inspector. Capacity is a nonnegative number of 32-bit saved payload cells. `retained` reports how many distinct physical cells are currently kept by the inspector to service outstanding tickets. Cells covered by several overlapping rectangles in the same submission are snapshotted once and shared by reference, so retention counts the union of the held regions rather than the sum of rectangle sizes. Any saved activation cells, including padding or extra cells stored with a ticket, consume capacity. Python metadata and the caller's source buffer are outside this payload quota. Independent submissions never share cells, even when the caller reuses the same array or repeats geometry; each submission is its own snapshot.

`submit(source, rows, cols, stride, rects)` takes an `array('i')` of signed 32-bit integers and a sequence of five-integer rectangles `(row, col, height, width, limit)`. Rows and column positions are zero-based. There are `rows*stride` physical values, with `cols <= stride` logical columns. Logical dimensions and the physical cell count fit a nonnegative signed 32-bit integer. The source can have zero rows or columns. Rectangles have positive height and width, fit entirely in the logical columns and rows, and have `0 <= limit <= 2147483647`. The caller does not mutate the array until `submit` returns. A call is an independent observation of the source, even when the same caller array or identical geometry is used on successive calls. The inspector is used sequentially, without concurrent calls.

The result contains one `(score, status, ticket)` in request order. The score counts cells whose absolute value is strictly greater than the request limit. Padding is not part of any rectangle. Zero score gives `clear` and no ticket. A positive score gives `held` and a unique live ticket when the data can be kept within capacity, otherwise `busy` and no ticket. A rectangle that fits as an independent payload in the remaining capacity must be held. A failed validation raises `ValueError` before changing tickets or retained data. Empty requests return an empty list.

`read(ticket)` returns a tuple of the rectangle's signed values, row by row, as observed during the original submission. Reading does not acknowledge a ticket and may be repeated. `release(ticket)` acknowledges just that ticket. Acknowledged or unknown tickets raise `KeyError` when used for either operation. After acknowledgement of every live ticket, `retained` is zero. No subsequent submission may change an outstanding receipt's values or revoke the receipt.

`native_calls` reports cumulative actual Python-to-native invocations made by this session. Each non-empty `submit` is one native crossing that scores every request rectangle and retains the positive-score snapshots in the same call; empty requests make no crossing. If the library changes, the reported count must still correspond to the real number of crossings.

```python
from array import array
from capture import CaptureSession

s = CaptureSession(30)
source = array('i', [-7, 2, 99, 1, 6, 99])
receipts = s.submit(source, 2, 2, 3, [(0, 0, 2, 2, 4)])
score, status, ticket = receipts[0]
assert (score, status) == (2, 'held')
source[:] = array('i', [0] * 6)
assert s.read(ticket) == (-7, 2, 1, 6)
s.release(ticket)
```

## Replay workload

`workload.py` provides a small `overlap()` fixture and a deterministic four-frame capture. Each larger capture has 1,800 requests, including 258 positive-score requests and 1,542 zero-score requests. Alert windows occupy widely separated sites, including narrow vertical and broad horizontal regions. The producer reuses the same buffer across submissions. The inspector reads sampled previous tickets and acknowledges most of a previous frame, leaving its first ticket live until another frame has arrived. `benchmark.py` includes source replacement, submission, the delayed reads, and acknowledgement in its measurement. It reports counts, actual cumulative native calls, peak retained cells at the four submit boundaries and final retention. Loading fixtures and a warm-up occur before the timer. Use the same Python, compiler flags, machine and five-repeat median for baseline and candidate. Keep the fixture, timer and acknowledgement/reading workload unchanged when comparing.
