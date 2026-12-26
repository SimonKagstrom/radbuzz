#!/usr/bin/env python3
"""Generate a 3D-printable fit mock-up of the board.

The result is a flat plate shaped like the PCB, with one block per component,
keepout windows cut through it, and J2's holes widened for printing. It is for
checking fit against the host board and the case, not an accurate model.

Heights come from KiCad's 3D models. Parts without a model use the values in
FALLBACK_HEIGHTS, which are estimates, or a low default height.

--skip leaves parts out, e.g. a module that is soldered on later. Their
through-hole pins get widened holes, so the print can be tested with the real
part. Without --skip, the parts in DEFAULT_SKIP are left out.

--model draws parts in the shape of their KiCad 3D model (its convex hull)
instead of as a block. Parts with a round courtyard, such as radial
capacitors, are always drawn this way.

Setup:
    python3 -m venv venv
    venv/bin/pip install trimesh manifold3d numpy scipy matplotlib

Usage, from the schematics directory:
    venv/bin/python tools/make_mockup.py radbuzz.kicad_pcb radbuzz_mockup.stl
    venv/bin/python tools/make_mockup.py radbuzz.kicad_pcb out.stl --skip J9,U2

For the encoder board, --no-encoder leaves the encoder out and widens its
holes, so the print can be tested with a real encoder.

The project is copied to a temporary directory, so nothing in it is changed.
Requires kicad-cli on PATH.
"""

import argparse
import math
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

import manifold3d as m3d
import numpy as np
import trimesh
from matplotlib.font_manager import FontProperties
from matplotlib.textpath import TextPath

# Connector on the back side. It is not drawn as a block; its holes are widened.
# Boards without it skip the widening and the pin 1 marker.
HEADER_REF = "J2"
HEADER_DRILL_MM = 1.3
HEADER_FOOTPRINT = "PinHeader_2x20"

# Parts left out when --skip is not given, so that the real ones can be fitted to
# the print: J9 is the GPS module's header, JP1 and JP3 are jumper headers and
# the others are JST connectors.
DEFAULT_SKIP = ("J1", "J3", "J5", "J6", "J9", "JP1", "JP3")

# Heights in mm that replace the KiCad 3D model's height, for parts with no model
# or with a model of the wrong height. F1 is an estimate. C14-C17 are 20 mm tall
# according to their datasheet, about twice the height of KiCad's model.
FALLBACK_HEIGHTS = {"F1": 1.8, "C14": 20.0, "C15": 20.0, "C16": 20.0, "C17": 20.0}
DEFAULT_HEIGHT = 0.6
MIN_HEIGHT = 0.6

# KiCad has no 3D model for the EC11 encoder, so it is drawn as a body, a
# threaded bushing and a shaft. Heights are from the board surface and are
# typical EC11E values for a 20 mm shaft; measure your encoder and adjust.
ENCODER_FOOTPRINT = "RotaryEncoder_Alps_EC11E"
ENCODER_SHAFT_CENTER = (7.5, 2.5)  # In footprint coordinates
ENCODER_BODY = (12.0, 11.6, 6.5)  # Width, depth, height
ENCODER_BUSHING = (7.0, 11.5)  # Diameter, top
ENCODER_SHAFT = (6.0, 20.0)  # Diameter, top
# With --no-encoder, the holes are widened so a real encoder fits the print.
# The slots are kept within their pads, or KiCad rejects the board.
ENCODER_PIN_DRILL_MM = 1.5
ENCODER_TAB_DRILL_MM = (3.2, 2.0)

COURTYARD_INSET = 0.3
HEIGHT_SEARCH_MARGIN = 0.05
LABEL_SIZES = (3.0, 2.2)
LABEL_DEPTH = 0.4
LABEL_MARGIN = 0.8
MIN_LABEL_BLOCK_HEIGHT = 1.0
# A keepout closer to the board edge than this runs out through the edge,
# because the remaining wall would be too thin to print.
MIN_PRINTABLE_WALL = 1.0


