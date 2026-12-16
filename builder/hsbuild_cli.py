"""Run the builder from a checkout: python -I builder/hsbuild_cli.py <command> ... (see hsbuild/__main__.py)."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hsbuild.__main__ import main  # noqa: E402
sys.exit(main())
