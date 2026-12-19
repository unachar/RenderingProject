"""Reference experiment for a conforming 2:1 Freudenthal transition.

Run: python3 tools/test_planet_transition_topology.py

This fixture creates a single global dyadic complex on an integer lattice.
It is not the engine's renderer, a production mesher, or a Transvoxel
implementation. Every coarse cube with a split edge consumes the same
canonical face triangulation as its neighbor; only these cubes use a
center-coned transition. Fine cubes and unaffected coarse cubes use the
fixed six tetrahedra used by FieldSurface. No skirts or epsilon welding.

Tetrahedron faces and extracted edges are keyed by exact lattice support.
Iso vertices have rational coordinates. Winding is tested by an integer
determinant, not by comparing rounded floats. The hard-coded fields are
positive on the outer cube; all their extracted edges must have two
oppositely directed incidences. This is not a manifold guarantee for
arbitrary singular zero sets (such as two solids touching at one vertex).
"""

from collections import Counter, defaultdict
from itertools import combinations, product


GRID = 3                        # three coarse cubes on each axis
OUTER = 2 * GRID                # fine-grid units
COARSE_CUBES = tuple(product(range(GRID), repeat=3))
COARSE_SET = set(COARSE_CUBES)
FREUDENTHAL = ((0, 1, 3, 7), (0, 1, 5, 7), (0, 2, 3, 7),
               (0, 2, 6, 7), (0, 4, 5, 7), (0, 4, 6, 7))
BOUNDARY_FACES = tuple(combinations(range(4), 3))
DIRECTED_TRIANGLE_EDGES = ((0, 1), (1, 2), (2, 0))
CENTER_NEIGHBORS = ((0, 1, 1), (2, 1, 1), (1, 0, 1),
                    (1, 2, 1), (1, 1, 0), (1, 1, 2))


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])


def origin(coarse):
    return tuple(2 * v for v in coarse)


def corners(lo, span):
    return tuple(add(lo, tuple(span * ((i >> axis) & 1) for axis in range(3)))
                 for i in range(8))


def edge(a, b):
    return (a, b) if a < b else (b, a)


def cube_edges(verts):
    return (edge(verts[i], verts[i | (1 << axis)]) for i in range(8)
            for axis in range(3) if not (i & (1 << axis)))


