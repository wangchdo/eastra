#!/usr/bin/env python3
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
"""Device-tree configuration generator.

Reads a compiled device tree blob (DTB), matches its nodes against
driver-side Jinja2 templates, and renders one C source file per driver
containing initialized configuration instances.

How it fits together:

  boards/<board>/board.dts      board hardware description (DT source)
      | dtc (driven by CMake)
      v
  build/<board>/board.dtb
      | this script (driven by CMake)
      v
  build/<board>/dt/<output>.c   one file per driver template
  build/<board>/include/dt_devices.h   externs + instance aliases

Driver authors provide, inside their driver directory:

  *.dt.jinja2   the Jinja2 template that renders the configuration
                file.  It is self-declaring: top-level Jinja2
                assignments ({% set %}) and a {% macro %} carry the
                declaration, evaluated once with an empty node list:

                  {% set compatible = ["ns16550a"] %}
                  {% set required = ["reg", "interrupts",
                                     "clock-frequency"] %}
                  {% set output = "uart_16550_dt.c" %}      {# optional #}
                  {% set prefix = "dt_uart_16550" %}        {# optional #}
                  {% set init = true %}                    {# optional #}
                  {% set phandle_props = ["bank"] %}       {# optional #}

                compatible is mandatory; output and prefix default to
                <stem>_dt.c and dt_<stem> from the template file name
                (a template-set prefix also applies to the rendering).
                Property names in phandle_props are resolved from
                phandle cells to the target's label macro ("gpioa" ->
                "DT_GPIOA") before rendering, so a template can wire
                device pointers at generation time.

Init: a template that sets {% set init = "early" %} marks its
instances for the generated bring-up functions.  {% set init =
"none" %} (or omitting it) means the driver has no init hook at
all -- no DT_*_INIT() macros are emitted (e.g. GPIO banks are born
ready).  dt_devices.h then provides macros named after the board's
own identifiers (node label / alias), never the driver, so board
code survives swapping a device for another compatible:

  DT_UART0_INIT()             call init on that instance
  DT_ALIAS_SERIAL0_INIT()     same, by /aliases name

  dt_init_early()             generated functions (dt_init.c, in
  dt_init_late()              a library of its own, declared in
                              dt_devices.h) bringing up the
                              instances of their PHASE, in
                              dependency order: each phandle
                              reference the template declared (dma,
                              bus, codec, dai, pin banks, ...) is an
                              ordering edge, so a provider inits
                              before its consumers; and every
                              instance that takes interrupt lines
                              inits after the interrupt controllers
                              (the nodes with an interrupt-controller
                              property).  Original DT order breaks
                              ties; a phandle cycle fails the
                              generation with its members; an
                              early-phase instance depending on a
                              late-phase one fails it too.  Each
                              instance's own DT_*_INIT() macro is
                              invoked where one exists (raw call for
                              label-less, alias-less nodes); every
                              instance runs even when one fails, and
                              the return value is the first nonzero
                              init errno (0 = all succeeded).

                              The phases are the template's choice
                              ({% set init = "early" %} or "late")
                              and both functions register themselves:
                              dt_init_early() as an EARLY-level
                              EAS_SYS_INIT entry (prio 0, right after
                              eas_board_init() -- no kernel services,
                              drivers must not sleep),
                              dt_init_late() as a SYSTEM-level one
                              (thread context, prio 50 -- drivers may
                              sleep).  No board calls either.

  dt_console_init()           also in dt_init.c, when the board's
                              /chosen stdout-path names an instance:
                              an EARLY-level entry (prio 1, right
                              after dt_init_early()) that selects that
                              device for printk through
                              uart_console_set(DT_CONSOLE) and prints
                              the boot banner with DT_MODEL.  Boards
                              do neither themselves: the console UART
                              is brought up once, by dt_init_early().

  "manual"                    per-instance DT_*_INIT() macros only:
                              the board sequences the bring-up
                              itself (raw call for label-less,
                              alias-less nodes).

The interrupt controllers are DT instances like any other: a
template whose nodes carry an interrupt-controller property (the
GIC, the PLIC) renders a struct device whose init is the controller
driver's bring-up (drivers/intc), so dt_init_early() has the
controller ready before the first device connects its line.

Board code (main.c) picks per-instance macros when it needs its own
ordering, dt_init_early()/dt_init_late() for the common case.

Contributions: a template may declare {% set contributes = "eth"
%}, aggregating its instances (across templates) into a class
table.  The "eth" class pairs every device with a companion
struct net_if the template defines (<prefix>_<unit>_iface) --
dt_devices.h exposes DT_ETH_DEVICES[] / DT_ETH_DEVICE_COUNT and
the externs, and net_init() binds the pairs.  Driver and stack
then share one link-time object per instance: no runtime
registration, no registry lookups (the Zephyr NET_DEVICE_INIT /
linker-section shape, generated).

Template context (what the template sees):

  nodes     list of matched DT nodes (status="okay" only), each with:
    name        node name ("uart@10000000")
    label       DT label, or None
    compatible  compatible string that matched
    unit        instance index among matched nodes (0,1,...)
    reg         list of {addr, size} from the reg property
    interrupts  list of interrupt numbers (parent cells resolved)
    props       dict of all other properties, values already typed:
                int, str, or list of ints
    children    list of child nodes (status="okay" only), each with
                the same shape (name/label/props/...), recursively.
                Lets a driver node group per-entry tuples as child
                nodes (e.g. one gpio-keys node with one child per
                button), instead of flattening them into parallel
                property arrays.
    prefix     variable-name prefix (from the template or the default)

The required list is validated before rendering so missing node
properties surface at build time with the node name.

Every instance defined by a template is expected to be a struct
device named <prefix>_<unit>; dt_devices.h declares them all.

Instance numbering follows DT node order, which makes the numbered
symbols unstable under board.dts edits.  dt_devices.h therefore also
maps the stable board-side identifiers to the numbered symbols:

  DT_UART0                    node label (DT label -> symbol)
  DT_ALIAS_SERIAL0            /aliases property
  DT_CONSOLE                  /chosen stdout-path instance

The device macros expand to a pointer to the instance, so call sites
pass them straight to APIs taking a 'const struct device *' -- no '&'
at the use site.  Labels and aliases are upper-cased into the macro
name (labels are lowercase by DT convention).

Only nodes claimed by some template appear there; an alias pointing
at an unclaimed node (no driver template matched it) is skipped, as
is a stdout-path whose alias target cannot be resolved.
"""

