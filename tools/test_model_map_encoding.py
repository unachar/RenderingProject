"""Standalone A/B test of the model importer metadata writer, including its old wire-format oracle."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--baseline", action="store_true", help="run parity without the efficiency gate")
parser.add_argument("--sanitize", action="store_true")
args = parser.parse_args()
with tempfile.TemporaryDirectory() as folder:
    tmp = Path(folder)
    # Only CacheFile's Windows-specific disk envelope is stubbed. The actual map header,
    # including its Write/Fingerprint/Read entry points, is compiled without edits.
    (tmp / "models").mkdir()
    (tmp / "models/modelresourcemap.h").write_bytes((root / "source/models/modelresourcemap.h").read_bytes())
    (tmp / "cachepaths.h").write_bytes((root / "source/cachepaths.h").read_bytes())
    (tmp / "cachefile.h").write_text("""
#pragma once
#include <filesystem>
#include <span>
#include <vector>
namespace CacheFile {
bool Load(const std::filesystem::path&, std::vector<char>&, size_t);
bool Store(const std::filesystem::path&, std::span<const char>);
}
""")
    binary = tmp / "test"
    flags = (["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie", "-O1"]
             if args.sanitize else ["-O2"])
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", *flags, "-I", str(tmp),
                    str(root / "tools/model_map_encoding_fixture.cpp"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)] + (["--baseline"] if args.baseline else []), check=True)
