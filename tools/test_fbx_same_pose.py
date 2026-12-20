"""Compare actual FBX UpdateBoneMatrices entry against its original two-sample loop.
Uses this repo's Assimp headers and math (no graphics device). In a sparse checkout
pass --assimp-include pointing at a copy of External/include; no network needed by this test.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OLD_PAIR = """
    for (auto& pair : m_Bone)
    {
        Bone* bonePtr = &pair.second;
        aiNodeAnim* nodeAnim1 = FindNodeAnimChannelCached(animation1, pair.first);
        aiNodeAnim* nodeAnim2 = FindNodeAnimChannelCached(animation2, pair.first);
        const auto pose1 = samplePose(nodeAnim1, animation1, frame1, bonePtr->BindLocalMatrix, acl1, m_AclPoseScratch1);
        const auto pose2 = samplePose(nodeAnim2, animation2, frame2, bonePtr->BindLocalMatrix, acl2, decoded2);
        aiVector3D scale1, scale2, pos1, pos2;
        aiQuaternion rotation1, rotation2;
        pose1.Decompose(scale1, rotation1, pos1);
        pose2.Decompose(scale2, rotation2, pos2);
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--assimp-include", type=Path, default=ROOT/"External/include")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--bench", action="store_true")
    args = parser.parse_args()
    src = (ROOT/"source/models/animationpose.cpp").read_text(encoding="utf-8-sig")
    lookup = src[src.index("aiNodeAnim* AnimationModelResource::FindNodeAnimChannelCached"):
                 src.index("float AnimationModelResource::GetAnimationDuration")]
    start = src.index("void AnimationModelResource::UpdateBoneMatrices(const char*")
    entry = src[start:src.index("void AnimationModelResource::SampleVmdRootMotion", start)]
    a = entry.index("    for (auto& pair : m_Bone)")
    b = entry.index("        aiQuaternion rotation;\n        aiQuaternion::Interpolate(rotation, rotation1, rotation2", a)
    legacy = (entry[:a] + OLD_PAIR + entry[b:]).replace("UpdateBoneMatrices(", "Legacy(")
    fields = "aiVector3D scale, position;"
    with tempfile.TemporaryDirectory(prefix="fbx-pose-") as d:
        work = Path(d)
        for timing in ([False, True] if args.bench else [False]):
            text = lookup + entry + legacy
            if not timing:
                text = text.replace(fields, "++sampleCalls; " + fields)
                text = text.replace("    auto& perAnim =", "    ++channelLookups;\n    auto& perAnim =")
            (work/"entry.inc").write_text(text, encoding="utf-8")
            flags = ["-O2", "-DTIMING"] if timing else ["-O2"]
            if args.sanitize:
                flags = ["-O1", "-g", "-fsanitize=undefined,address", "-fno-omit-frame-pointer", *flags[1:]]
            exe = work/"fbx"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", *flags, "-I"+str(work),
                            "-I"+str(args.assimp_include), str(ROOT/"tools/fbx_same_pose_test.cpp"),
                            "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
