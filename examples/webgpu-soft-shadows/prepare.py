"""Create a standalone shader directory for the SoftProbe experiment."""

import argparse
from pathlib import Path
import shutil

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path, help="new shader directory")
parser.add_argument("--rays", type=int, choices=(1, 16, 256), default=16)
args = parser.parse_args()

example = Path(__file__).resolve().parent
source = example.parents[1] / "shaders"
surface = (source / "surface.wgsl").read_text()
call = "meshShadow(v, front)"
if surface.count(call) != 1:
    parser.error("Expected one primary mesh shadow call in surface.wgsl")

surface = surface.replace(call, "sunVisibility(v.position, normalize(p.direction[0].xyz))")
surface += f"\nconst rayCount = {args.rays}u;\n"
surface += (example / "rays.wgsl").read_text()
shutil.copytree(source, args.output)
(args.output / "surface.wgsl").write_text(surface)
