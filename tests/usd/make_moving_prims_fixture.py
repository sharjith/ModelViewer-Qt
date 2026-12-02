"""Writes a small USD file whose objects move (transform time samples), for the USD importer's animation tests (step U7e).

    python tests/usd/make_moving_prims_fixture.py out/usd/u7e/moving_prims.usda

Two boxes: "Mover" translates and rotates (rotateXYZ), "Spinner" rotates about Y while its scale changes along X (a non-uniform scale under a
rotation, which a plain TRS decomposition must carry exactly). 24 time codes per second, samples every 4 frames from 0 to 24.
Check it with: tools/usd/import_check <file> (every key must equal the library's local transform: "worst matrix difference 0 ok").
"""

import math
import os
import sys

FRAMES = range(0, 25, 4)
BOX = """        def Mesh "box"
        {
            int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
            int[] faceVertexIndices = [0,1,2,3, 4,5,6,7, 0,1,5,4, 2,3,7,6, 1,2,6,5, 0,3,7,4]
            point3f[] points = [(-0.5,-0.5,-0.5),(0.5,-0.5,-0.5),(0.5,0.5,-0.5),(-0.5,0.5,-0.5),(-0.5,-0.5,0.5),(0.5,-0.5,0.5),(0.5,0.5,0.5),(-0.5,0.5,0.5)]
        }
"""


def samples(function):
    return "\n".join(f"            {frame}: {function(frame)}," for frame in FRAMES)


def main(path):
    sine = lambda frame: math.sin(frame / 24 * 2 * math.pi)
    text = f"""#usda 1.0
(
    defaultPrim = "Root"
    upAxis = "Y"
    startTimeCode = 0
    endTimeCode = 24
    timeCodesPerSecond = 24
)

def Xform "Root"
{{
    def Xform "Mover"
    {{
        double3 xformOp:translate.timeSamples = {{
{samples(lambda f: f"(0, {sine(f) * 2:.5f}, 0)")}
        }}
        float3 xformOp:rotateXYZ.timeSamples = {{
{samples(lambda f: f"(0, 0, {f * 15})")}
        }}
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]

{BOX}    }}
    def Xform "Spinner"
    {{
        double3 xformOp:translate = (3, 0, 0)
        float xformOp:rotateY.timeSamples = {{
{samples(lambda f: f"{f * 30}")}
        }}
        float3 xformOp:scale.timeSamples = {{
{samples(lambda f: f"({1 + 0.5 * sine(f):.4f}, 1, 1)")}
        }}
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateY", "xformOp:scale"]

{BOX}    }}
}}
"""
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="utf-8") as out:
        out.write(text)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "out/usd/u7e/moving_prims.usda")
