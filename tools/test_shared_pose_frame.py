"""Compile and replay the actual AnimationSystem::Update and Animator clocks without a D3D device."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_shared_pose_frame():
    system = (ROOT / "source/systems/animationsystem.cpp").read_text(encoding="utf-8-sig")
    animator = (ROOT / "source/models/animator.cpp").read_text(encoding="utf-8-sig")

    def body(begin, end):
        a = animator.index(begin)
        return animator[a:animator.index(end, a)]

    clocks = body("void Animator::Play(AnimationModelComponent& animation, const string& animationName,",
                  "void Animator::Play(AnimationModelComponent& animation, const vector<string>&") + body(
                      "void Animator::Update(AnimationModelComponent& animation, float",
                      "void Animator::Update(AnimationModelComponent& animation, const string&")
    with tempfile.TemporaryDirectory(prefix="shared_pose_") as folder:
        work = Path(folder)
        (work / "update_body.inc").write_text(system[system.index("void AnimationSystem::Update()"):], encoding="utf-8")
        (work / "clock_body.inc").write_text(clocks, encoding="utf-8")
        test = ROOT / "tools/shared_pose_frame_test.cpp"
        include = ROOT / "source/systems"
        if os.name == "nt":
            cmd = ["cl", "/nologo", "/EHsc", "/std:c++20", "/utf-8", "/O2", "/I.", f"/I{include}", str(test), "/Fetest.exe"]
        else:
            cmd = [os.getenv("CXX", "c++"), "-std=c++20", "-O2", "-I.", "-I", str(include), str(test), "-o", "test.exe"]
        subprocess.run(cmd, cwd=work, check=True)
        subprocess.run([work / "test.exe"], cwd=work, check=True)


if __name__ == "__main__":
    test_shared_pose_frame()