import os
import struct
import sys

try:
    from jinja2.sandbox import SandboxedEnvironment
except ImportError:
    sys.exit("gen_dt.py: jinja2 is required (pip install jinja2)")

# DTB parsing ---------------------------------------------------------------

FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9

DTB_MAGIC = 0xD00DFEED


def _looks_like_string(raw):
    """True for DT text values: single strings and string lists.

    A string property is printable bytes terminated by NUL; a string
    list separates entries with NUL, so splitting on NUL must yield
    non-empty printable segments.  Leading or consecutive NUL bytes
    (big-endian high zeros of small integer cells) fail that test,
    which keeps integer properties out of the string path.

    Two further guards against u32-cell collisions: a 4-byte property
    whose cells all look like plausible 7-bit-ASCII pairs (e.g.
    <0x40003400> encodes as '@', '4' + NULs and would otherwise parse
    as the 2-string list ["@", "4"]) is treated as an integer unless
    every entry is at least 2 printable characters -- real DT strings
    ("okay", "i2c1", ...) are never a single character.
    """
    if not raw or raw[-1] != 0:
        return False
    parts = raw[:-1].split(b"\0")
    for part in parts:
        if not part or any(not 32 <= b < 127 for b in part):
            return False
    if len(raw) % 4 == 0 and any(len(part) < 2 for part in parts):
        return False
    return True


class Prop:
    """A typed DT property value: int, str, or list of ints."""

    def __init__(self, raw, is_string):
        if is_string:
            self.str = raw.split(b"\0")[0].decode("ascii")
            self.list = None
        else:
            self.str = None
            ncells = len(raw) // 4
            self.list = [
                struct.unpack(">I", raw[i * 4 : i * 4 + 4])[0]
                for i in range(ncells)
            ]

    @property
    def value(self):
        """Single int if the list has one cell, else the list."""
        if self.str is not None:
            return self.str
        if len(self.list) == 1:
            return self.list[0]
        return self.list


class Node:
    def __init__(self, name, depth):
        self.name = name
        self.depth = depth
        self.props = {}      # name -> Prop
        self.children = []


def parse_dtb(path):
    """Parse a flat device tree blob into a Node tree."""
    with open(path, "rb") as f:
        blob = f.read()

    if len(blob) < 40 or struct.unpack(">I", blob[0:4])[0] != DTB_MAGIC:
        sys.exit(f"gen_dt.py: {path} is not a valid DTB")

    off = struct.unpack(">I", blob[8:12])[0]  # off_dt_struct
    strings = struct.unpack(">I", blob[12:16])[0]

    root = None
    stack = []
    pos = off
    while True:
        (token,) = struct.unpack(">I", blob[pos : pos + 4])
        pos += 4
        if token == FDT_BEGIN_NODE:
            end = blob.index(b"\0", pos)
            name = blob[pos:end].decode("ascii")
            pos = (end + 1 + 3) & ~3
            node = Node(name, len(stack))
            if stack:
                stack[-1].children.append(node)
            stack.append(node)
        elif token == FDT_END_NODE:
            node = stack.pop()
            if not stack:
                root = node  # closing the root
        elif token == FDT_PROP:
            (plen,) = struct.unpack(">I", blob[pos : pos + 4])
            (nameoff,) = struct.unpack(">I", blob[pos + 4 : pos + 8])
            pos += 8
            raw = blob[pos : pos + plen]
            pos = (pos + plen + 3) & ~3
            nend = strings + nameoff
            nend_idx = blob.index(b"\0", nend)
            pname = blob[nend:nend_idx].decode("ascii")
            is_string = _looks_like_string(raw)
            stack[-1].props[pname] = Prop(raw, is_string)
        elif token == FDT_NOP:
            pass
        elif token == FDT_END:
            break
        else:
            sys.exit(f"gen_dt.py: unexpected DTB token {token}")
    if root is None:
        sys.exit("gen_dt.py: DTB has no root node")
    return root


def walk(node):
    yield node
    for child in node.children:
        yield from walk(child)


# Address / interrupt cell resolution ---------------------------------------

def resolve_reg(node, parent):
    """reg -> [{addr, size}] honoring #address-cells/#size-cells."""
    if "reg" not in node.props:
        return []
    ac = parent.props.get("#address-cells")
    sc = parent.props.get("#size-cells")
    ac = ac.list[0] if ac else 2
    sc = sc.list[0] if sc else 1
    cells = node.props["reg"].list
    out = []
    i = 0
    while i + ac + sc <= len(cells):
        addr = 0
        for c in cells[i : i + ac]:
            addr = (addr << 32) | c
        i += ac
        size = 0
        for c in cells[i : i + sc]:
            size = (size << 32) | c
        i += sc
        out.append({"addr": addr, "size": size})
    return out


