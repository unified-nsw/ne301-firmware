#!/usr/bin/env python3
"""SiteSentry fork (us-v4.3.1-19): the worst-case stack of each SiteSentry task, from the call graph
GCC writes with -fcallgraph-info=su (one .ci file per object), checked against each task's stack.

9017 stopped on a stack overflow (STKOF) in the recorder's task: sd_format_card had an 11,272 byte
frame (an FX_MEDIA on the stack) and the task has 8 KB. This check reads every .ci file under the
given folder, adds up the deepest chain of frames from each task's entry, and fails when a task's
worst chain, plus a margin for what the graph cannot see, does not fit its stack.

What the graph cannot see, and how it is counted:
  - calls through a pointer: the known ones are followed (FileX calls its card driver, the file
    layer calls the SD card's functions, the recorder's card operations by name); any other one
    is counted as UNKNOWN_CALL_BYTES;
  - functions with no frame size (assembly, the C library): counted as LIBRARY_BYTES;
  - an interrupt taken on the task's stack is not (the Cortex-M55 takes interrupts on the main
    stack);
  - recursion: reported, and the cycle is counted once;
  - a frame of dynamic size (alloca, a variable length array): its fixed part, and it is listed.

The .ci files: compile every App source again with its own response file plus -fcallgraph-info=su
(docs/SITESENTRY-BUILD.md, the 9019 record). Each task's stack size is read from its #define.

Usage: stack_budget.py <folder with .ci files> [--src <Appli folder>] [--show TASK|format]
"""
import os
import re
import sys

UNKNOWN_CALL_BYTES = 512     # a call through a pointer the graph does not follow
LIBRARY_BYTES = 256          # a function with no frame size (libc, assembly)
MARGIN_BYTES = 1024          # what must be left free at the worst chain (exception frame, ThreadX)

# thread name -> (source file, entry function, the #define of its stack size)
TASKS = {
    "ss_rec":       ("Custom/Services/SiteSentry/ss_rec_glue.c", "writer_task", "REC_TASK_STACK"),
    "ss_recup":     ("Custom/Services/SiteSentry/ss_rec_glue.c", "upload_task", "REC_TASK_STACK"),
    "ss_play":      ("Custom/Services/SiteSentry/ss_play_glue.c", "reader_task", "PLAY_TASK_STACK"),
    "ss_clip":      ("Custom/Services/SiteSentry/ss_clip_glue.c", "clip_task", "CLIP_TASK_STACK"),
    "ss_super":     ("Custom/Services/SiteSentry/ss_super_glue.c", "sup_task", "SUP_STACK"),
    "ss_wake":      ("Custom/Services/SiteSentry/ss_wake_glue.c", "wake_task", "WAKE_TASK_STACK"),
    "ss_live":      ("Custom/Services/SiteSentry/ss_live_glue.c", "live_task", "LIVE_TASK_STACK"),
    "sitesentry":   ("Custom/Services/SiteSentry/ss_service.c", "ss_task", "SS_TASK_STACK"),
    "webhook_push": ("Custom/Services/Webhook/webhook_service.c", "webhook_push_task", "WEBHOOK_TASK_STACK"),
}


def stack_size(src_root, src, macro):
    """The task's stack size, from its #define in the source (so the check follows the source)."""
    text = open(os.path.join(src_root, "..", src), errors="replace").read()
    m = re.search(r"#define\s+" + macro + r"\s+([0-9 *()]+)", text)
    if not m:
        raise SystemExit(f"{src}: {macro} not found")
    return int(eval(m.group(1), {"__builtins__": {}}))


