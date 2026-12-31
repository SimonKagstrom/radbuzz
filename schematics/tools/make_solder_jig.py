#!/usr/bin/env python3
"""Generate 3D-printable jigs that hold the board while soldering.

There are two jigs, since the hand-soldered parts sit on both sides:

connectors: The board lies with the component side down, on posts that are
    taller than the capacitors. Each connector on the top side has a pocket
    which presses it against the board. Solder from the bottom side.
header: The board lies with the component side up. The 40-pin header J2 stands
    in slots below the board, with its short pins down, since those go in the
    host board's socket. Solder the long pins from the top side.

Do the connectors first: J2's plastic is in the way of JP3's joints.

The board can be fixed with M2.5 screws through its mounting holes, straight
into the plastic. The jigs print without supports, in the orientation they are
written.

The setup is the same as for make_mockup.py. Usage, from the schematics
directory:
    venv/bin/python tools/make_solder_jig.py connectors radbuzz.kicad_pcb out.stl
    venv/bin/python tools/make_solder_jig.py header radbuzz.kicad_pcb out.stl

Requires kicad-cli on PATH.
"""

import argparse
import sys
import tempfile
from pathlib import Path

import manifold3d as m3d
import numpy as np
import trimesh

sys.dont_write_bytecode = True
import make_mockup as mockup  # noqa: E402

BOARD_THICKNESS = 1.6
BASE_THICKNESS = 2.4

# Space between the base and the tallest part, or the longest header pin
FLOOR_GAP = 3.0

# The board rests on corner posts, with a lip that is lower than the board
EDGE_CLEARANCE = 0.3
LIP_WALL = 2.0
LIP_HEIGHT = 1.2
CORNER_MARGIN = 3.0  # From the center of the mounting hole
SCREW_PILOT = 2.1  # M2.5, cuts its own thread
SCREW_DEPTH = 10.0
# A post at the middle of the long edge without connectors. It is shallow, to
# stay clear of the pads.
EDGE_POST = (12.0, 1.5)  # Width, depth under the board

# Pockets for connectors with a shroud (JST)
POCKET_DEPTH = 3.0
POCKET_CLEARANCE = 0.4
POCKET_WALL = 1.6
FLARE = 0.6  # Widening at the pocket opening, to guide the part in

# Pin headers rest on their plastic, with the pins in slots
PIN_WIDTH = 0.64
PIN_PLASTIC = 2.54
PIN_LENGTH = 6.1  # The long end, so that a header fits either way around
PIN_CLEARANCE = 0.3
PIN_WALL = 1.4

# A 2x20 socket, for --socket
SOCKET_HEIGHT = 8.5
SOCKET_WIDTH = 5.08

# Room for solder and lead ends on the bottom side
LEAD_LENGTH = 2.2

# What is left of the header jig's base around the cutouts
BASE_RIM = 9.0
BASE_CROSSBAR = 10.0

FOOT = 3.0  # Widening of the posts at the base
LABEL_SIZE = 4.0
LABEL_DEPTH = 0.6


class Frame:
    """Convert from board coordinates to the jig, which is seen from above."""

    def __init__(self, component_side_down):
        self.sign = -1 if component_side_down else 1

    def box(self, rect, z0, z1):
        x0, y0, x1, y1 = rect
        x0, x1 = sorted((x0 * self.sign, x1 * self.sign))
        return mockup.box(x0, y0, x1, y1, z0, z1)

    def cylinder(self, x, y, diameter, z0, z1):
        return m3d.Manifold.cylinder(
            z1 - z0, diameter / 2, diameter / 2, 32
        ).translate([x * self.sign, -y, z0])

    def text(self, text, x, y, size, z_top):
        outline, _ = mockup.text_outline(text, x * self.sign, y, size)
        return outline.extrude(LABEL_DEPTH + 1).translate(
            [0, 0, z_top - LABEL_DEPTH]
        )


def grow(rect, margin):
    return (rect[0] - margin, rect[1] - margin, rect[2] + margin, rect[3] + margin)


def union(shapes):
    return m3d.Manifold.batch_boolean(list(shapes), m3d.OpType.Add)


def hull(shapes):
    return m3d.Manifold.batch_hull(list(shapes))


def bounds(points):
    xs, ys = zip(*points)
    return min(xs), min(ys), max(xs), max(ys)


