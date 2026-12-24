"""Decode drained RenderTracing calls. Use only explicit IDs for cross-thread edges."""
import argparse
import csv
import io
import struct
from collections import Counter, defaultdict
from math import ceil
from pathlib import Path
from statistics import median

# DRT1: little-endian, monotonic nanoseconds, implicit producer and sequence.
HEADER = struct.Struct("<4sBQQI")
RECORD = struct.Struct("<QBBB")
EVENTS = {
    1: ("Graph", 1), 2: ("Pass", 3), 3: ("PassEnd", 2), 4: ("ChildLink", 2),
    5: ("TextureBatch", 4),
    10: ("Finish", 3), 11: ("Cancel", 3), 12: ("Dispatch", 6),
    13: ("Retire", 1), 14: ("Detach", 2),
    20: ("Run", 4), 21: ("Chain", 3), 22: ("Slice", 4), 23: ("Job", 1),
    24: ("JobEnd", 1), 25: ("Replay", 3), 26: ("ReplayEnd", 2),
    27: ("Finalize", 1), 28: ("Bind", 4), 29: ("Signal", 2), 30: ("Parent", 2),
    31: ("SerialSlice", 5),
    40: ("Submission", 3), 41: ("Owner", 5), 42: ("Handoff", 4),
    43: ("SubmitEnd", 2), 44: ("NativeSubmit", 1), 45: ("NativeQueueDepth", 3),
}
EFFECTS = ("Explicit", "Buffer", "Texture", "Write", "Readback", "Ownership", "Present", "Split", "Init", "Upload")
RESTRICTIONS = ("None", "Immediate", "Binding", "Mixed", "SerialCommand", "PassBoundary",
                "Unsupported", "Disabled", "Empty", "Scope")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def read_exact(stream, size):
    data = stream.read(size)
    require(len(data) == size, "truncated capture")
    return data


def captures(stream):
    while prefix := stream.read(4):
        require(prefix == b"DRT1", "unknown version or truncated header")
        _, mask, call, lost, count = HEADER.unpack(prefix + read_exact(stream, HEADER.size - 4))
        require(mask <= 15 and count <= 4096, "invalid header")
        require(not lost, f"call {call}: {lost} lost records")
        records = []
        total = 0
        for slot in range(count):
            size, = struct.unpack("<I", read_exact(stream, 4))
            total += size
            require(total <= 64 * 1024 * 1024, "capture too large")
            data = io.BytesIO(read_exact(stream, size))
            previous = 0
            while data.tell() < size:
                stamp, tag, width, length = RECORD.unpack(read_exact(data, RECORD.size))
                require(tag in EVENTS and width == EVENTS[tag][1], "invalid event or field count")
                require(length <= 128 and (tag == 2 or not length), "invalid label")
                require(stamp >= previous, "clock moved backwards")
                previous = stamp
                fields = struct.unpack(f"<{width}Q", read_exact(data, 8 * width))
                label = read_exact(data, length).decode("utf-8", errors="replace")
                records.append((stamp, slot, EVENTS[tag][0], fields, label))
        records.sort(key=lambda e: e[0])  # Stable even for tied timestamps.
        yield call, mask, total + HEADER.size + count * 4, records


def sweep(groups):
    points = []
    for group, spans in enumerate(groups):
        for start, stop, thread in spans:
            require(stop >= start, "negative interval")
            points.extend([(start, group, thread, 1), (stop, group, thread, -1)])
    active = [Counter() for _ in groups]
    hist = Counter()
    prev = 0
    for t, group, thread, change in sorted(points):
        if t > prev and any(active):
            hist[tuple(map(len, active)) + (len(set().union(*active)),)] += t - prev
        active[group][thread] += change
        if not active[group][thread]:
            del active[group][thread]
        prev = t
    return hist


def intervals(a, b):
    h = sweep([a, b])
    return (sum(v for (i, j, k), v in h.items() if i and j and k >= 2),
            sum(v for (i, j, k), v in h.items() if i),
            sum(v for (i, j, k), v in h.items() if j))