def split_tri_edges(triangle, marked_edges):
    """Preserve the preexisting face diagonal and deterministically split marked edges."""
    parts = [triangle]
    initial_edges = sorted(edge(triangle[i], triangle[j])
                           for i, j in DIRECTED_TRIANGLE_EDGES)
    for a, b in initial_edges:
        if (a, b) not in marked_edges:
            continue
        for i, part in enumerate(parts):
            if a in part and b in part:
                c = next(p for p in part if p != a and p != b)
                m = tuple((x + y) // 2 for x, y in zip(a, b))
                parts[i:i + 1] = [(a, m, c), (m, b, c)]
                break
        else:
            raise AssertionError("lost a marked original triangle edge")
    return parts


def face_vertices(lo, axis, side, u, v):
    # Axes and origin do not depend on which neighbor owns the face.
    point = list(lo)
    point[axis] += 2 * side
    point[(axis + 1) % 3] += u
    point[(axis + 2) % 3] += v
    return tuple(point)


def face_triangles(lo, axis, side, adjacent_fine, marked_edges):
    def point(u, v):
        return face_vertices(lo, axis, side, u, v)

    if adjacent_fine:
        for u, v in product(range(2), repeat=2):
            # Four unit quads, with each diagonal going from low to high.
            yield point(u, v), point(u + 1, v), point(u + 1, v + 1)
            yield point(u, v), point(u + 1, v + 1), point(u, v + 1)
    else:
        yield from split_tri_edges((point(0, 0), point(2, 0), point(2, 2)), marked_edges)
        yield from split_tri_edges((point(0, 0), point(2, 2), point(0, 2)), marked_edges)


def build(refined, *, propagate_edges=True):
    marked_edges = {e for cell in refined for e in cube_edges(corners(origin(cell), 2))}
    tetrahedra = []
    largest_transition = 0
    for cell in COARSE_CUBES:
        lo = origin(cell)
        verts = corners(lo, 2)
        if cell in refined:
            for fine_lo in corners(lo, 1):
                fine_verts = corners(fine_lo, 1)
                tetrahedra.extend(tuple(fine_verts[i] for i in tet) for tet in FREUDENTHAL)
        elif not marked_edges.intersection(cube_edges(verts)):
            tetrahedra.extend(tuple(verts[i] for i in tet) for tet in FREUDENTHAL)
        else:
            center = add(lo, (1, 1, 1))
            before = len(tetrahedra)
            for axis, side in product(range(3), range(2)):
                neighbor = list(cell)
                neighbor[axis] += 2 * side - 1
                face = face_triangles(lo, axis, side, tuple(neighbor) in refined,
                                      marked_edges if propagate_edges else set())
                tetrahedra.extend((center, *triangle) for triangle in face)
            largest_transition = max(largest_transition, len(tetrahedra) - before)
    return tetrahedra, largest_transition


def check_domain(tets):
    faces = Counter()
    adjacency_errors = 0
    oriented_volume = 0
    for a, b, c, d in tets:
        volume6 = abs(dot(sub(a, d), cross(sub(b, d), sub(c, d))))
        check(volume6 > 0, "degenerate tetrahedron")
        oriented_volume += volume6
        tet = (a, b, c, d)
        for ids in BOUNDARY_FACES:
            faces[tuple(sorted(tet[i] for i in ids))] += 1
    check(oriented_volume == 6 * OUTER ** 3, "wrong tetrahedral volume")
    for face, count in faces.items():
        on_outer = any(all(x[axis] == boundary for x in face)
                       for axis, boundary in product(range(3), (0, OUTER)))
        adjacency_errors += count != (1 if on_outer else 2)
    return len(faces), adjacency_errors


def iso_triangles(inside, outside):
    if len(inside) == 1:
        return (tuple((inside[0], o) for o in outside),)
    if len(outside) == 1:
        return (tuple((i, outside[0]) for i in inside),)
    a, b = inside
    c, d = outside
    return (((a, c), (a, d), (b, d)), ((a, c), (b, d), (b, c)))


def root(a, va, b, vb):
    # a is strictly inside and b is outside or on the isosurface.
    # The numerator and positive denominator represent the precise vertex.
    if not vb:
        return (b, b), b, 1
    return edge(a, b), tuple(x * vb - y * va for x, y in zip(a, b)), vb - va


def rational_sub(a, b):
    # Only the numerator is needed: both denominators are positive.
    return tuple(x * b[2] - y * a[2] for x, y in zip(a[1], b[1]))


def check_surface(tets, field):
    densities = {p: field(p) for tet in tets for p in tet}
    check(all(value > 0 for p, value in densities.items() if 0 in p or OUTER in p),
          "fixture surface is not bounded away from the outer domain")
    edges = defaultdict(lambda: [0, 0])
    triangles = Counter()
    degenerate = 0
    for tet in tets:
        values = tuple(densities[p] for p in tet)
        inside = tuple(i for i, f in enumerate(values) if f < 0)
        outside = tuple(i for i, f in enumerate(values) if f >= 0)
        if not inside or not outside:
            continue
        side = sub(tet[outside[0]], tet[inside[0]])
        for crossings in iso_triangles(inside, outside):
            a, b, c = (root(tet[i], values[i], tet[j], values[j]) for i, j in crossings)
            orient = dot(cross(rational_sub(b, a), rational_sub(c, a)), side)
            if orient == 0 or len({a[0], b[0], c[0]}) != 3:
                degenerate += 1
                continue
            ids = (a[0], b[0], c[0]) if orient > 0 else (a[0], c[0], b[0])
            triangles[tuple(sorted(ids))] += 1
            for i, j in DIRECTED_TRIANGLE_EDGES:
                first, second = ids[i], ids[j]
                count = edges[edge(first, second)]
                count[0] += 1
                count[1] += 1 if first < second else -1
    check(triangles, "fixture generated an empty surface")
    return (len(edges), sum(n != 2 or orientation != 0 for n, orientation in edges.values()),
            sum(n > 1 for n in triangles.values()), sum(v == 0 for v in densities.values()), degenerate)


def sphere(p):
    return 4 * (sum((10 * x - c) ** 2 for x, c in zip(p, (29, 31, 30))) - 533) + 1


def shell(p):
    s = sphere(p)
    return max(s, -s - 1372)


def lobes(p):
    a = sum((10 * x - c) ** 2 for x, c in zip(p, (23, 27, 30))) - 251
    b = sum((10 * x - c) ** 2 for x, c in zip(p, (40, 36, 34))) - 241
    return 8 * min(a, b) + 3


def square_radius(p):
    return sum((x - 3) ** 2 for x in p)


def box(p):
    return max(abs(x - 3) for x in p) - 2


FIELDS = (
    ("sphere", sphere), ("shell", shell), ("two lobes", lobes),
    ("exact sphere r2=3", lambda p: sum((x - c) ** 2 for x, c in zip(p, (2, 3, 3))) - 3),
    ("exact sphere r2=4", lambda p: square_radius(p) - 4),
    ("exact sphere r2=5", lambda p: square_radius(p) - 5),
    ("exact box", box), ("exact octahedron", lambda p: sum(abs(10 * x - 27) for x in p) - 23),
    ("exact tilted clipped box", lambda p: max(box(p), p[0] + p[1] - 7)),
    ("exact shell", lambda p: max(square_radius(p) - 5, 1 - square_radius(p))),
)


def main():
    configs = [{cell for i, cell in enumerate(CENTER_NEIGHBORS) if mask & (1 << i)}
               for mask in range(64)]
    configs += [{p for p in COARSE_CUBES if p[0] == 1},
                {p for p in COARSE_CUBES if sum(p) > 3},
                {p for p in COARSE_CUBES if sum(p) % 2},
                {p for p in COARSE_CUBES if all(p)},
                {(0, 0, 0), (2, 2, 2)}]
    num_faces = num_edges = num_zeros = dropped = maximum = 0
    zero_fields = set()
    for index, config in enumerate(configs):
        check(config <= COARSE_SET, "refinement outside fixture")
        tets, largest = build(config)
        maximum = max(maximum, largest)
        faces, errors = check_domain(tets)
        check(not errors, f"config {index}: {errors} unmatched tetrahedral faces")
        num_faces += faces
        for name, field in FIELDS:
            edges, errors, duplicates, zeros, degenerate = check_surface(tets, field)
            check(not (errors or duplicates),
                  f"config {index}, {name}: {errors} invalid edges, {duplicates} duplicate triangles")
            if zeros:
                check(name.startswith("exact"), f"{name} unexpectedly exercised the iso tie policy")
                zero_fields.add(name)
            num_edges += edges
            num_zeros += zeros
            dropped += degenerate
    check(zero_fields == {name for name, _ in FIELDS if name.startswith("exact")},
          "an exact-zero fixture never hit a lattice point")
    check(maximum == 48, f"unexpected maximal transition cost: {maximum}")
    plane = {(0, j, k) for j, k in product(range(GRID), repeat=2)}
    check(build(plane)[1] == 22, "the planar single-interface transition should use 22 tetrahedra")

    wrong, _ = build(configs[2], propagate_edges=False)
    _, bad_faces = check_domain(wrong)
    _, bad_edges, _, _, _ = check_surface(wrong, sphere)
    check(bad_faces > 0 and bad_edges > 0, "negative control no longer detects cracks")
    print(f"2:1 topology: {len(configs)} configurations, {num_faces} tetrahedral face keys")
    print(f"Isosurfaces: {len(configs) * len(FIELDS)} cases, {num_edges} paired edges, "
          f"{num_zeros} exact-zero samples, {dropped} zero-area triangles skipped")
    print(f"Negative control: {bad_faces} unmatched tetrahedral faces, {bad_edges} invalid surface edges")
    print("Tetrahedra per coarse cube: 6 regular, 22 planar transition, 48 maximum")


if __name__ == "__main__":
    main()