def interrupt_parent_chain(node, root):
    """Collect nodes from the interrupt-parent of node up to the root."""
    cur = node
    seen = set()
    while True:
        ip = cur.props.get("interrupt-parent")
        if ip is None:
            for anc in ancestors(node, root):
                if "interrupt-controller" in anc.props:
                    return anc
            return None
        # interrupt-parent is a phandle; find its target by label match
        target = find_by_phandle(root, ip.list[0])
        if target is None or id(target) in seen:
            return None
        seen.add(id(target))
        cur = target


def ancestors(node, root):
    """Yield ancestors of node from root downward."""
    path = []

    def rec(cur, want, trail):
        if cur is want:
            path.extend(trail)
            return True
        for child in cur.children:
            if rec(child, want, trail + [cur]):
                return True
        return False

    rec(root, node, [])
    return path


def build_phandle_map(root):
    m = {}

    def rec(n):
        p = n.props.get("phandle")
        if p is not None and p.list:
            m[p.list[0]] = n
        for c in n.children:
            rec(c)

    rec(root)
    return m


def find_by_phandle(root, phandle):
    return _phandle_map.get(phandle)


_phandle_map = {}


def find_by_path(root, path):
    """Resolve an absolute DT path ("/soc/uart@10000000") to a node."""
    cur = root
    for part in path.strip("/").split("/"):
        if not part:
            continue
        cur = next((c for c in cur.children if c.name == part), None)
        if cur is None:
            return None
    return cur


def find_child(root, name):
    """Return the direct child of root with the given name, or None."""
    return next((c for c in root.children if c.name == name), None)


def build_alias_map(root):
    """Map alias name -> node from the /aliases node.

    Alias values are paths ("/soc/uart@10000000"); phandles are also
    accepted for robustness.
    """
    node = find_child(root, "aliases")
    if node is None:
        return {}
    out = {}
    for name, prop in node.props.items():
        target = None
        if prop.str:
            target = find_by_path(root, prop.str)
        elif prop.list:
            target = find_by_phandle(root, prop.list[0])
        if target is not None:
            out[name] = target
    return out


def build_symbol_map(root):
    """Map node -> label from the /__symbols__ node.

    With ``dtc -@``, every DTS node label is emitted as a property
    in the top-level __symbols__ node: ``label_name = "/path/to/node"``.
    We build a reverse map {id(node): label} so each node object can
    look up its own label.
    """
    node = find_child(root, "__symbols__")
    if node is None:
        return {}
    out = {}
    for name, prop in node.props.items():
        target = find_by_path(root, prop.str)
        if target is not None:
            out[id(target)] = name
    return out


def chosen_stdout_alias(root):
    """Return the alias named by /chosen stdout-path ("serial0:38400n8"
    -> "serial0"), or None."""
    node = find_child(root, "chosen")
    if node is None:
        return None
    prop = node.props.get("stdout-path")
    if prop is None or not prop.str:
        return None
    return prop.str.split(":", 1)[0].strip() or None


def resolve_interrupts(node, root):
    """interrupts -> flat list of IRQ numbers (PLIC-style specifiers)."""
    if "interrupts" not in node.props:
        return []
    cells = node.props["interrupts"].list
    ic = interrupt_parent_chain(node, root)
    if ic is None:
        return cells  # raw, unresolved
    cc = ic.props.get("#interrupt-cells")
    cc = cc.list[0] if cc else 1
    # PLIC: <source-id flags> pairs -- take the first cell of each group.
    return [cells[i] for i in range(0, len(cells), cc)] if cc >= 2 else list(cells)


# Driver declaration loading -------------------------------------------------

# Template declarations --------------------------------------------------------

def find_templates(roots):
    """Scan the template roots for *.dt.jinja2 templates.

    A template is self-declaring: top-level {% set %} assignments and
    a {% macro %} carry everything gen_dt.py needs (compatible /
    required / output / prefix / declares), so no separate
    declaration file is required.
    """
    tmpl_paths = []
    for root in roots:
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = [d for d in dirnames if not d.startswith(".")]
            for fn in filenames:
                if fn.endswith(".dt.jinja2"):
                    tmpl_paths.append(os.path.join(dirpath, fn))
    return sorted(tmpl_paths)


def default_output_name(tmpl_path):
    """Derive the generated file name: foo.dt.jinja2 -> foo_dt.c."""
    stem = os.path.basename(tmpl_path)[: -len(".dt.jinja2")]
    return f"{stem}_dt.c"


def default_prefix(tmpl_path):
    """Derive the variable prefix: foo.dt.jinja2 -> dt_foo."""
    stem = os.path.basename(tmpl_path)[: -len(".dt.jinja2")]
    return f"dt_{stem}"