def read_pads(board):
    """Return {reference: [(x, y, diameter)]} for the through-hole pads."""
    result = {}
    for footprint in mockup.children(board, "footprint"):
        at = [float(v) for v in mockup.child(footprint, "at")[1:]]
        angle = at[2] if len(at) > 2 else 0.0
        reference = next(
            p[2] for p in mockup.children(footprint, "property")
            if p[1] == "Reference"
        )
        for pad in mockup.children(footprint, "pad"):
            if pad[2] != "thru_hole":
                continue
            x, y = (float(v) for v in mockup.child(pad, "at")[1:3])
            size = max(float(v) for v in mockup.child(pad, "size")[1:3])
            position = mockup.rotate(x, y, at[0], at[1], angle)
            result.setdefault(reference, []).append((*position, size))
    return result


def clip_above(triangles, z):
    """Return the points that outline the triangles' surface above z."""
    start = triangles.reshape(-1, 3)
    end = np.roll(triangles, -1, axis=1).reshape(-1, 3)
    crossing = (start[:, 2] > z) != (end[:, 2] > z)
    a, b = start[crossing], end[crossing]
    cut = a + (b - a) * ((z - a[:, 2]) / (b[:, 2] - a[:, 2]))[:, None]
    return np.vstack([start[start[:, 2] > z], cut])


def read_parts(board_path, references, courtyards):
    """Return {reference: triangles}, from KiCad's 3D models.

    The top of the board is at z = 0.
    """
    with tempfile.TemporaryDirectory() as work:
        mesh = mockup.run_export(
            board_path, Path(work) / "parts.stl", "--subst-models",
            "--no-board-body", "--component-filter", ",".join(references),
        )
    mesh.apply_translation([0, 0, -BOARD_THICKNESS])
    corners = mesh.triangles
    result = {}
    for reference in references:
        x0, y0, x1, y1 = grow(courtyards[reference], 0.05)
        inside = (
            (corners[:, :, 0] > x0) & (corners[:, :, 0] < x1)
            & (-corners[:, :, 1] > y0) & (-corners[:, :, 1] < y1)
        ).all(axis=1)
        if inside.any():
            result[reference] = corners[inside]
    return result


def part_height(reference, parts):
    if reference in mockup.FALLBACK_HEIGHTS:
        return mockup.FALLBACK_HEIGHTS[reference]
    if reference in parts:
        return float(parts[reference][:, :, 2].max())
    return mockup.DEFAULT_HEIGHT


def pin_rows(pads):
    """Return the outline of each row of pins, along the longer direction."""
    x0, y0, x1, y1 = bounds([(x, y) for x, y, _ in pads])
    axis = 1 if x1 - x0 >= y1 - y0 else 0
    rows = {}
    for x, y, _ in pads:
        rows.setdefault(round((x, y)[axis], 2), []).append((x, y))
    return [grow(bounds(row), PIN_WIDTH / 2) for row in rows.values()]


def post(frame, rect, top):
    """Make a post with a wider foot."""
    foot = hull([
        frame.box(grow(rect, FOOT), 0, BASE_THICKNESS),
        frame.box(rect, 0, min(BASE_THICKNESS + 2 * FOOT, top)),
    ])
    return frame.box(rect, 0, top) + foot


def pocket(frame, rect, clearance, bottom, top):
    """Make the cutout for a part, slightly wider at the opening."""
    inner = grow(rect, clearance)
    flare = hull([
        frame.box(inner, top - 2 * FLARE, top + 0.01),
        frame.box(grow(inner, FLARE), top, top + 0.01),
    ])
    return frame.box(inner, bottom, top + 0.01) + flare


def pin_header_holder(frame, pads, board_z):
    rows = pin_rows(pads)
    top = board_z - PIN_PLASTIC
    outline = bounds([p for r in rows for p in (r[:2], r[2:])])
    holder = post(frame, grow(outline, PIN_CLEARANCE + PIN_WALL), top)
    for row in rows:
        holder -= pocket(frame, row, PIN_CLEARANCE, BASE_THICKNESS, top)
    return holder


def shroud_holder(frame, outline, height, board_z):
    seat = board_z - height
    top = seat + POCKET_DEPTH
    holder = post(frame, grow(outline, POCKET_CLEARANCE + POCKET_WALL), top)
    return holder - pocket(frame, outline, POCKET_CLEARANCE, seat, top)


