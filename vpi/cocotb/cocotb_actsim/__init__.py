"""Run cocotb testbenches on ACT designs, with actsim as the simulator.

actsim (built with VPI support) loads cocotb's stock VPI library, so the
Python test files are the ones used with a Verilog simulator.
"""

from pathlib import Path

__version__ = "0.1.0"

#: this package's folder
PKG_DIR = Path(__file__).resolve().parent

#: folder with Makefile.actsim
MAKEFILES_DIR = PKG_DIR / "makefiles"