def load_template_declarations(env, source, tmpl_path, default_prefix):
    """Evaluate a template's top-level declarations.

    The template is compiled once and run as a module with an empty
    node list and the file-name-derived default prefix (producing no
    output); its {% set %} assignments are then read back from the
    module namespace.  A template-set prefix/output overrides the
    default and is what the later render sees.

    Returns (compatible list, required list, prefix, output, init,
    declares, phandle_props).  'declares' is the C type of one
    instance -- almost always "struct device", but a template whose
    instances are some other type (e.g. a pool set) overrides it so
    the dt_devices.h extern matches the symbol the template emits.
    'phandle_props' names the properties to resolve from phandle
    cells to label macros before rendering.
    """
    try:
        tmpl = env.from_string(source)
        module = tmpl.make_module({"nodes": [], "prefix": default_prefix})
    except Exception as e:  # noqa: BLE001
        sys.exit(f"gen_dt.py: template {tmpl_path}: {e}")

    compatible = getattr(module, "compatible", None)
    if isinstance(compatible, str):
        compatible = [compatible]
    if not compatible:
        sys.exit(
            f"gen_dt.py: template {tmpl_path} must set a non-empty "
            f"'compatible' (list of strings)"
        )
    required = getattr(module, "required", None) or []
    if isinstance(required, str):
        required = [required]
    phandle_props = getattr(module, "phandle_props", None) or []
    if isinstance(phandle_props, str):
        phandle_props = [phandle_props]
    prefix = getattr(module, "prefix", None) or default_prefix
    output = getattr(module, "output", None) or default_output_name(tmpl_path)
    # Contribution class: a template may declare that its instances
    # join a named aggregate table (e.g. {% set contributes = "eth"
    # %}), collected across ALL templates into DT_<CLASS>_DEVICES[]
    # + DT_<CLASS>_DEVICE_COUNT in dt_devices.h.  The consumer of a
    # class owns its semantics and storage (the net stack binds
    # ethernet devices from DT_ETH_DEVICES in net_init()).
    contributes = getattr(module, "contributes", None)
    if contributes is not None:
        if not isinstance(contributes, str) or not contributes.replace("_", "a").isalnum():
            sys.exit(
                f"gen_dt.py: template {tmpl_path}: 'contributes' must be a "
                f"[a-z0-9_] class name"
            )
    # Init mode: true/"auto"/"early" -- instances init through the
    # generated dt_init_early() (called from the board's early
    # bring-up, before the scheduler); "late" -- through
    # dt_init_late() (called by the board from thread context
    # whenever its prerequisites are up); "manual" -- per-instance
    # DT_*_INIT() macros only; "none"/false -- no init hook, nothing
    # emitted.  Per-instance macros exist for every mode except
    # "none".
    init = getattr(module, "init", False)
    if init is True or init in ("auto", "early"):
        init = "early"
    elif init == "late":
        init = "late"
    elif init == "manual":
        init = "manual"
    elif not init or init == "none":
        init = ""
    else:
        sys.exit(
            f"gen_dt.py: template {tmpl_path}: 'init' must be \"early\", "
            f'"late", "manual" or "none"'
        )
    declares = getattr(module, "declares", None) or "struct device"
    return compatible, required, prefix, output, init, declares, phandle_props, contributes


# Phandle-property resolution --------------------------------------------------

def resolve_phandle_props(ctx, names, symbol_map, root):
    """Rewrite declared properties from phandle cells to label macros.

    A template opts in per property name ({% set phandle_props =
    ["bank"] %}): each single-cell integer value is looked up in the
    phandle map and replaced by the target node's label-derived
    macro ("gpioa" -> "DT_GPIOA").  Only the declared names are
    touched -- a plain integer property could legitimately equal
    some phandle id.  An unresolvable value is a hard error: the
    DTS wrote the wrong kind of value there.

    Every resolved target is also recorded (by node id) in
    ctx["deps"]: the dependency edges the phase functions' ordering
    walks.
    """
    deps = []

    def rec(c):
        for name in names:
            p = c["props"].get(name)
            if p is None:
                continue
            if not isinstance(p, int):
                sys.exit(
                    f"gen_dt.py: property '{name}' of node '{c['name']}' "
                    f"is not a phandle (write <&label>)"
                )
            target = find_by_phandle(root, p)
            label = symbol_map.get(id(target)) if target is not None else None
            if not label:
                sys.exit(
                    f"gen_dt.py: property '{name}' of node '{c['name']}' "
                    f"does not reference a labeled node"
                )
            c["props"][name] = f"DT_{label.upper()}"
            deps.append(id(target))
        for ch in c["children"]:
            rec(ch)

    rec(ctx)
    ctx["deps"] = deps


def order_init_instances(insts):
    """Stable topological order over the init-bearing instances.

    Every phandle reference the instance's template declared
    (node level and pin children alike) is treated as an init
    dependency: the target inits first.  References to nodes that
    are not init-bearing themselves (GPIO banks behind pin
    children) drop out, as do self-references.  A runtime-only
    association (a DMA wiring the driver touches no earlier than
    its start path) merely orders conservatively -- harmless.

    An interrupt controller is a provider to every instance that
    takes an interrupt line, whether or not a phandle names it: a
    device init connects its line, so the controller has to be up.
    (A board whose controller needs no bring-up, the Cortex-M NVIC,
    describes no interrupt-controller node and gets no such edge.)

    Kahn's algorithm with the original template/DT order preserved
    among equally-ready instances, so the output is deterministic;
    the interrupt controllers open the order.  A cycle is a
    generation-time error naming its members.
    """
    by_node = {i["node_id"]: i for i in insts if i["node_id"] is not None}
    indeg = {id(i): 0 for i in insts}
    dependents = {id(i): [] for i in insts}

    def edge(consumer, provider):
        if id(consumer) == id(provider):
            return
        indeg[id(consumer)] += 1
        dependents[id(provider)].append(consumer)

    controllers = [i for i in insts if i.get("intc")]
    for i in insts:
        for dep in i["deps"]:
            t = by_node.get(dep)
            if t is not None:
                edge(i, t)
        if i.get("has_irqs"):
            for t in controllers:
                edge(i, t)

    # The ready list opens with the interrupt controllers: they
    # depend on nothing, and leaving "original order breaks ties" to
    # decide would let an IRQ-less device that merely comes first in
    # the tree run ahead of the controller the rest of the phase
    # waits for.
    ready = [i for i in insts if indeg[id(i)] == 0]
    ready.sort(key=lambda i: not i.get("intc"))
    ordered = []
    while ready:
        i = ready.pop(0)
        ordered.append(i)
        for j in dependents[id(i)]:
            indeg[id(j)] -= 1
            if indeg[id(j)] == 0:
                ready.append(j)

    if len(ordered) != len(insts):
        done = {id(i) for i in ordered}
        cycle = [i["name"] for i in insts if id(i) not in done]
        sys.exit(
            "gen_dt.py: init dependency cycle among: " + ", ".join(cycle)
        )
    return ordered