def parse_sexpr(text):
    """Parse a KiCad S-expression file into nested lists."""
    pos = 0

    def parse_list():
        nonlocal pos
        result = []
        pos += 1
        while True:
            while text[pos] in " \t\r\n":
                pos += 1
            char = text[pos]
            if char == "(":
                result.append(parse_list())
            elif char == ")":
                pos += 1
                return result
            elif char == '"':
                end = pos + 1
                value = []
                while text[end] != '"':
                    if text[end] == "\\":
                        end += 1
                    value.append(text[end])
                    end += 1
                result.append("".join(value))
                pos = end + 1
            else:
                end = pos
                while text[end] not in " \t\r\n()":
                    end += 1
                result.append(text[pos:end])
                pos = end

    while text[pos] != "(":
        pos += 1
    return parse_list()


def children(node, key):
    return [c for c in node if isinstance(c, list) and c and c[0] == key]


def child(node, key):
    found = children(node, key)
    return found[0] if found else None


def rotate(x, y, origin_x, origin_y, degrees):
    angle = math.radians(-degrees)
    return (
        origin_x + x * math.cos(angle) - y * math.sin(angle),
        origin_y + x * math.sin(angle) + y * math.cos(angle),
    )


def graphic_points(graphic):
    center = child(graphic, "center")
    if center:
        # A circle is given as its center and a point on it
        cx, cy = float(center[1]), float(center[2])
        end = child(graphic, "end")
        radius = math.hypot(float(end[1]) - cx, float(end[2]) - cy)
        return [(cx - radius, cy - radius), (cx + radius, cy + radius)]
    points = []
    for key in ("start", "mid", "end"):
        point = child(graphic, key)
        if point:
            points.append((float(point[1]), float(point[2])))
    polygon = child(graphic, "pts")
    if polygon:
        points += [(float(p[1]), float(p[2])) for p in children(polygon, "xy")]
    return points


def round_courtyards(board):
    """Return the references of footprints whose courtyard is a circle."""
    result = set()
    for footprint in children(board, "footprint"):
        reference = next(
            p[2] for p in children(footprint, "property") if p[1] == "Reference"
        )
        kinds = {
            graphic[0] for graphic in footprint
            if isinstance(graphic, list) and graphic and child(graphic, "layer")
            and "CrtYd" in child(graphic, "layer")[1]
        }
        if kinds == {"fp_circle"}:
            result.add(reference)
    return result


def read_courtyards(board):
    """Return {reference: (x0, y0, x1, y1)} in board coordinates."""
    result = {}
    for footprint in children(board, "footprint"):
        at = child(footprint, "at")
        x, y = float(at[1]), float(at[2])
        angle = float(at[3]) if len(at) > 3 else 0.0
        reference = next(
            p[2] for p in children(footprint, "property") if p[1] == "Reference"
        )
        points = []
        for kind in ("fp_line", "fp_rect", "fp_poly", "fp_circle", "fp_arc"):
            for graphic in children(footprint, kind):
                layer = child(graphic, "layer")
                if layer and "CrtYd" in layer[1]:
                    points += [
                        rotate(px, py, x, y, angle)
                        for px, py in graphic_points(graphic)
                    ]
        if points:
            xs, ys = zip(*points)
            result[reference] = (min(xs), min(ys), max(xs), max(ys))
    return result


def read_placements(board):
    """Return {reference: (footprint name, x, y, angle)}."""
    result = {}
    for footprint in children(board, "footprint"):
        at = child(footprint, "at")
        reference = next(
            p[2] for p in children(footprint, "property") if p[1] == "Reference"
        )
        angle = float(at[3]) if len(at) > 3 else 0.0
        result[reference] = (footprint[1], float(at[1]), float(at[2]), angle)
    return result


def read_pad(board, reference, number):
    """Return the board position of one pad of a footprint."""
    for footprint in children(board, "footprint"):
        references = [
            p[2] for p in children(footprint, "property") if p[1] == "Reference"
        ]
        if references != [reference]:
            continue
        at = child(footprint, "at")
        x, y = float(at[1]), float(at[2])
        angle = float(at[3]) if len(at) > 3 else 0.0
        for pad in children(footprint, "pad"):
            if pad[1] == number:
                pad_at = child(pad, "at")
                return rotate(float(pad_at[1]), float(pad_at[2]), x, y, angle)
    raise ValueError(f"No pad {reference}.{number} on the board")


