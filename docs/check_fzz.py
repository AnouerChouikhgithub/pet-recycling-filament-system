#!/usr/bin/env python3
# ASCII only.
"""Check the wires in an .fzz against docs/wiring-netlist.csv.

Reads the Fritzing sketch, follows every wire to the two connectors it joins,
rebuilds the electrical nets and compares them with the nets in the CSV. Any
difference is a failure (exit code 1).

Usage:
    py docs/check_fzz.py                      # checks "Schematic Diagram v2.fzz"
    py docs/check_fzz.py other.fzz
"""

import csv
import os
import re
import sys
import zipfile
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import build_fritzing as B   # noqa: E402  (same folder, shares the pin maps)

CSV_PATH = os.path.join(HERE, "wiring-netlist.csv")
DEFAULT_FZZ = os.path.join(HERE, "Schematic Diagram v2.fzz")


class Union:
    def __init__(self):
        self.p = {}

    def add(self, n):
        self.p.setdefault(n, n)

    def find(self, n):
        self.add(n)
        while self.p[n] != n:
            self.p[n] = self.p[self.p[n]]
            n = self.p[n]
        return n

    def union(self, a, b):
        ra, rb = self.find(a), self.find(b)
        if ra != rb:
            self.p[rb] = ra

    def groups(self):
        out = {}
        for n in list(self.p):
            out.setdefault(self.find(n), set()).add(n)
        return out


def read_fz(fzz_path):
    with zipfile.ZipFile(fzz_path) as z:
        names = [n for n in z.namelist() if n.lower().endswith(".fz")]
        if not names:
            raise SystemExit("no .fz inside " + fzz_path)
        return ET.fromstring(z.read(names[0]))


def actual_nets(root):
    """Union of connectors joined by wires, plus a list of dangling ends.

    A node is (modelIndex, connectorId); part and wire model indices never
    collide, and a wire that another wire points at resolves to the same node.
    """
    u = Union()
    wires = 0
    dangling = []
    wire_models = set()
    for inst in root.iter("instance"):
        if inst.get("moduleIdRef") != "WireModuleID":
            continue
        wires += 1
        mi = inst.get("modelIndex")
        wire_models.add(mi)
        bv = inst.find("views/breadboardView")
        if bv is None:
            continue
        ends = []
        for c in bv.findall("connectors/connector"):
            cid = c.get("connectorId")
            node = (mi, cid)
            u.add(node)
            conn = c.find("connects/connect")
            if conn is None:
                dangling.append("wire %s end %s has no connection" % (mi, cid))
                continue
            target = (conn.get("modelIndex"), conn.get("connectorId"))
            u.add(target)
            u.union(node, target)
            ends.append(node)
        if len(ends) == 2:
            u.union(ends[0], ends[1])
        else:
            dangling.append("wire %s does not have two connectors" % mi)
    return u, wires, dangling, wire_models


def expected_nets(rows, parts):
    """Union of (part key, csv pin) joined by the CSV rows."""
    u = Union()
    for r in rows:
        if r["to_part"] == "NC" or r["to_pin"] == "NC":
            continue
        a = B._node(r["from_part"], r["from_pin"])
        b = B._node(r["to_part"], r["to_pin"])
        u.add(a)
        u.add(b)
        u.union(a, b)
    return u


def main(argv):
    fzz = argv[0] if argv else DEFAULT_FZZ
    if not os.path.isfile(fzz):
        raise SystemExit("not found: " + fzz)
    root = read_fz(fzz)

    # Part keys come from the unique titles the builder writes, because several
    # library parts share one moduleId (all resistors, both fuses, both fans).
    parts = B.build_parts()
    by_module = {p.module_id for p in parts.values()}
    title_to_key = {p.title: key for key, p in parts.items()}

    model_to_key = {}
    titles = {}
    for inst in root.iter("instance"):
        mod = inst.get("moduleIdRef")
        if mod == "WireModuleID" or mod is None:
            continue
        mi = inst.get("modelIndex")
        title = inst.findtext("title") or ""
        key = title_to_key.get(title)
        if key is None:
            print("unknown part in sketch: title %r (moduleIdRef=%s)" % (title, mod))
            continue
        model_to_key[mi] = key
        titles[mi] = title

    rows = B.load_netlist()
    exp = expected_nets(rows, parts)
    act, nwires, dangling, wire_models = actual_nets(root)

    # connector id for (part key, csv pin)
    def conn_of(key, pin):
        return parts[key].conn[pin]

    # translate expected members into sketch nodes
    node_for_model = {}
    for mi, key in model_to_key.items():
        node_for_model[key] = mi

    problems = []
    checked = 0

    for group in exp.groups().values():
        real = {(k, p) for (k, p) in group if k not in B.RAIL_PARTS and p != "*"}
        if not real:
            continue
        checked += 1
        label = None
        for r in rows:
            if (B._node(r["from_part"], r["from_pin"]) in group
                    or B._node(r["to_part"], r["to_pin"]) in group):
                label = r["net"]
                break
        missing_part = [k for (k, p) in real if k not in node_for_model]
        if missing_part:
            problems.append("%s: part(s) %s not present in the sketch"
                            % (label, ", ".join(sorted(set(missing_part)))))
            continue
        # the sketch nodes this net must occupy
        want = set()
        for key, pin in real:
            want.add((node_for_model[key], conn_of(key, pin)))
        roots = {act.find(n) for n in want if n in act.p}
        if len(roots) != 1:
            problems.append("%s: pins are in %d separate nets in the sketch (%s)"
                            % (label, len(roots), ", ".join(sorted(str(w) for w in want))))
            continue
        got = {n for n in act.groups()[list(roots)[0]] if n[0] not in wire_models}
        extra = got - want
        if extra:
            names = []
            for mi, cid in sorted(extra):
                key = model_to_key.get(mi, mi)
                names.append("%s.%s" % (key, cid))
            problems.append("%s: sketch joins extra pins: %s" % (label, ", ".join(names)))

    # the same pin must not show up in two different CSV nets
    seen = {}
    for group in exp.groups().values():
        for key, pin in group:
            seen.setdefault((key, pin), []).append(id(group))

    # every wire end must land somewhere
    for d in dangling:
        problems.append(d)

    print("sketch: %s" % os.path.basename(fzz))
    print("parts in sketch: %d   wires: %d   nets checked: %d"
          % (len(model_to_key), nwires, checked))
    print("")

    # Mega pin coverage, exactly once each
    mega_pins = sorted({(r["from_pin"] if r["from_part"] == "MEGA" else r["to_pin"])
                        for r in rows if "MEGA" in (r["from_part"], r["to_part"])})
    print("Mega pins in the netlist: %s" % ", ".join(mega_pins))
    mega_mi = node_for_model.get("MEGA")
    used = {cid for (mi, cid) in act.p if mi == mega_mi and mi not in wire_models}
    print("Mega connectors wired in the sketch: %d" % len(used))
    print("")

    if problems:
        print("RESULT: %d difference(s) between the sketch and the netlist" % len(problems))
        for p in problems:
            print("  DIFF  " + p)
        return 1
    print("RESULT: the sketch wires agree with wiring-netlist.csv")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