def check():
    assert intervals([], []) == (0, 0, 0)
    a = [(1, 5, 1)]
    assert intervals(a, [(2, 4, 2)]) == (2, 4, 2)
    assert intervals(a, [(5, 7, 2)]) == (0, 4, 2)
    assert intervals(a, [(6, 8, 2)]) == (0, 4, 2)
    assert intervals(a, [(2, 4, 1)]) == (0, 4, 2)
    assert intervals(a+a, [(0, 3, 2),(2, 6, 3)]) == (4, 4, 6)


def analyze(events):
    counts = Counter(name for _, _, name, _, _ in events)
    # Index first. Ties across streams have no global ordering.
    runs, chains, fences, signals, owners, parents = {}, {}, {}, {}, {}, {}
    labels, handoff, order, graphs = {}, {}, {}, {}
    active_pass, serial_lengths = {}, Counter()
    published, dispatched, restrictions = {}, {}, {}
    submissions, completed, finalized = set(), set(), set()
    slices = defaultdict(list)
    parked = {}
    starts, spans = {}, defaultdict(list)
    replay = defaultdict(list)
    for t, slot, name, fields, label in events:
        key, *args = fields
        if name == "Graph":
            graphs[key] = len(graphs)
        elif name == "Pass":
            index, cmd = args
            labels.setdefault(cmd, []).append((key, index, label))
            active_pass[slot, cmd] = (key, index, label)
            starts["Pass", key, index] = (t, slot, cmd)
        elif name == "PassEnd":
            start, worker, cmd = starts.pop(("Pass", key, args[0]))
            require(slot == worker, "pass crossed threads")
            active_pass.pop((slot, cmd))
            spans["Pass"].append((start, t, worker))
        elif name == "ChildLink":
            # Only inherit the enclosing pass on this recorder, never every pass on a shared list.
            if (slot, key) in active_pass:
                labels[args[0]] = [active_pass[slot, key]]
        elif name == "Finish":
            published[key] = t
        elif name == "Dispatch":
            submission, work, scope, parallel, reason = args
            require(reason < len(RESTRICTIONS), "unknown restriction")
            dispatched[key] = t
            restrictions[key] = RESTRICTIONS[reason]
            if not parallel:
                counts["Excluded" + RESTRICTIONS[reason]] += 1
        elif name == "Run":
            require(key not in runs, "duplicate run")
            runs[key] = args
        elif name == "Chain":
            chains[key] = args
        elif name == "Finalize":
            finalized.add(key)
        elif name == "SerialSlice":
            begin, length, gate, ready = args
            require(begin == serial_lengths[key], "out of order serial slice")
            serial_lengths[key] += length
            if not ready:
                counts["PendingPublication"] += 1
        elif name == "Slice":
            slices[key].append((t, *args))
        elif name == "Bind":
            cmd, task, effect = args
            require(effect < len(EFFECTS) and task not in fences, "bad mutation")
            fences[task] = (key, cmd, EFFECTS[effect])
        elif name == "Signal":
            task, = args
            signals[task] = (key, t)
        elif name == "Owner":
            owners[key] = args
        elif name == "Submission":
            submissions.add(key)
        elif name == "SubmitEnd":
            require(args[0], "failed submission")
            completed.add(key)
        elif name == "Parent":
            parents[args[0]] = key
        elif name == "Handoff":
            run, chain, ordinal = args
            require(ordinal == order.get(run, 0), "out of order handoff")
            order[run] = ordinal + 1
            handoff[chain] = (key, run, t)
        elif name in ("Job", "Replay"):
            starts[name, key] = (t, slot)
            if name == "Replay":
                replay[key].append((args[0], args[1], t))
        elif name in ("JobEnd", "ReplayEnd"):
            kind = name[:-3]
            start, worker = starts.pop((kind, key))
            require(worker == slot, "scope crossed threads")
            spans[kind, key].append((start, t, slot))
        elif name == "NativeQueueDepth":
            depth, abandoned = args
            queue = slot, key
            require(abandoned in (0, 1) and not (depth and abandoned), "bad queue depth")
            if depth:
                start, prior = parked.get(queue, (t, 0))
                require(depth > prior, "queue shrank before wake")
                parked[queue] = start, depth
                counts["PeakParked"] = max(counts["PeakParked"], depth)
            else:
                require(queue in parked, "queue closed without parking")
                start, _ = parked.pop(queue)
                counts["QueueAbandons" if abandoned else "QueueWakes"] += 1
                counts["QueueParkedNs"] += t - start
        elif name == "NativeSubmit":
            counts["Payloads"] += key

    require(not parked, "unclosed queue wait")
    require(not starts, "unclosed span")
    require(submissions == completed, "unclosed submission")
    for run, length in serial_lengths.items():
        require(length == len(replay[run]) and run in finalized, "incomplete serial replay")
    require(fences.keys() == signals.keys(), "missing effective signal")
    for task, (_, cmd, _) in fences.items():
        require(cmd == signals[task][0], "mutation list changed")
    require(chains.keys() == handoff.keys(), "missing handoff")
    rows = []
    consumed = set()
    for chain, (run, split) in chains.items():
        submission, mode, task = runs[run]
        role = {1: "Primary", 2: "Child"}[mode]
        counts[role + "Chains"] += 1
        jobs = spans["Job", chain]
        require(chain in finalized and len(jobs) == len(slices[chain]), "incomplete chain")
        require(sum(x[1] for x in slices[chain]) == len(replay[chain]), "list count mismatch")
        spans[role].extend(spans["Replay", chain])
        spans["Jobs"].extend(jobs)
        counts[role] += len(replay[chain])
        first = next(i for i, item in enumerate(slices[chain]) if item[1])
        queued, _, ready, _ = slices[chain][first]
        began = jobs[first][0]
        require(queued <= began, "job before enqueue")
        source, effect, signal = 0, "Boundary", None
        if mode == 2:
            source, effect = parents.get(task, 0), "Parent"
            require(source, "missing parent begin")
        elif task in fences:
            consumed.add(task)
            source, _, effect = fences[task]
            signal = signals[task][1]
            require(signal <= began, "translation before signal")
            counts[("Ready" if ready else "Blocked") + effect] += 1
            if not ready:
                counts["BeforeSignalNs"] += max(0, signal - queued)
                counts["AfterSignalNs"] += began - max(queued, signal)
        owner = owners.get(source)
        if owner and not owner[2]:
            counts["BlockedOwner"] += 1
        result = handoff[chain]
        require(result[:2] == (submission, run), "handoff identity changed")
        require(jobs[-1][1] <= result[2], "handoff before job completion")
        if owner and owner[3]:
            require(owner[3] in order, "unknown collection predecessor")
        membership = (i for i, item in enumerate(slices[chain]) for _ in range(item[1]))
        for ordinal, (cmd, commands, stamp) in zip(membership, replay[chain], strict=True):
            source_list = fences[task][1] if task in fences else None
            for graph, index, label in labels.get(cmd, [(0, None, "")]):
                rows.append((submission, run, chain, role, split, cmd, commands, graph, index, label,
                             source, effect, task, ready, queued, signal, began, stamp,
                             result[2], owner[1] if owner else None, owner[2] if owner else None,
                             owner[3] if owner else None, graphs.get(graph), source_list, restrictions.get(source_list),
                             published.get(cmd), dispatched.get(cmd), ordinal, slices[chain][ordinal][0], jobs[ordinal][0]))
    counts["UnusedFences"] = len(fences.keys() - consumed)
    counts["Serial"] = counts["Replay"] - counts["Primary"] - counts["Child"]
    for role in ("Primary", "Child", "Jobs"):
        hist = sweep([spans[role]])
        counts[role + "Peak"] = max((i for i, _ in hist), default=0)
        counts[role + "Overlap"] = sum(v for (i, _), v in hist.items() if i >= 2)
        counts[role + "Active"] = sum(hist.values())
        counts[role + "Recording"], counts["Recording"], _ = intervals(spans["Pass"], spans[role])
    return counts, rows


