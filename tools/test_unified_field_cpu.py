"""Build and run portable Unified Field checks (no DX12 or GPU required)."""
from argparse import ArgumentParser
from concurrent.futures import ThreadPoolExecutor
from os import environ
from pathlib import Path
from shlex import split
import subprocess
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
CXX_CASES = (
    "field_core", "gaussian4d", "gaussian4d_pack", "gaussian4d_optics", "field_surface", "field_presets", "physical_fields", "field_shapes",
    "field_trace", "field_lighting", "field_grid", "field_brick_bounds", "field_mesh_budget", "field_mesh_dispatch", "field_mesh_readback", "field_mesh_readback_indexed", "field_mesh_gpu_classify", "field_mesh_gpu_emit", "field_mesh_gpu_compact", "field_mesh_gpu_storage", "field_mesh_gpu_async", "field_mesh_gpu_tail_storage", "field_mesh_bake_service", "field_mesh_editor_bake", "field_preview_draw_d3d12", "field_preview_resources_d3d12", "field_preview_depth", "field_studio_bake", "field_volume_optics", "field_volume_ray", "field_volume_intervals", "field_volume_presets", "field_volume_preview", "field_volume_asset", "field_optical_texture", "field_optical_sparse", "field_optical_upload_d3d12", "field_optical_preview_job", "field_volume_shadow", "field_recipe", "field_natural_presets", "field_graph", "field_graph_authoring", "field_graph_asset", "field_graph_placement",
    "planet_field", "planet_field_splat", "planet_field_splat_draw", "planet_splat_window", "planet_stone_field", "planet_field_chunks", "planet_relief", "planet_patch", "planet_patch_preview",
    "planet_patch_stream", "planet_patch_publish", "planet_patch_live", "planet_patch_cohort", "planet_transition",
    "planet_adaptive_surface", "planet_adaptive_demo", "planet_adaptive_cut", "planet_adaptive_open", "planet_adaptive_earth_window", "planet_adaptive_focus",
    "planet_moving_focus", "planet_focus_follow", "planet_multiface_cut", "planet_multiface_earth", "planet_angular_overlay", "planet_angular_lift", "planet_closed_earth_publish",
    "planet_erosion", "planet_patch_erosion", "planet_hydraulic", "planet_water_patch", "planet_water_optics", "planet_water_compose", "planet_far_proxy", "planet_closed_earth", "planet_nested_earth", "planet_nested_earth_lod", "planet_closed_horizon", "planet_cube_focus", "planet_relative_mesh", "planet_frame", "planet_preview_geometry", "planet_horizon", "planet_lod", "planet_material", "planet_atmosphere_frame",
)
PY_CASES = ("planet_history_id_reuse", "planet_preview_modes", "planet_transition_topology", "field_preview_scene_hook", "field_volume_editor_service", "field_mesh_editor_hooks", "field_studio_nested_focus_ui", "field_graph_placement_hooks")
STUB_PREFIX = "tools/field_mesh_bridge_cpu_test"
BRIDGE_CASE = "field_mesh_bridge"
STUBBED = {"planet_patch_live", "planet_adaptive_demo", "planet_adaptive_focus", "planet_patch_cohort", "planet_adaptive_earth_window", "planet_far_proxy", "field_studio_bake", BRIDGE_CASE}
CASES = CXX_CASES + (BRIDGE_CASE,) + PY_CASES


def run_command(args):
    return subprocess.run(args, cwd=ROOT, check=False, capture_output=True,
                          text=True, errors="replace", timeout=180)


def validate(name, compiler, tmp):
    try:
        if name in PY_CASES:
            result = run_command([sys.executable, f"tools/test_{name}.py"])
        else:
            source = f"{STUB_PREFIX}/test.cpp" if name == BRIDGE_CASE else f"tools/test_{name}.cpp"
            include = [f"-I{STUB_PREFIX}/stubs"] if name in STUBBED else []
            if name in {"field_mesh_gpu_classify", "field_mesh_gpu_emit", "field_mesh_gpu_compact", "field_mesh_gpu_storage", "field_mesh_gpu_tail_storage", "field_mesh_bake_service", "field_mesh_editor_bake"}:
                include.append("-Itools/test_support/field_mesh_d3d12")
            elif name == "field_optical_upload_d3d12":
                include.append("-Itools/test_support/field_optical_d3d12")
            elif name in {"field_preview_draw_d3d12", "field_preview_resources_d3d12"}:
                include.append("-Itools/test_support/field_preview_d3d12")
            binary = str(Path(tmp) / name)
            result = run_command([*compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                                  "-pedantic", "-pthread", *include, "-Isource", source, "-o", binary])
            if not result.returncode:
                result = run_command([binary])
        return result.returncode == 0, (result.stdout + result.stderr).strip()
    except (OSError, subprocess.TimeoutExpired) as error:
        return False, str(error)


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="print available case names")
    parser.add_argument("--jobs", type=int, default=2, choices=range(1, 9))
    parser.add_argument("cases", nargs="*", metavar="CASE", help="case names; default is all cases")
    args = parser.parse_args()
    if args.list:
        print(*CASES, sep="\n")
        return 0

    names = tuple(dict.fromkeys(args.cases)) or CASES
    unknown = [name for name in names if name not in CASES]
    if unknown:
        parser.error(f"unknown case(s): {', '.join(unknown)}")
    compiler = split(environ.get("CXX", "c++"))
    if not compiler:
        parser.error("CXX must name a GCC- or Clang-compatible compiler")

    failures = 0
    with TemporaryDirectory(prefix="unified-field-cpu-") as tmp:
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            outcomes = pool.map(lambda name: validate(name, compiler, tmp), names)
            for name, (ok, output) in zip(names, outcomes):
                print(f"{'PASS' if ok else 'FAIL'} {name}", flush=True)
                if output:
                    print(output, flush=True)
                failures += not ok
    print(f"Unified Field CPU suite: {len(names) - failures}/{len(names)} cases passed. No GPU tested.")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
