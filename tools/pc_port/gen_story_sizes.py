#!/usr/bin/env python3
"""Writes src/platform_pc/mp/mp_story_sizes.h: the length of every field script
command, from asm/macros/script.inc (for mp_story.c)."""
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[2]
NAMED = """Noop End GoTo Call Return GoToIf CallIf CallStd SetFlag ClearFlag CheckFlag CheckFlagVar
SetTrainerFlag ClearTrainerFlag AddVar SubVar SetVar CopyVar SetOrCopyVar CompareVarToValue CompareVarToVar
HidePerson GiveItem TakeItem HasSpaceForItem HasItem GiveMon GiveEgg WhiteOut CheckBattleWon CheckBadge GiveBadge
TrainerBattle AddSpecialGameStat GetPlayerCoords SetFlagVar ClearFlagVar""".split()


def main():
    sizes, names = {}, {}
    text = (ROOT / "asm/macros/script.inc").read_text()
    for m in re.finditer(r"^\t\.macro (\w+)([^\n]*)\n(.*?)^\t\.endm", text, re.S | re.M):
        lines = [l.split(";")[0].strip() for l in m[3].splitlines()]
        lines = [l for l in lines if l]
        first = re.fullmatch(r"\.short (\d+)", lines[0]) if lines else None
        if not first:
            continue
        size = 2
        for line in lines[1:]:
            unit = {".byte": 1, ".short": 2, ".word": 4, ".long": 4}.get(line.split()[0])
            if unit is None:
                size = 0
                break
            size += unit * len(line.split(None, 1)[1].split(","))
        op = int(first[1])
        if op in sizes and sizes[op] != size:
            size = 0
        sizes[op] = size
        names.setdefault(m[1], op)
    count = max(sizes) + 1
    out = ["/* Written by tools/pc_port/gen_story_sizes.py from asm/macros/script.inc. */",
           "#ifndef PHG_MP_STORY_SIZES_H", "#define PHG_MP_STORY_SIZES_H", "",
           "enum {"]
    out += [f"    OP_{n} = {names[n]}," for n in NAMED if n in names]
    out += [f"    OP_COUNT = {count},", "};", "",
            "/* With the command itself; 0: not known, or not always the same. */",
            "static const unsigned char sOpSize[OP_COUNT] = {"]
    vals = [sizes.get(i, 0) for i in range(count)]
    for i in range(0, count, 20):
        out.append("    " + " ".join(f"{v}," for v in vals[i:i + 20]))
    out += ["};", "", "#endif /* PHG_MP_STORY_SIZES_H */", ""]
    (ROOT / "src/platform_pc/mp/mp_story_sizes.h").write_text("\n".join(out))
    print("missing names:", [n for n in NAMED if n not in names], "unknown sizes:", [i for i in range(count) if not vals[i]])


main()