def board_supports(frame, outline, holes, board_z, edge_y):
    """Make the base, the corner posts and the post at the edge edge_y."""
    outside = grow(outline, EDGE_CLEARANCE + LIP_WALL)
    lip_z = board_z + LIP_HEIGHT
    result = [frame.box(outside, 0, BASE_THICKNESS)]
    center_x = (outline[0] + outline[2]) / 2
    center_y = (outline[1] + outline[3]) / 2
    for x, y in holes:
        corner_x = outside[0] if x < center_x else outside[2]
        corner_y = outside[1] if y < center_y else outside[3]
        inner_x = x + CORNER_MARGIN * (1 if x < center_x else -1)
        inner_y = y + CORNER_MARGIN * (1 if y < center_y else -1)
        rect = bounds([(corner_x, corner_y), (inner_x, inner_y)])
        result.append(frame.box(rect, 0, lip_z))
    width, depth = EDGE_POST
    top_edge = edge_y < center_y
    edge = (center_x - width / 2, outside[1] if top_edge else edge_y - depth,
            center_x + width / 2, edge_y + depth if top_edge else outside[3])
    result.append(frame.box(edge, 0, lip_z))
    supports = union(result)
    supports -= frame.box(grow(outline, EDGE_CLEARANCE), board_z, lip_z + 1)
    for x, y in holes:
        supports -= frame.cylinder(x, y, SCREW_PILOT, board_z - SCREW_DEPTH,
                                   board_z + 1)
    return supports


def engrave(frame, jig, text, spots):
    """Engrave text in the base, at the first spot which is free."""
    for x, y in spots:
        letters = frame.text(text, x, y, LABEL_SIZE, BASE_THICKNESS)
        x0, y0, _, x1, y1, _ = letters.bounding_box()
        margin = 0.5
        area = m3d.Manifold.cube(
            [x1 - x0 + 2 * margin, y1 - y0 + 2 * margin, 1]
        ).translate([x0 - margin, y0 - margin, 0])
        above = area.translate([0, 0, BASE_THICKNESS + 0.01])
        below = area.translate([0, 0, BASE_THICKNESS - 1])
        # Below must be solid, or there is another label or no base
        if ((jig ^ above).is_empty()
                and (below - jig).volume() < 1e-3):
            return jig - letters
    print(f"Warning: no room for the label {text}")
    return jig


def base_cutouts(frame, outline, holder):
    """Return two windows between the edge and the holder, to save material."""
    x0, y0, x1, _ = grow(outline, -BASE_RIM)
    y1 = -holder.bounding_box()[4] - 2.0
    center_x = (x0 + x1) / 2
    return union(
        frame.box((left, y0, right, y1), -1, BASE_THICKNESS + 1)
        for left, right in ((x0, center_x - BASE_CROSSBAR / 2),
                            (center_x + BASE_CROSSBAR / 2, x1))
    )


def check(frame, pieces, obstacles, board_z):
    """Raise an error if the jig touches something it is not meant to hold.

    obstacles is a list of (reference, rectangle, height).
    """
    hits = []
    for reference, rect, height in obstacles:
        volume = frame.box(rect, board_z - height, board_z)
        for name, piece in pieces.items():
            if name != reference and (piece ^ volume).volume() > 1e-3:
                hits.append(f"{reference} and the holder for {name}")
    if hits:
        raise RuntimeError(f"Collision between {', '.join(hits)}")