# Required-property lookup -----------------------------------------------------

def find_prop(node, name):
    """Look up a property on a context node.

    Accepts either a bare property name ("clock-frequency", looked up
    in props and as a context field) or a dotted path
    ("props.clock-frequency", "reg").
    """
    if "." not in name:
        if name in node.get("props", {}):
            return node["props"][name]
        return node.get(name)
    cur = node
    for part in name.split("."):
        if isinstance(cur, dict):
            if part not in cur:
                return None
            cur = cur[part]
        else:
            cur = getattr(cur, part, None)
        if cur is None:
            return None
    return cur


# Main ------------------------------------------------------------------------

def main():
    if len(sys.argv) < 7:
        sys.exit(
            "usage: gen_dt.py <dtb> <out-dir> <out-include-dir> "
            "<dts> <files-cmake> <template-root> [<template-root> ...]"
        )
    (dtb_path, out_dir, out_inc, dts_path, files_cmake) = sys.argv[1:6]
    template_roots = sys.argv[6:]

    global _phandle_map
    root = parse_dtb(dtb_path)
    _phandle_map = build_phandle_map(root)
    alias_map = build_alias_map(root)
    alias_of = {id(n): a for a, n in alias_map.items()}
    symbol_map = build_symbol_map(root)

    # Index nodes by compatible string; keep status="okay" only.
    compat_map = {}  # compatible -> [node, ...]
    for node in walk(root):
        status = node.props.get("status")
        if status is not None and status.str != "okay":
            continue
        cp = node.props.get("compatible")
        if cp is None:
            continue
        if node not in compat_map.setdefault(cp.str, []):
            compat_map[cp.str].append(node)

    env = SandboxedEnvironment(
        trim_blocks=True, lstrip_blocks=True, keep_trailing_newline=True
    )
    env.filters["hex"] = lambda v: hex(v)

    externs = []
    file_decls = []  # (output file name, declaring driver directory)
    instances = []   # (stem, prefix, out_name, init, ctx_nodes)
    contribs = {}    # class -> [{sym, iface, name}, ...] (contributes)
    extra_sources = []  # generated sources without a declaring driver
    decls = []       # plain (non-#define) declarations for dt_devices.h

    headers = []
    for tmpl_path in find_templates(template_roots):
        with open(tmpl_path) as f:
            tmpl_src = f.read()

        compatibles, required, prefix, out_name, init, declares, phandle_props, contributes = (
            load_template_declarations(env, tmpl_src, tmpl_path, default_prefix(tmpl_path))
        )

        # First matching compatible claims the nodes; a node is never
        # handed to two templates.
        nodes = []
        for compat in compatibles:
            nodes.extend(compat_map.pop(compat, []))

        # Skip templates that match no nodes in this board's DT;
        # no point generating an empty file (and its include-path /
        # library entries) for a driver the board doesn't use.
        if not nodes:
            continue

        # Build the render context: plain dicts/lists for the template.
        ctx_nodes = []
        parent_of = {id(c): p for p in walk(root) for c in p.children}

        def ctx_of(node, unit):
            return {
                "name": node.name,
                "label": symbol_map.get(id(node)),
                "alias": alias_of.get(id(node)),
                "compatible": node.props["compatible"].str
                if "compatible" in node.props
                else None,
                "unit": unit,
                "reg": resolve_reg(node, parent_of.get(id(node), root)),
                "interrupts": resolve_interrupts(node, root),
                "props": {k: p.value for k, p in node.props.items()},
                "children": [],
            }

        def ctx_children(node):
            """Render context for a node's status="okay" children,
            in DT order.  Children without a compatible still get a
            context (they are plain grouping/tuple nodes); unit
            numbering is local to the parent."""
            out = []
            for i, child in enumerate(node.children):
                status = child.props.get("status")
                if status is not None and status.str != "okay":
                    continue
                ctx = ctx_of(child, i)
                ctx["children"] = ctx_children(child)
                out.append(ctx)
            return out

        for unit, node in enumerate(nodes):
            ctx = ctx_of(node, unit)
            ctx["children"] = ctx_children(node)
            ctx["node_id"] = id(node)
            resolve_phandle_props(ctx, phandle_props, symbol_map, root)
            ctx_nodes.append(ctx)

        required = [str(r) for r in required]
        for node, ctx in zip(nodes, ctx_nodes):
            for prop in required:
                if find_prop(ctx, prop) is None:
                    sys.exit(
                        f"gen_dt.py: node '{node.name}' lacks required "
                        f"property '{prop}' (template {tmpl_path})"
                    )
            if not ctx["reg"] and "reg" in required:
                sys.exit(
                    f"gen_dt.py: node '{node.name}' lacks required "
                    f"property 'reg'"
                )

        tmpl = env.from_string(tmpl_src)
        rendered = tmpl.render(nodes=ctx_nodes, prefix=prefix)
        os.makedirs(out_dir, exist_ok=True)
        out_path = os.path.join(out_dir, out_name)
        with open(out_path, "w") as f:
            f.write(rendered)
        headers.append(out_name)
        file_decls.append((out_name, os.path.dirname(tmpl_path)))

        # One extern per instance in dt_devices.h: instances are
        # named <prefix>_<unit> by convention, typed by the
        # template's 'declares' (struct device by default).
        for ctx in ctx_nodes:
            externs.append(f"extern {declares} {prefix}_{ctx['unit']}")
        stem = os.path.basename(tmpl_path)[: -len(".dt.jinja2")]
        instances.append((stem, prefix, out_name, init, declares, ctx_nodes))

        # Contribution collection: instances of templates declaring
        # 'contributes' join their class table.  The companion
        # symbol convention (an instance contributing to a class
        # defines <prefix>_<unit>_<companion>) is documented with
        # the class; "eth" pairs each device with its net_if
        # storage so driver and stack share one link-time object
        # without any runtime registration.
        if contributes:
            for ctx in ctx_nodes:
                contribs.setdefault(contributes, []).append(
                    {
                        "sym": f"{prefix}_{ctx['unit']}",
                        "iface": f"{prefix}_{ctx['unit']}_iface",
                        "name": ctx["name"],
                    }
                )
        print(f"gen_dt.py: {out_path} ({len(nodes)} instance(s))")

    # Aggregate header: extern declarations plus the stable
    # node/alias/chosen macros.  <prefix>_<unit> numbering follows
    # node order and shifts under board.dts edits; the macros let
    # board code reference the same instance through identifiers
    # that only change on purpose.
    macros = []  # (macro, value, comment)

    def emit(mac, value, comment):
        macros.append((mac, value, comment))

    # Bring-up macro pass: per-instance macros in template order,
    # and the phase functions in dependency order (below).
    init_insts = []  # init-bearing instances: sym/macro/name/node/deps
    seen_stems = set()  # one DT_HAS_* macro per template with instances

    for stem, prefix, out_name, init, declares, ctx_nodes in instances:
        if stem not in seen_stems:
            seen_stems.add(stem)
            emit(f"DT_HAS_{stem.upper()}", "1",
                 f"board uses a {out_name} instance")
        for ctx in ctx_nodes:
            sym = f"{prefix}_{ctx['unit']}"
            ptr = f"(&{sym})"
            what = f"{out_name}: {ctx['name']}"
            if ctx["label"]:
                emit(f"DT_{ctx['label'].upper()}", ptr, what)
            if ctx["alias"]:
                emit(f"DT_ALIAS_{ctx['alias'].upper()}", ptr, what)

            # Bring-up macros for init-bearing templates: board code
            # may call these explicitly for its own ordering; each
            # expands to the dev->init(dev) call expression, whose
            # value is the init hook's errno (0 on success).  The
            # macros are named after the board's own identifiers
            # (label / alias) -- never the driver -- so swapping a
            # device for another compatible keeps board code valid.
            if init:
                # Per-instance macros exist for every mode except
                # "none".  "early"/"late" instances are additionally
                # collected into the matching generated phase
                # function; "manual" ones are not (the board calls
                # the macro itself at the exact right moment).

                # The instance's own bring-up macro when one exists
                # (label preferred over the alias twin), so the
                # phase functions can invoke it instead of repeating
                # the raw call.  Nodes with neither identifier have
                # no macro and fall back to the raw call there.
                init_macro = None
                if ctx["label"]:
                    init_macro = f"DT_{ctx['label'].upper()}_INIT()"
                elif ctx["alias"]:
                    init_macro = f"DT_ALIAS_{ctx['alias'].upper()}_INIT()"
                if init in ("early", "late"):
                    init_insts.append({
                        "sym": sym,
                        "macro": init_macro,
                        "name": ctx["name"],
                        "node_id": ctx.get("node_id"),
                        "deps": ctx.get("deps", []),
                        "phase": init,
                        # Ordering facts for the phase function: an
                        # instance that takes interrupt lines inits
                        # after every interrupt-controller instance.
                        "has_irqs": bool(ctx["interrupts"]),
                        "intc": "interrupt-controller" in ctx["props"],
                    })
                what_init = f"init {what}"
                if init in ("manual", "early", "late"):
                    what_init += f" ({init}: "
                    what_init += ("board-managed" if init == "manual"
                                  else f"dt_init_{init}()")
                    what_init += ")"
                if ctx["label"]:
                    emit(
                        f"DT_{ctx['label'].upper()}_INIT()",
                        f"({sym}.init(&{sym}))",
                        what_init,
                    )
                if ctx["alias"]:
                    emit(
                        f"DT_ALIAS_{ctx['alias'].upper()}_INIT()",
                        f"({sym}.init(&{sym}))",
                        what_init,
                    )

    # The console: /chosen stdout-path names an alias.  When an
    # instance carries that alias, dt_init.c gets a console entry
    # (EARLY prio 1) that selects the instance for printk -- decided
    # here, before dt_init.c is written.
    stdout_alias = chosen_stdout_alias(root)
    console = None  # (macro value, comment) of the stdout-path instance
    if stdout_alias is not None:
        for stem, prefix, out_name, init, declares, ctx_nodes in instances:
            for ctx in ctx_nodes:
                if ctx["alias"] == stdout_alias:
                    console = (
                        f"(&{prefix}_{ctx['unit']})",
                        f"chosen stdout-path: {out_name}: {ctx['name']}",
                    )

    # The board's name, as the root "model" property spells it.
    model_prop = root.props.get("model")
    model = model_prop.str if model_prop is not None else None
    has_console = console is not None

    if init_insts or has_console:
        # The common-case bring-up path is a real function per
        # phase, not a macro: board code gets a usable return value
        # (a plain comma-expression macro kept only the last
        # instance's errno).  Both live in one generated source
        # compiled into a separate library and invoke each
        # instance's own DT_*_INIT() macro where one exists (raw
        # call for label-less, alias-less nodes).  Within a phase
        # the instances run in dependency order; every instance
        # runs even when one fails -- a dead device must not skip
        # the rest of the phase -- and the return value is the
        # first nonzero init errno (the root cause, since
        # dependencies init first).  Both functions are emitted
        # whenever the file is, so board call sites stay valid as
        # drivers move between phases; an empty phase is a plain
        # "return 0".
        late_ids = {i["node_id"] for i in init_insts if i["phase"] == "late"}
        for i in init_insts:
            if i["phase"] != "early":
                continue
            bad = [d for d in i["deps"] if d in late_ids]
            if bad:
                sys.exit(
                    "gen_dt.py: early-phase instance "
                    f"'{i['name']}' depends on late-phase "
                    "instances (they only init from thread "
                    "context after the board calls dt_init_late)"
                )

        def phase_fn(phase):
            ordered = order_init_instances(
                [i for i in init_insts if i["phase"] == phase]
            )
            # "int r" is only consumed by the init calls below; an
            # empty phase must not declare it (-Werror=unused-variable).
            body = ["\tint ret = 0;"]
            if ordered:
                body += ["\tint r;", ""]
            else:
                body.append("")
            for i in ordered:
                call = i["macro"] or f"({i['sym']}.init(&{i['sym']}))"
                body.append(f"\tr = {call};")
                body.append("\tif (ret == 0)")
                body.append("\t\tret = r;")
                body.append("")
            body.append("\treturn ret;")
            return body, ordered

        early_body, early_ordered = phase_fn("early")
        late_body, late_ordered = phase_fn("late")
        out_path = os.path.join(out_dir, "dt_init.c")
        lines = [
            "/* Generated by gen_dt.py -- do not edit.  The DT-driven part",
            " * of the boot flow, as EARLY-level EAS_SYS_INIT entries:",
            " *",
            " * prio 0  dt_init_early(): every early-phase instance, in",
            " *         dependency order -- interrupt controllers first,",
            " *         then what takes their lines or names a provider,",
            " *         then the rest.  Runs right after eas_board_init(),",
            " *         before the kernel exists: no sleeping, no kernel",
            " *         services.  Every instance runs even when one",
            " *         fails; the return value is the first nonzero init",
            " *         errno (0 = all succeeded).  The console UART is",
            " *         brought up here like any other instance -- once.",
            " * prio 1  dt_console_init(): the console UART the phase above",
            " *         programmed (the /chosen stdout-path device) is",
            " *         selected for printk and the trap reporter, and the",
            " *         boot banner names the board.",
            " *",
            " * dt_init_late() is a SYSTEM-level entry (thread context, prio",
            " * 50): its drivers may sleep and wait for settle times.",
            " */",
            "#include <eas/device.h>",
            "#include <eas/init.h>",
        ]
        if has_console:
            lines += [
                "#include <eas/drivers/uart.h>",
                "#include <eas/sys/printk.h>",
            ]
        lines += [
            "#include <generated/dt_devices.h>",
            "",
            "int dt_init_early(void)",
            "{",
            *early_body,
            "}",
            "",
            "int dt_init_late(void)",
            "{",
            *late_body,
            "}",
            "",
            "/* Early-phase auto-start (prio 0): the first EARLY entry,",
            " * right after eas_board_init() -- no kernel services. */",
            "EAS_SYS_INIT(dt_init_early, EARLY, 0);",
            "",
        ]
        if has_console:
            # The banner carries the board's DT model when it has one.
            if model is not None:
                banner = '"\\n[eastra] " DT_MODEL " boot\\n"'
            else:
                banner = '"\\n[eastra] boot\\n"'
            lines += [
                "/* The console, once the early batch has programmed the",
                " * stdout-path device: polled output from here on (the",
                " * interrupt-driven console stream is console_init, prio",
                " * 10).  Prio 1, so it precedes every other EARLY entry",
                " * that prints. */",
                "static int dt_console_init(void)",
                "{",
                "\tuart_console_set(DT_CONSOLE);",
                f"\tprintk({banner});",
                "\treturn 0;",
                "}",
                "",
                "EAS_SYS_INIT(dt_console_init, EARLY, 1);",
                "",
            ]
        lines += [
            "/* Late-phase auto-start: prio 50 sits between the net",
            " * stack init (subsys/net, prio 30) and any board NIC",
            " * facts (prio 40) on one side and the deployment",
            " * config (subsys/net, prio 60) on the other.  The",
            " * registration lives in this generated file because",
            " * only DT builds have dt_init_late(); nothing",
            " * references the entries, so cmake/dt.cmake force-links",
            " * this object (its own WHOLE_ARCHIVE library). */",
            "EAS_SYS_INIT(dt_init_late, SYSTEM, 50);",
            "",
        ]
        with open(out_path, "w") as f:
            f.write("\n".join(lines))
        extra_sources.append(out_path)
        decls.append(
            "/* Bring up the early-phase DT instances (dependencies\n"
            " * first).  Registered as an EARLY-level EAS_SYS_INIT entry\n"
            " * (prio 0, right after eas_board_init()); returns the first\n"
            " * nonzero init errno (0 = all succeeded). */\n"
            "int dt_init_early(void);\n"
        )
        decls.append(
            "/* Bring up the late-phase DT instances (dependencies\n"
            " * first).  Registered as a SYSTEM-level EAS_SYS_INIT\n"
            " * entry (thread context, prio 50); returns the first\n"
            " * nonzero init errno (0 = all succeeded). */\n"
            "int dt_init_late(void);\n"
        )
        print(f"gen_dt.py: {out_path} "
              f"(early {len(early_ordered)}, late {len(late_ordered)}"
              f"{', console' if has_console else ''})")

    # Contribution tables: instances aggregated across templates by
    # their 'contributes' class.  The "eth" class pairs every NIC
    # with its companion net_if storage (the template defines
    # <prefix>_<unit>_iface), so the consumer (net_init) and the
    # drivers share one link-time object per instance -- no runtime
    # registration, no registry lookups (the Zephyr
    # NET_DEVICE_INIT/linker-section shape, generated).
    known_contrib_classes = {"eth"}
    for cls in contribs:
        if cls not in known_contrib_classes:
            sys.exit(f"gen_dt.py: unknown 'contributes' class \"{cls}\" "
                     f"(known: {', '.join(sorted(known_contrib_classes))})")
    if contribs:
        table_lines = [
            "/* Generated by gen_dt.py -- do not edit.  Cross-template",
            " * contribution tables (see the templates' 'contributes'",
            " * declaration). */",
            "#include <eas/device.h>",
            "#include <generated/dt_devices.h>",
            "",
        ]
        for cls in sorted(contribs):
            entries = contribs[cls]
            upper = cls.upper()
            decls.append(
                "/* " + f"Instances contributed as \"{cls}\" (aggregated across\n"
                f" * templates); consumer: the {cls} subsystem.  Companion\n"
                f" * net_if storage follows the instances. */\n"
                "struct net_if;\n"
                f"struct dt_{cls}_device {{\n"
                "\tconst struct device *dev;\n"
                "\tstruct net_if *iface;\n"
                "};\n"
                f"#define DT_{upper}_DEVICE_COUNT {len(entries)}\n"
                f"extern const struct dt_{cls}_device DT_{upper}_DEVICES[DT_{upper}_DEVICE_COUNT];\n"
            )
            for e in entries:
                externs.append(f"extern struct net_if {e['iface']}")
            table_lines += [
                f"const struct dt_{cls}_device DT_{upper}_DEVICES[DT_{upper}_DEVICE_COUNT] = {{",
            ]
            for e in entries:
                table_lines.append(
                    f"\t{{ .dev = &{e['sym']}, .iface = &{e['iface']} }},"
                )
            table_lines += ["};", ""]
        out_path = os.path.join(out_dir, "dt_table.c")
        with open(out_path, "w") as f:
            f.write("\n".join(table_lines))
        extra_sources.append(out_path)
        n = sum(len(v) for v in contribs.values())
        print(f"gen_dt.py: {out_path} ({n} contributed instance(s))")

    # DT_CONSOLE points at the /chosen stdout-path instance (found
    # above, before dt_init.c was written); DT_MODEL is the board's
    # name, spelled by the root "model" property.
    if console is not None:
        emit("DT_CONSOLE", console[0], console[1])
    if model is not None:
        emit(
            "DT_MODEL",
            '"' + model.replace("\\", "\\\\").replace('"', '\\"') + '"',
            "root model: the board's name, as the boot banner prints it",
        )
    os.makedirs(out_inc, exist_ok=True)
    with open(os.path.join(out_inc, "dt_devices.h"), "w") as f:
        f.write("/* Generated by gen_dt.py -- do not edit. */\n")
        f.write("#ifndef DT_DEVICES_H\n#define DT_DEVICES_H\n\n")
        for out_name in headers:
            f.write(f"/* from {out_name} */\n")
        f.write("\n")
        for line in externs:
            f.write(f"{line};\n")
        for mac, value, comment in macros:
            f.write(f"\n/* {comment} */\n")
            f.write(f"#define {mac} {value}\n")
        for line in decls:
            f.write(f"\n{line}")
        f.write("\n#endif /* DT_DEVICES_H */\n")
    print(f"gen_dt.py: {os.path.join(out_inc, 'dt_devices.h')}")

    # Output list for CMake (eas_dt library sources), with each
    # file's declaring driver directory so CMake can scope the
    # private-header include path to exactly that file.
    with open(files_cmake, "w") as f:
        f.write("# Generated by gen_dt.py -- do not edit.\n")
        # CMake treats backslash sequences like \u in path strings as
        # invalid escape sequences; always emit forward slashes.
        f.write("set(EAS_DT_GENERATED_SOURCES\n")
        for out_name, decl_dir in file_decls:
            f.write(f"    {os.path.join(out_dir, out_name).replace(os.sep, '/')}\n")
        for src in extra_sources:
            f.write(f"    {src.replace(os.sep, '/')}\n")
        f.write(")\n")
        f.write("set(EAS_DT_FILE_DECL_DIRS\n")
        for out_name, decl_dir in file_decls:
            f.write(f"    {os.path.join(out_dir, out_name).replace(os.sep, '/')}"
                    f"|{decl_dir.replace(os.sep, '/')}\n")
        f.write(")\n")


if __name__ == "__main__":
    main()
