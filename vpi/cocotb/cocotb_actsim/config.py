"""``cocotb-actsim-config``: paths for Makefiles, like ``cocotb-config``."""

import argparse
import sys

from . import MAKEFILES_DIR, __version__


def main(argv=None) -> int:
    p = argparse.ArgumentParser(prog="cocotb-actsim-config", description=__doc__)
    p.add_argument("--makefile", action="store_true",
                   help="path of Makefile.actsim, to include from a test Makefile")
    p.add_argument("--makefiles", action="store_true",
                   help="folder that holds Makefile.actsim")
    p.add_argument("--version", action="store_true")
    a = p.parse_args(argv)

    out = []
    if a.makefile:
        out.append(str(MAKEFILES_DIR / "Makefile.actsim"))
    if a.makefiles:
        out.append(str(MAKEFILES_DIR))
    if a.version:
        out.append(__version__)
    if not out:
        p.print_help()
        return 1
    print("\n".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