def read_keepouts(board):
    """Return the bounding box of every rule area on a copper layer."""
    result = []
    for zone in children(board, "zone"):
        if not child(zone, "keepout"):
            continue
        layers = child(zone, "layers") or child(zone, "layer")
        if not any(str(name).endswith(".Cu") for name in layers[1:]):
            continue
        outline = child(child(zone, "polygon"), "pts")
        points = [(float(p[1]), float(p[2])) for p in children(outline, "xy")]
        xs, ys = zip(*points)
        result.append((min(xs), min(ys), max(xs), max(ys)))
    return result


def widen_holes(path, round_drill, oval_drill=None, footprint_name=None,
                reference=None):
    """Enlarge the drills of footprints in the temporary copy of the board.

    Footprints are picked by footprint name or by reference. Return False if
    the board has no such footprint.
    """
    text = path.read_text()
    matches = []
    for match in re.finditer(r"\n\t\(footprint \"([^\"]*)\"", text):
        start = match.start()
        # A footprint ends at the first closing parenthesis on its own
        # indentation level
        end = text.index("\n\t)", start) + 3
        section = text[start:end]
        if footprint_name and footprint_name not in match.group(1):
            continue
        if reference and f'(property "Reference" "{reference}"' not in section:
            continue
        matches.append((start, end))
    for start, end in reversed(matches):
        section, count = re.subn(
            r"\(drill [\d.]+\)", f"(drill {round_drill})", text[start:end]
        )
        if oval_drill:
            section, ovals = re.subn(
                r"\(drill oval [\d.]+ [\d.]+\)",
                f"(drill oval {oval_drill[0]} {oval_drill[1]})", section,
            )
            count += ovals
        # A skipped part may be surface mounted, with nothing to widen
        if not count and footprint_name:
            raise ValueError(f"{footprint_name} footprint has no drills")
        text = text[:start] + section + text[end:]
    path.write_text(text)
    return bool(matches)


def run_export(board_path, output, *flags):
    subprocess.run(
        ["kicad-cli", "pcb", "export", "stl", "--force", *flags,
         "-o", str(output), str(board_path)],
        check=True, capture_output=True, text=True,
    )
    return trimesh.load(output)


def to_manifold(mesh):
    return m3d.Manifold(
        m3d.Mesh(
            vert_properties=np.array(mesh.vertices, dtype=np.float32),
            tri_verts=np.array(mesh.faces, dtype=np.uint32),
        )
    )


def box(x0, y0, x1, y1, z0, z1):
    """Make a box from board coordinates; the STL has Y pointing the other way."""
    return m3d.Manifold.cube([x1 - x0, y1 - y0, z1 - z0]).translate([x0, -y1, z0])


def text_outline(text, center_x, center_y, size, rotated=False):
    path = TextPath((0, 0), text, size=size, prop=FontProperties(family="DejaVu Sans", weight="bold"))
    polygons = [
        np.array(p[:-1], dtype=float) for p in path.to_polygons() if len(p) > 3
    ]
    points = np.vstack(polygons)
    low, high = points.min(0), points.max(0)
    middle = (low + high) / 2
    contours = []
    for polygon in polygons:
        polygon = polygon - middle
        if rotated:
            polygon = np.stack([-polygon[:, 1], polygon[:, 0]], 1)
        contours.append(polygon + [center_x, -center_y])
    return m3d.CrossSection(contours, m3d.FillRule.EvenOdd), high - low


def component_height(vertices, courtyard, board_top, reference):
    if reference in FALLBACK_HEIGHTS:
        return FALLBACK_HEIGHTS[reference], "estimate"
    # A large flat body only has vertices at its corners, and an imported
    # footprint's courtyard can match the body exactly, so search the whole
    # courtyard. DRC guarantees that no other part overlaps it.
    x0, y0, x1, y1 = courtyard
    margin = HEIGHT_SEARCH_MARGIN
    inside = (
        (vertices[:, 0] > x0 - margin) & (vertices[:, 0] < x1 + margin)
        & (-vertices[:, 1] > y0 - margin) & (-vertices[:, 1] < y1 + margin)
        & (vertices[:, 2] > board_top + 0.05)
    )
    if not inside.any():
        return DEFAULT_HEIGHT, "default"
    return max(float(vertices[inside, 2].max() - board_top), MIN_HEIGHT), "model"