NODE = re.compile(r'node: \{ title: "([^"]+)" label: "([^"]*)"')
EDGE = re.compile(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"')
SIZE = re.compile(r'\\n(\d+) bytes \((static|dynamic[^)]*)\)')


def load(root):
    frames, edges, where = {}, {}, {}
    lines = {}
    for d, _, files in os.walk(root):
        for f in files:
            if not f.endswith(".ci"):
                continue
            text = open(os.path.join(d, f), errors="replace").read()
            for m in NODE.finditer(text):
                title, label = m.group(1), m.group(2)
                loc = re.search(r"\\n([^\\]+):(\d+):\d+", label)
                if loc:
                    lines[title] = (loc.group(1), int(loc.group(2)))
                s = SIZE.search(label)
                if s:
                    frames[title] = max(frames.get(title, 0), int(s.group(1)))
                    if s.group(2) != "static":
                        where.setdefault("dynamic", set()).add(title)
            for m in EDGE.finditer(text):
                edges.setdefault(m.group(1), set()).add(m.group(2))
    where["lines"] = lines
    return frames, edges, where


OP_NAMES = ("open", "close", "write", "read", "seek", "remove", "rename", "size", "mkdir", "space")


def ops_used(src_root, loc):
    """The card operations (ops->name(...)) a function in ss_recfs, ss_recindex, ss_recmp4 or the
    play glue calls, read from its source: these are its calls through a pointer."""
    path = os.path.normpath(os.path.join(src_root, loc[0]))
    try:
        text = open(path, errors="replace").read().split("\n")
    except OSError:
        return None
    body, depth, started = [], 0, False
    for line in text[loc[1] - 1:]:
        body.append(line)
        depth += line.count("{") - line.count("}")
        if "{" in line:
            started = True
        if started and depth <= 0:
            break
    used = set(re.findall(r"->(" + "|".join(OP_NAMES) + r")\(", "\n".join(body)))
    return used


def resolve_indirect(frames, edges, lines, src_root):
    """The calls through a pointer that this firmware is known to make, followed by name."""
    def named(prefix):
        return {t for t in frames if t.split(":")[-1].startswith(prefix)}
    sd_ops = named("sd_filex_")
    fx_driver = {t for t in frames if t.split(":")[-1] == "fx_stm32_sd_driver"}
    known = {}
    for src, dsts in edges.items():
        if "__indirect_call" not in dsts:
            continue
        fn = src.split(":")[-1]
        if "/filex/" in src or (src in lines and "/filex/" in lines[src][0]):
            known[src] = fx_driver
        elif "generic_file.c" in src or fn.startswith("disk_file_"):
            # disk_file_X calls the SD card's sd_filex_X (or, for FS_FLASH, LittleFS: smaller)
            same = {t for t in sd_ops if t.split(":")[-1] == "sd_filex_" + fn[len("disk_file_"):]}
            known[src] = same or sd_ops
        elif re.search(r"SiteSentry/ss_(recfs|recindex|recmp4|play|play_glue)\.c", src) and src in lines:
            used = ops_used(src_root, lines[src])
            if used is not None:
                known[src] = {"../Custom/Services/SiteSentry/ss_rec_glue.c:op_" + u for u in used}
    return known


# functions never reached in a working task: the RTOS's own stack error report
IGNORE = {"_tx_thread_stack_error_handler"}


def worst(fn, frames, edges, known, memo, stack, unknown, library, cycles):
    if fn in memo:
        return memo[fn]
    if fn in stack:
        cycles.add(fn)
        return (0, [fn + " (recursion)"])
    stack.add(fn)
    own = frames.get(fn)
    if own is None:
        library.add(fn)
        own = LIBRARY_BYTES
    best = (0, [])
    for callee in edges.get(fn, ()):
        if callee.split(":")[-1] in IGNORE:
            continue
        if callee == "__indirect_call":
            follow = known.get(fn)
            if follow:
                for c in follow:
                    r = worst(c, frames, edges, known, memo, stack, unknown, library, cycles)
                    if r[0] > best[0]:
                        best = r
            else:
                unknown.add(fn)
                if UNKNOWN_CALL_BYTES > best[0]:
                    best = (UNKNOWN_CALL_BYTES, ["(call through a pointer)"])
            continue
        r = worst(callee, frames, edges, known, memo, stack, unknown, library, cycles)
        if r[0] > best[0]:
            best = r
    stack.discard(fn)
    res = (own + best[0], [f"{fn} {own}"] + best[1])
    memo[fn] = res
    return res


def entry_title(frames, src, fn):
    t = "../" + src + ":" + fn
    if t in frames:
        return t
    return fn if fn in frames else None


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    show = argv[argv.index("--show") + 1] if "--show" in argv else None
    frames, edges, where = load(argv[1])
    if not frames:
        print("no .ci files found under", argv[1])
        return 2
    src_root = argv[argv.index("--src") + 1] if "--src" in argv else os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../../Appli")
    known = resolve_indirect(frames, edges, where["lines"], src_root)
    bad = 0
    for name, (src, fn, macro) in TASKS.items():
        size = stack_size(src_root, src, macro)
        t = entry_title(frames, src, fn)
        if not t:
            print(f"{name}: entry {fn} not found in the call graph")
            bad += 1
            continue
        unknown, library, cycles = set(), set(), set()
        depth, chain = worst(t, frames, edges, known, {}, set(), unknown, library, cycles)
        need = depth + MARGIN_BYTES
        ok = need <= size
        bad += 0 if ok else 1
        print(f"{'ok' if ok else 'TOO SMALL'} {name}: worst chain {depth} bytes (+{MARGIN_BYTES} margin) of a {size} byte stack, {size - need} to spare")
        if show == name or not ok:
            for c in chain:
                print("    " + c)
            if cycles:
                print("    recursion at:", ", ".join(sorted(cycles)))
    # 9017's fault: the format, from the recorder's task
    for title in ("../Custom/Services/SiteSentry/ss_rec_glue.c:run_format", "../Custom/Hal/sd_file.c:sd_format_card"):
        if title in frames:
            u, l, c = set(), set(), set()
            d, ch = worst(title, frames, edges, known, {}, set(), u, l, c)
            print(f"   {title.split(':')[-1]}: worst chain {d} bytes")
            if show == "format":
                for x in ch:
                    print("    " + x)
    for title in ("../Custom/Hal/sd_file.c:sd_format_card",):
        if frames.get(title, 0) > 1024:
            print(f"TOO BIG {title}: frame {frames[title]} bytes (over 1024)")
            bad += 1
    dyn = sorted(where.get("dynamic", ()))
    if dyn:
        print("   frames of dynamic size (fixed part counted):", ", ".join(t.split(":")[-1] for t in dyn[:12]))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