def check_decoder():
    header = HEADER.pack(b"DRT1", 15, 1, 0, 1)
    item = RECORD.pack(1, 1, 1, 0) + struct.pack("<Q", 23)
    good = header + struct.pack("<I", len(item) * 2) + item * 2
    assert len(next(captures(io.BytesIO(good)))[3]) == 2
    waits = [(t, 0, "NativeQueueDepth", fields, "") for t, fields in enumerate(
        [(1, 1, 0), (2, 1, 0), (1, 4, 0), (1, 0, 0), (2, 0, 1)])]
    counts, _ = analyze(waits)
    assert counts["QueueParkedNs"] == 6 and counts["PeakParked"] == 4
    assert counts["QueueWakes"] == counts["QueueAbandons"] == 1
    for bad in (b"DRT2", good[:-1], header + b"\xff" * 4, HEADER.pack(b"DRT1", 15, 1, 1, 0)):
        try:
            list(captures(io.BytesIO(bad)))
        except ValueError:
            continue
        raise AssertionError("invalid input accepted")


CHAIN_FIELDS = ("call submission run chain role split list commands graph pass name source effect task "
                "ready enqueue_ns signal_ns job_ns replay_ns handoff_ns owner_task owner_ready "
                "previous_collection graph_ordinal source_list source_restriction finish_ns dispatch_ns "
                "slice slice_enqueue_ns slice_job_ns").split()


