"""Black Magic Probe access through arm-none-eabi-gdb batch runs."""

import re
import subprocess

# STM32F103 48-pin, without SWD (PA13, PA14) and the crystal (PD0, PD1)
ALL_PINS = ([f"PA{i}" for i in range(16) if i not in (13, 14)]
            + [f"PB{i}" for i in range(16)]
            + ["PC13", "PC14", "PC15"])


def pin_code(name):
    """PA0 -> 0, PB5 -> 21: port * 16 + pin"""
    return "ABC".index(name[1]) * 16 + int(name[2:])


class Probe:
    def __init__(self, elf, port="/dev/ttyACM0", freq="100k"):
        self.elf = elf
        self.port = port
        self.freq = freq

    def gdb(self, *cmds):
        """Attach (target keeps running until attach halts it), run cmds, detach."""
        args = ["arm-none-eabi-gdb", "-nx", "-batch",
                "-ex", "set confirm off",
                "-ex", "set mem inaccessible-by-default off",
                "-ex", "set print repeats unlimited",
                "-ex", "set print elements unlimited",
                "-ex", f"target extended-remote {self.port}",
                "-ex", f"monitor frequency {self.freq}",
                "-ex", "monitor swdp_scan",
                "-ex", "attach 1"]
        for c in cmds:
            args += ["-ex", c]
        args += ["-ex", "detach", self.elf]
        r = subprocess.run(args, capture_output=True, text=True, timeout=60)
        out = r.stdout + r.stderr
        # gdb keeps going after a failed command, look for the usual errors
        bad = [l for l in out.splitlines()
               if any(s in l for s in ("Error", "error:", "failed", "No usable targets",
                                       "Remote communication", "No symbol"))
               and "Python" not in l]
        if r.returncode != 0 or bad:
            raise RuntimeError("gdb failed:\n" + "\n".join(bad or out.splitlines()[-10:]))
        return out

    def flash(self):
        # After load start from the vector table: SP and reset handler
        self.gdb("load", "compare-sections",
                 "set $sp = *(unsigned int *)0x08000000",
                 "set $pc = *(unsigned int *)0x08000004")

    def read_arrays(self, *names):
        """Read global unsigned arrays/values, returns {name: [ints]}"""
        out = self.gdb(*[f"print/u {n}" for n in names])
        vals = re.findall(r"^\$\d+ = (.*)$", out, re.M)
        if len(vals) != len(names):
            raise RuntimeError("Could not parse gdb output:\n" + out)
        return {n: [int(x) for x in re.findall(r"\d+", v)] for n, v in zip(names, vals)}