def build(kind, board_path, output_path, parts=None, socket=False):
    board_path = board_path.resolve()
    board = mockup.parse_sexpr(board_path.read_text())
    courtyards = mockup.read_courtyards(board)
    pads = read_pads(board)
    placements = mockup.read_placements(board)
    holes = [p[1:3] for r, p in placements.items() if r.startswith("H")]
    outline = bounds([
        point for name in ("gr_line", "gr_arc", "gr_rect")
        for graphic in mockup.children(board, name)
        if mockup.child(graphic, "layer")[1] == "Edge.Cuts"
        for point in mockup.graphic_points(graphic)
    ])

    frame = Frame(component_side_down=kind == "connectors")
    pieces = {}
    if kind == "connectors":
        held = parts or mockup.DEFAULT_SKIP
        references = [
            r for r in courtyards
            if r != mockup.HEADER_REF and not r.startswith("H")
        ]
        missing = set(held) - set(references)
        if missing:
            raise ValueError(f"Not on the top side: {', '.join(sorted(missing))}")
        meshes = read_parts(board_path, references, courtyards)
        heights = {r: part_height(r, meshes) for r in references}
        board_z = BASE_THICKNESS + FLOOR_GAP + max(heights.values())
        edge_y = outline[3]
        for reference in held:
            if "PinHeader" in placements[reference][0]:
                pieces[reference] = pin_header_holder(
                    frame, pads[reference], board_z
                )
                continue
            tip = clip_above(meshes[reference], heights[reference] - POCKET_DEPTH)
            pieces[reference] = shroud_holder(
                frame, bounds([(x, -y) for x, y, _ in tip]),
                heights[reference], board_z,
            )
        obstacles = [(r, courtyards[r], heights[r]) for r in references]
        # J2's long pins, in case it is already soldered
        obstacles += [
            (mockup.HEADER_REF, grow((x, y, x, y), size / 2),
             PIN_LENGTH - BOARD_THICKNESS)
            for x, y, size in pads[mockup.HEADER_REF]
        ]
        title = "COMPONENTS DOWN"
    else:
        edge_y = outline[1]
        header = pads[mockup.HEADER_REF]
        x0, y0, x1, y1 = bounds([(x, y) for x, y, _ in header])
        if socket:
            board_z = BASE_THICKNESS + FLOOR_GAP + SOCKET_HEIGHT
            margin = (SOCKET_WIDTH - (y1 - y0)) / 2
            pieces[mockup.HEADER_REF] = shroud_holder(
                frame, grow((x0, y0, x1, y1), margin), SOCKET_HEIGHT, board_z
            )
        else:
            board_z = BASE_THICKNESS + FLOOR_GAP + PIN_PLASTIC + PIN_LENGTH
            pieces[mockup.HEADER_REF] = pin_header_holder(frame, header, board_z)
        held = [mockup.HEADER_REF]
        obstacles = [
            (r, grow((x, y, x, y), size / 2), LEAD_LENGTH)
            for r, items in pads.items() if not r.startswith("H")
            for x, y, size in items
        ]
        title = "COMPONENTS UP"

    pieces["the board"] = board_supports(frame, outline, holes, board_z, edge_y)
    if kind == "header":
        pieces["the board"] -= base_cutouts(
            frame, outline, pieces[mockup.HEADER_REF]
        )
    check(frame, pieces, obstacles, board_z)

    # Nothing may reach past the edge of the base
    base = grow(outline, EDGE_CLEARANCE + LIP_WALL)
    result = union(pieces.values()) ^ frame.box(base, 0, board_z + LIP_HEIGHT)
    center_x = (outline[0] + outline[2]) / 2
    center_y = (outline[1] + outline[3]) / 2
    labels = []
    for reference in held:
        rx0, ry0, rx1, ry1 = bounds([(x, y) for x, y, _ in pads[reference]])
        x, y = (rx0 + rx1) / 2, (ry0 + ry1) / 2
        # Beside the post, preferably towards the middle of the board
        side = 1 if y < center_y else -1
        labels.append((reference, [
            (x + dx, y + side * dy)
            for dy in (9, 10, 11, 12, -9, -10, -11, -12, 0)
            for dx in (0, 4, -4, 8, -8, 10, -10, 12, -12)
        ]))
    labels.append((title, [
        (center_x + dx, center_y + dy)
        for dy in (0, 3, -3, 6, -6, 9, -9, 12, -12, -25.5) for dx in (0, 10, -10, 20, -20)
    ]))
    for text, spots in labels:
        result = engrave(frame, result, text, spots)

    mesh = result.to_mesh()
    final = trimesh.Trimesh(mesh.vert_properties[:, :3], mesh.tri_verts, process=True)
    if not final.is_volume or len(result.decompose()) != 1:
        raise RuntimeError("The jig is not one closed solid")
    final.export(output_path)
    print(f"Wrote {output_path}")
    print(f"Size: {final.extents.round(1).tolist()} mm, "
          f"{final.volume / 1000:.0f} cm3 if printed solid")
    print(f"Holds: {', '.join(held)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("kind", choices=("connectors", "header"))
    parser.add_argument("board", type=Path, help="Path to the .kicad_pcb file")
    parser.add_argument("output", type=Path, help="STL file to write")
    parser.add_argument(
        "--parts", type=mockup.references_list, default=None,
        help="Comma-separated parts to hold in the connectors jig "
        f"(default: {','.join(mockup.DEFAULT_SKIP)})",
    )
    parser.add_argument(
        "--socket", action="store_true",
        help="J2 is a female socket and not a pin header",
    )
    arguments = parser.parse_args()
    build(arguments.kind, arguments.board, arguments.output,
          parts=arguments.parts, socket=arguments.socket)


if __name__ == "__main__":
    main()