def overlaps(a, b):
    if a["resource"] != b["resource"] or not (a["aspects"] & b["aspects"]):
        return False
    return all(a[start] < b[start] + b[length] and b[start] < a[start] + a[length]
               for start, length in (("mip", "mips"), ("layer", "layers")))


def audit_states(root):
    # One additional unmeasured graph. Reject partial batches rather than pairing
    # a queue transfer or split transition with an ordinary mutation.
    with (root / "states.drt").open("rb") as stream:
        (call, mask, _, events), = captures(stream)
    require(mask == 15, "incomplete state audit")
    counts, detail = analyze(events)
    require(counts["Graph"] == 1, "state audit requires one graph")
    require(counts["Primary"] and counts["TextureBatch"], "missing primary or texture batch")
    data = defaultdict(list)
    with (root / "states.csv").open() as source:
        for row in csv.DictReader(source):
            entry = {k: v if k in ("kind", "name") else int(v) for k, v in row.items()}
            require(entry["call"] == call, "snapshot call mismatch")
            data[entry["kind"], entry["pass"]].append(entry)
    batches = defaultdict(list)
    sources = {}
    previous = {}
    for _, _, tag, fields, _ in events:
        if tag == "Submission":
            submission, task, _ = fields
            previous[submission] = task
        elif tag == "TextureBatch":
            graph, index, cmd, count = fields
            require((graph, index) not in sources, "ambiguous texture batch")
            sources[graph, index] = cmd
            batches[cmd].append((graph, index, count))
    with (root / "conflicts.csv").open("w", newline="") as output:
        writer = csv.writer(output)
        writer.writerow("task ready source_list chain pass consumer batch last resource name before after discard overlaps effect consumer_list".split())
        checked = set()
        for values in detail:
            row = dict(zip(CHAIN_FIELDS, (call, *values), strict=True))
            if row["role"] != "Primary":
                continue
            chain, graph, index, name = row["chain"], row["graph"], row["pass"], row["name"]
            task, ready, cmd = row["task"], row["ready"], row["source_list"]
            # Barrier placement and the chain prerequisite are independent.
            # Earlier captures used the immediate prologue instead of the consumer list.
            source = sources.get((graph, index))
            if row["effect"] == "Boundary":
                require(task == previous[row["submission"]], "unresolved submission boundary")
            elif source != row["list"]:
                require(row["effect"] == "Texture" and source == cmd, "unexpected gate in texture audit")
            cmd = source
            checked.add(row["list"])
            uses = data["use", index]
            require(batches[cmd] and uses, f"missing state evidence for {name}")
            for i, (owner, batch, count) in enumerate(batches[cmd]):
                # Each pass in a shared primary has its own prologue and access contract.
                if cmd == row["list"] and batch != index:
                    continue
                entries = data["batch", batch]
                require(owner == graph and len(entries) == count, "unresolved or partially lowered texture batch")
                for entry in entries:
                    hits = [use for use in uses if overlaps(entry, use)]
                    for use in hits:
                        require(entry["after"] & use["before"] == use["before"], "consumer access mismatch")
                    writer.writerow((task, ready, cmd, chain, index, name, batch, int(i + 1 == len(batches[cmd])),
                                     entry["resource"], entry["name"], entry["before"], entry["after"],
                                     entry["discard"], int(bool(hits)), row["effect"], row["list"]))
        require(len(checked) == counts["Primary"], "incomplete primary coverage")


