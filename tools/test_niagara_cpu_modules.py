"""Check that Niagara's per-step CPU filter never hides work from either particle pass."""
from pathlib import Path
import re


def check_module_filter(source):
    step = source.split("void Runtime::Step()", 1)[1]
    preparation = step.split("prepared.Modules.reserve(", 1)[1].split("prepared.Modules.emplace_back(", 1)[0]
    # Stop before scene-depth and deferred events: they intentionally read the original module list.
    passes = step.split("particle.Age += StepSeconds;", 1)[1].split("if (!depthCollisions.empty()", 1)[0]
    skipped = set(re.findall(r"\bcase\s+ModuleKind::(\w+)\s*:", preparation))
    updated = set(re.findall(r"\bModuleKind::(\w+)", passes))
    assert re.search(r"\bdefault\s*:\s*break\s*;", preparation), "New module kinds must pass through by default"
    assert "SpawnRate" in skipped and {"Gravity", "SurfaceSlide", "GroundCollision"} <= updated
    assert skipped.isdisjoint(updated), f"Filtered active CPU module(s): {sorted(skipped & updated)}"


def test_niagara_cpu_modules():
    path = Path(__file__).resolve().parents[1] / "source/effects/niagara.cpp"
    check_module_filter(path.read_text(encoding="utf-8-sig"))


if __name__ == "__main__":
    test_niagara_cpu_modules()
