"""CPU-only regression for GpuObjectCulling's contiguous upload (C++20, no D3D device)."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_object_culling_staging():
    culling = (ROOT / "source/rendering/gpuobjectculling.h").read_text(encoding="utf-8-sig")
    ecs = (ROOT / "source/ecs/ecs.h").read_text(encoding="utf-8-sig")
    registry = (ROOT / "source/ecs/ecs.cpp").read_text(encoding="utf-8-sig")
    components = (ROOT / "source/ecs/componentmanager.h").read_text(encoding="utf-8-sig")
    world = (ROOT / "source/core/world.h").read_text(encoding="utf-8-sig")

    def section(start, stop, source=culling):
        begin = source.index(start)
        return source[begin:source.index(stop, begin)]

    code = (ROOT / "tools/object_culling_staging_fixture.cpp.in").read_text(encoding="utf-8")
    for marker, body in {
        "@ECS@": ecs[ecs.index("static constexpr uint32_t g_kMAX_ENTITIES"):],
        "@STORAGE@": section("template <typename T> struct ComponentStorage", "inline const ComponentType ", components),
        "@ACCESS@": (
            section("    template <typename T> static T& GetComponentUnchecked", "    template <typename Primary", components)
            + section("    template <typename T> static bool HasComponent", "    static bool HasComponent", components)
        ),
        "@VIEWS@": section("    template <typename... T> static EntityView GetView()", "    static void Update()", world),
        "@REGISTRY@": (
            section("vector<EntityData> Registry::m_Entities;", "\nnamespace\n{", registry)
            + registry[registry.index("void Registry::DestroyAfterLookAtInvalidation("):]
        ),
        "@RECORD@": section("    struct ObjectRecord", "    struct ViewConstants"),
        "@STAGING@": section("        vector<ObjectRecord> StagingRecords;", "        vector<uint8_t> CpuVisible;"),
        "@RESET@": section("        s.StagingRecords.clear();", "        s.CpuVisible.clear();"),
        "@BUILD@": section("    static void BeginFrameIfNeeded()", "    static int AcquireView("),
    }.items():
        code = code.replace(marker, body)

    with tempfile.TemporaryDirectory(prefix="object_staging_") as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(code, encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=work, check=True)
        subprocess.run([work / "test.exe"], cwd=work, check=True)


if __name__ == "__main__":
    test_object_culling_staging()