def summarize(root):
    if (root / "states.drt").exists() or (root / "states.csv").exists():
        audit_states(root)
    with (root / "calls.csv").open() as f:
        calls = {int(row["call"]): row for row in csv.DictReader(f)}
    with (root / "render.drt").open("rb") as stream, (root / "chains.csv").open("w", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(CHAIN_FIELDS)
        for call, mask, size, events in captures(stream):
            require(mask == 15, f"call {call}: incomplete channels {mask:#x}, dependency analysis requires all")
            row = calls[call]
            require("bytes" not in row, "duplicate call")
            counts, detail = analyze(events)
            require(counts["Graph"] > 0 and counts["Submission"] > 0, "missing graph or submission")
            require(counts["Primary"] == int(row["primary"]), "primary probe mismatch")
            # The independent probe reports the last graph. Each graph repeats the same scene.
            require(counts["ChildChains"] == counts["Graph"] * int(row["children"]), "child context mismatch")
            row.update(counts)
            row.update(bytes=size, events=len(events))
            writer.writerows((call, *record) for record in detail)
    for row in calls.values():
        if row["trial"] in ("paired", "split", "firstReady"):
            require("bytes" in row, "missing measured call")
    keys = sorted(set().union(*(row.keys() for row in calls.values())))
    with (root / "summary.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, keys)
        writer.writeheader()
        writer.writerows(calls.values())
    for trial, variant in sorted({(r["trial"], r["variant"]) for r in calls.values()}):
        group = [r for r in calls.values() if (r["trial"], r["variant"]) == (trial, variant)]
        times = sorted(int(r["ns"]) / 1e6 for r in group)
        print(trial, variant, len(times), round(median(times), 3), round(times[ceil(len(times) * .95)-1], 3))
        if "bytes" in group[0]:
            print({k: sum(r.get(k, 0) for r in group) for k in (
                "PrimaryChains", "BlockedTexture", "ReadyTexture", "BlockedOwner",
                "PrimaryOverlap", "PrimaryActive", "ChildOverlap", "ChildActive", "NativeSubmit", "events", "bytes")})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path, help="Fixture directory or a .drt file for channel inventory")
    path = parser.parse_args().path
    check()
    check_decoder()
    if path.is_file():
        with path.open("rb") as stream:
            for call, mask, size, events in captures(stream):
                disabled = [name for i, name in enumerate(("RDGPasses", "RHICmdLists", "RHITranslation", "RHISubmission"))
                            if not mask & (1 << i)]
                print(call, hex(mask), size, "disabled", disabled,
                      analyze(events)[0] if not disabled else Counter(e[2] for e in events))
    else:
        summarize(path)
