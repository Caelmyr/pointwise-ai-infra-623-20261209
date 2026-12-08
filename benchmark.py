"""Time complete, consecutive capture/read/release operations."""
import argparse
import json
import statistics
import time
from array import array
from capture import CaptureSession
from workload import CAPACITY, ROWS, COLS, STRIDE, frame, rectangles


def inputs():
    return [(frame(v), rectangles(v)) for v in range(4)]


def sequence(factory, prepared):
    session = factory(CAPACITY)
    source = array('i', [0]) * (ROWS*STRIDE)
    older = []
    delayed = []
    counts = {"held": 0, "busy": 0, "clear": 0, "peak_retained": 0,
              "read_values": 0, "score_total": 0, "read_total": 0}
    for original, requests in prepared:
        source[:] = original
        results = session.submit(source, ROWS, COLS, STRIDE, requests)
        current = []
        for score, status, ticket in results:
            counts[status] += 1
            counts['score_total'] += score
            if ticket is not None:
                current.append(ticket)
        counts['peak_retained'] = max(counts['peak_retained'], session.retained)
        for ticket in delayed:
            values = session.read(ticket)
            counts['read_values'] += len(values)
            counts['read_total'] += sum(values)
            session.release(ticket)
        delayed = older[:1]
        for ticket in older[::23]:
            values = session.read(ticket)
            counts['read_values'] += len(values)
            counts['read_total'] += sum(values)
        for ticket in reversed(older[1:]):
            session.release(ticket)
        older = current
    for ticket in delayed:
        values = session.read(ticket)
        counts['read_values'] += len(values)
        counts['read_total'] += sum(values)
        session.release(ticket)
    for ticket in older[::23]:
        values = session.read(ticket)
        counts['read_values'] += len(values)
        counts['read_total'] += sum(values)
    for ticket in reversed(older):
        session.release(ticket)
    counts['final_retained'] = session.retained
    counts['native_calls'] = session.native_calls
    return counts


def benchmark(factory=CaptureSession, repeat=5):
    prepared = inputs()
    sequence(factory, prepared)
    times = []
    for _ in range(repeat):
        start = time.perf_counter()
        counts = sequence(factory, prepared)
        times.append(time.perf_counter() - start)
    return {'seconds': times, 'median': statistics.median(times), 'results': counts}


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--repeat', type=int, default=5)
    args = parser.parse_args()
    print(json.dumps(benchmark(repeat=args.repeat), sort_keys=True))