def component_block(reference, courtyard, height, board_top):
    x0, y0, x1, y1 = courtyard
    inset = COURTYARD_INSET
    block = box(x0 + inset, y0 + inset, x1 - inset, y1 - inset,
                board_top - 0.2, board_top + height)
    width, depth = x1 - x0 - 2 * inset, y1 - y0 - 2 * inset
    if height < MIN_LABEL_BLOCK_HEIGHT:
        return block
    for size in LABEL_SIZES:
        outline, extent = text_outline(
            reference, (x0 + x1) / 2, (y0 + y1) / 2, size, rotated=depth > width
        )
        if (extent[0] < max(width, depth) - LABEL_MARGIN
                and extent[1] < min(width, depth) - LABEL_MARGIN):
            cutter = outline.extrude(LABEL_DEPTH * 2)
            return block - cutter.translate([0, 0, board_top + height - LABEL_DEPTH])
    return block


def model_shape(vertices, courtyard, board_top, height):
    """Return the convex hull of a part's 3D model, stretched to height.

    Return None if the courtyard holds no model.
    """
    x0, y0, x1, y1 = courtyard
    margin = HEIGHT_SEARCH_MARGIN
    inside = (
        (vertices[:, 0] > x0 - margin) & (vertices[:, 0] < x1 + margin)
        & (-vertices[:, 1] > y0 - margin) & (-vertices[:, 1] < y1 + margin)
        & (vertices[:, 2] > board_top + 0.05)
    )
    if not inside.any():
        return None
    points = vertices[inside].astype(float)
    # Follow FALLBACK_HEIGHTS if it overrides the model's height
    model_height = points[:, 2].max() - board_top
    points[:, 2] = board_top + (points[:, 2] - board_top) * height / model_height
    # Sink the base into the plate so the two join
    base = points.copy()
    base[:, 2] = board_top - 0.2
    return m3d.Manifold.hull_points(np.vstack([points, base]))


def encoder_block(placement, board_top):
    _, x, y, angle = placement
    center_x, center_y = rotate(*ENCODER_SHAFT_CENTER, x, y, angle)
    width, depth, height = ENCODER_BODY
    body = m3d.Manifold.cube([width, depth, height + 0.2], center=True).translate(
        [0, 0, (height - 0.2) / 2]
    )
    # The body is not square, so it follows the footprint rotation
    body = body.rotate([0, 0, angle])
    bushing = m3d.Manifold.cylinder(ENCODER_BUSHING[1], ENCODER_BUSHING[0] / 2,
                                    ENCODER_BUSHING[0] / 2, 64)
    shaft = m3d.Manifold.cylinder(ENCODER_SHAFT[1], ENCODER_SHAFT[0] / 2,
                                  ENCODER_SHAFT[0] / 2, 64)
    return (body + bushing + shaft).translate([center_x, -center_y, board_top])


