#!/usr/bin/env python3
"""Compare exact words in executed GE CALL sublists from PGTR v1 captures."""

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass, field
import hashlib
from pathlib import Path
import struct

HEADER = struct.Struct("<IHHI")
WORD = struct.Struct("<III")
NOP, BJUMP, CALL, RET, END = 0, 9, 10, 11, 12
FLOW_BARRIERS = {8, BJUMP, END, 0x0E, 0x0F, 0x13, 0x14, 0xC4, 0xEA}
OPCODE_NAMES = {
    0x08: "JUMP", 0x09: "BJUMP", 0x0C: "END",
    0x0E: "SIGNAL", 0x0F: "FINISH", 0x13: "OFFSETADDR",
    0x14: "ORIGIN", 0xC4: "LOADCLUT", 0xEA: "TRANSFERSTART",
}
CANON = 0x1FFFFFFF


def read_trace(path):
    data = path.read_bytes()
    if len(data) < HEADER.size:
        raise ValueError(f"{path}: truncated PGTR header")
    magic, version, stride, count = HEADER.unpack_from(data)
    if ((magic, version, stride) != (0x52544750, 1, WORD.size) or
            len(data) != HEADER.size + count * stride):
        raise ValueError(f"{path}: invalid PGTR header")
    return list(WORD.iter_unpack(data[HEADER.size:]))


@dataclass
class Call:
    source: int
    target: int
    list_id: int
    body: list = field(default_factory=list)
    children: list = field(default_factory=list)

    def fingerprints(self):
        # Absolute PCs are part of the footprint. Same word sequences at other
        # addresses do not share relative addressing semantics.
        direct = hashlib.sha256()
        for pc, word in self.body:
            direct.update(struct.pack("<II", pc, word))
        exact = direct.copy()
        for child in self.children:
            exact.update(struct.pack("<II", child.source, child.target))
            exact.update(child.fingerprints()[1])
        return direct.digest(), exact.digest()


def identify_calls(records):
    stack = []
    calls = []
    discarded = 0
    for index, (list_id, pc, word) in enumerate(records):
        if stack and stack[-1].list_id != list_id:
            discarded += len(stack)
            stack.clear()
        if stack:
            stack[-1].body.append((pc, word))
        following = records[index + 1] if index + 1 < len(records) else None
        same_list = following is not None and following[0] == list_id
        opcode = word >> 24
        if opcode == CALL and same_list:
            # At max depth the interpreter ignores CALL; a target can legally
            # equal PC+4, so use stack depth, not the next address, as guard.
            if len(stack) < 64:
                stack.append(Call(pc, following[1], list_id))
        elif opcode == RET and stack:
            current = stack.pop()
            expected = (current.source + 4) & CANON
            if not same_list or (following[1] & CANON) != expected:
                # A truncated/stalled trace is unsuitable for a completed
                # closure; never infer a reuse record from it.
                discarded += 1 + len(stack)
                stack.clear()
                continue
            calls.append(current)
            if stack:
                stack[-1].children.append(current)
        elif opcode == END:
            discarded += len(stack)
            stack.clear()
    return calls, discarded + len(stack)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path, nargs="+")
    parser.add_argument("--top", type=int, default=30)
    args = parser.parse_args()
    targets = defaultdict(list)
    source_sets = defaultdict(set)
    for path in args.trace:
        try:
            records = read_trace(path)
        except (OSError, ValueError) as error:
            parser.error(str(error))
        calls, discarded = identify_calls(records)
        print(f"# {path.name}: {len(records)} words, {len(calls)} calls returned, "
              f"{discarded} unclosed/unverified calls")
        for call in calls:
            target = call.target & CANON
            targets[target].append(call)
            source_sets[target].add(path)

    direct_variants = closure_variants = byte_changes = latest_hits = 0
    for calls in targets.values():
        cached = None
        by_pc = defaultdict(set)
        direct = set()
        closure = set()
        for call in calls:
            direct_hash, closure_hash = call.fingerprints()
            direct.add(direct_hash)
            closure.add(closure_hash)
            latest_hits += closure_hash == cached
            cached = closure_hash
            for pc, word in call.body:
                by_pc[pc & CANON].add(word)
        direct_variants += len(direct) > 1
        closure_variants += len(closure) > 1
        byte_changes += any(len(values) > 1 for values in by_pc.values())
    print(f"# {len(targets)} targets, {sum(map(len, targets.values()))} returned calls, "
          f"{byte_changes} targets changed a word at the same PC, "
          f"{direct_variants} direct variants by target, "
          f"{closure_variants} closure variants by target, "
          f"{latest_hits} exact latest-closure hits")
    print("target,calls,trace_count,potential_direct_hits,potential_closure_hits,"
          "direct_variants,closure_variants,max_direct_words,nested_calls,barriers")
    for address, calls in sorted(targets.items(), key=lambda item: (-len(item[1]), item[0]))[:args.top]:
        direct = Counter()
        nested = Counter()
        barriers = set()
        for call in calls:
            fingerprint, closure = call.fingerprints()
            direct[fingerprint] += 1
            nested[closure] += 1
            barriers.update(OPCODE_NAMES[opcode] for _, word in call.body
                            if (opcode := word >> 24) in FLOW_BARRIERS)
        print(f"{address:08x},{len(calls)},{len(source_sets[address])},"
              f"{len(calls)-len(direct)},{len(calls)-len(nested)},"
              f"{len(direct)},{len(nested)},{max(map(lambda c: len(c.body), calls))},"
              f"{sum(len(c.children) for c in calls)},{'|'.join(sorted(barriers))}")


if __name__ == "__main__":
    main()