def build(board_path, output_path, with_encoder=True, skip=None, model=()):
    """Write the mock-up. skip=None leaves out DEFAULT_SKIP, if present."""
    warn_skip = skip is not None
    skip = DEFAULT_SKIP if skip is None else skip
    board_path = board_path.resolve()
    source = board_path.parent
    board = parse_sexpr(board_path.read_text())

    with tempfile.TemporaryDirectory() as work_name:
        work = Path(work_name)
        for name in source.iterdir():
            if name.suffix == ".kicad_pro" or name.name == "fp-lib-table":
                shutil.copy(name, work)
        for folder in ("radbuzz.pretty", "3dmodels"):
            if (source / folder).exists():
                shutil.copytree(source / folder, work / folder)
        copy = work / board_path.name
        shutil.copy(board_path, copy)
        has_header = widen_holes(copy, HEADER_DRILL_MM,
                                 footprint_name=HEADER_FOOTPRINT)
        skipped = [
            r for r in skip if widen_holes(copy, HEADER_DRILL_MM, reference=r)
        ]
        for reference in sorted(set(skip) - set(skipped)) if warn_skip else []:
            print(f"Warning: --skip {reference}: no such part on the board")
        if not with_encoder:
            widen_holes(copy, ENCODER_PIN_DRILL_MM, ENCODER_TAB_DRILL_MM,
                        footprint_name=ENCODER_FOOTPRINT)

        courtyards = read_courtyards(board)
        placements = read_placements(board)
        encoders = [
            r for r in courtyards if ENCODER_FOOTPRINT in placements[r][0]
        ]
        references = [
            r for r in courtyards
            if r != HEADER_REF and not r.startswith("H") and r not in encoders
            and r not in skipped
        ]
        shaped = (set(model) | round_courtyards(board)) & set(references)
        for reference in sorted(set(model) - set(courtyards)):
            print(f"Warning: --model {reference}: no such part on the board")
        plate_mesh = run_export(copy, work / "plate.stl", "--board-only")
        parts_mesh = run_export(
            copy, work / "parts.stl", "--subst-models",
            "--component-filter", ",".join(references),
        )

    x_min, y_neg_min, _ = plate_mesh.bounds[0]
    x_max, y_neg_max, board_top = plate_mesh.bounds[1]
    y_min, y_max = -y_neg_max, -y_neg_min
    result = to_manifold(plate_mesh)

    # Enable to cut out keepouts
    if False:
        for x0, y0, x1, y1 in read_keepouts(board):
            if x0 - x_min < MIN_PRINTABLE_WALL:
                x0 = x_min - 1
            if x_max - x1 < MIN_PRINTABLE_WALL:
                x1 = x_max + 1
            if y0 - y_min < MIN_PRINTABLE_WALL:
                y0 = y_min - 1
            if y_max - y1 < MIN_PRINTABLE_WALL:
                y1 = y_max + 1
            result = result - box(x0, y0, x1, y1, -1, board_top + 1)

    report = []
    for reference in references:
        height, origin = component_height(
            parts_mesh.vertices, courtyards[reference], board_top, reference
        )
        shape = None
        if reference in shaped:
            shape = model_shape(
                parts_mesh.vertices, courtyards[reference], board_top, height
            )
        if shape is None:
            shape = component_block(
                reference, courtyards[reference], height, board_top
            )
        else:
            origin += ", model shape"
        report.append((reference, height, origin))
        result = result + shape

    for reference in encoders if with_encoder else []:
        result = result + encoder_block(placements[reference], board_top)
        report.append((reference, ENCODER_SHAFT[1], "encoder estimate"))

    if has_header:
        pin1_x, pin1_y = read_pad(board, HEADER_REF, "1")
        outline, _ = text_outline("PIN 1 +5V", pin1_x - 7, pin1_y - 5.5, 2.6)
        result = result - outline.extrude(1.0).translate([0, 0, board_top - 0.4])
        result = result - m3d.Manifold.cylinder(2, 1.1, 1.1, 48).translate(
            [pin1_x + 2.9, -pin1_y, board_top - 0.5]
        )

    mesh = result.to_mesh()
    final = trimesh.Trimesh(mesh.vert_properties[:, :3], mesh.tri_verts, process=True)
    if not final.is_volume:
        raise RuntimeError("The mock-up is not a closed solid")
    final.export(output_path)

    print(f"Wrote {output_path}")
    print(f"Size: {final.extents.round(2).tolist()} mm")
    for reference, height, origin in sorted(report, key=lambda r: -r[1])[:8]:
        print(f"  {reference:5} {height:5.1f} mm  {origin}")
    guessed = sorted(
        r for r, _, origin in report if not origin.startswith("model")
    )
    print(f"Not from a 3D model: {', '.join(guessed)}")
    if skipped:
        print(f"Skipped: {', '.join(skipped)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("board", type=Path, help="Path to the .kicad_pcb file")
    parser.add_argument("output", type=Path, help="STL file to write")
    parser.add_argument(
        "--no-encoder", action="store_true",
        help="Leave out the encoder and widen its holes to fit a real one",
    )
    parser.add_argument(
        "--skip", type=references_list, default=None,
        help="Comma-separated parts to leave out; through-hole pins get "
        f"widened holes (default: {','.join(DEFAULT_SKIP)}; '' skips none)",
    )
    parser.add_argument(
        "--model", type=references_list, default=(),
        help="Comma-separated parts to draw in the shape of their 3D model",
    )
    arguments = parser.parse_args()
    build(arguments.board, arguments.output,
          with_encoder=not arguments.no_encoder, skip=arguments.skip,
          model=arguments.model)


def references_list(text):
    return tuple(r.strip() for r in text.split(",") if r.strip())


if __name__ == "__main__":
    main()
