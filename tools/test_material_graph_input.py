"""Compare actual MaterialGraph API outputs and C++ allocation traffic with its previous JSON intake.
Needs bundled or installed JsonCpp; CXXFLAGS/LDFLAGS can enable ASan/UBSan.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
from test_planet_surface_material import ROOT, PCH, JSONCPP

ASSETS = ROOT / "source/assets"
# Probe file_size / read races deterministically using the very same stream helper.
RACE = r"""
#include <cassert>
#include <ios>
#include <sstream>
#include <stdexcept>
int main() {
    const std::string graph=R"({"version":1, "nodes": [], "links":[]})";
    for (std::string s : {std::string(), graph, graph+std::string(9000,' ')}) {
        for (size_t hint : {size_t(0),size_t(1),s.size(),s.size()+21}) {
            std::string data;
            std::istringstream in(s);
            assert(ReadGraphDocument(in,hint,data)==GraphReadResult::Ready && data==s);
        }
    }
    const std::string atLimit(MaxGraphDocumentBytes,' ');
    for (bool excess:{false,true}) {
        std::istringstream in(atLimit+(excess ? "x" : ""));
        std::string data;
        assert(ReadGraphDocument(in,MaxGraphDocumentBytes-1,data)==(excess?GraphReadResult::TooLarge:GraphReadResult::Ready));
        if(!excess) assert(data==atLimit);
    }
    struct Bad: std::stringbuf {
        Bad():std::stringbuf("hello"){}
        std::streamsize xsgetn(char*, std::streamsize) override {throw std::runtime_error("short device read");}
    } bad;
    std::istream in(&bad); std::string data;
    assert(ReadGraphDocument(in,5,data)==GraphReadResult::IoFailure);
}
"""
OLD_MEMORY = """
    Json::Value document;
    Json::CharReaderBuilder reader;
    std::istringstream input(contents);
    if (contents.size() > 8 * 1024 * 1024 || !Json::parseFromStream(reader, input, &document, &error))
        return false;
    return FromJson(document, graph, error, 0);
"""
OLD_FILE = """
    std::error_code filesystemError;
    const auto size = std::filesystem::file_size(path, filesystemError);
    if (filesystemError || size > 8 * 1024 * 1024) {
        error = "Cannot read material graph: " + path.generic_string(); return false;
    }
    std::ifstream input(path, std::ios::binary);
    std::ostringstream contents;
    contents << input.rdbuf();
    if (!input) {
        error = "Failed to read material graph: " + path.generic_string(); return false;
    }
    return Deserialize(contents.str(), graph, error);
"""

def replace_method(source, name, body):
    start = source.index("\n{", source.index("bool MaterialGraph::" + name + "("))
    end = source.index("\n}", start)
    return source[:start] + "\n{" + body + source[end:]

def main():
    prod = (ASSETS / "materialgraph.cpp").read_text(encoding="utf-8-sig")
    ref = replace_method(replace_method(prod, "Load", OLD_FILE), "Deserialize", OLD_MEMORY)
    cc = shlex.split(os.environ.get("CXX", "c++"))
    flags = ["-std=c++20", "-O1", "-ffunction-sections", "-fdata-sections", "-include", "vector",
             "-I.", "-I", str(ASSETS), *shlex.split(os.environ.get("CXXFLAGS", ""))]
    link = ["-Wl,--gc-sections", *shlex.split(os.environ.get("LDFLAGS", ""))]
    with tempfile.TemporaryDirectory() as directory:
        cwd = Path(directory)
        def run(args, **kwargs):
            return subprocess.run(args, cwd=cwd, check=True, **kwargs)
        (cwd / "pch.h").write_text(PCH, encoding="utf-8")
        common = [ROOT / "tools/material_graph_input_test.cpp", ASSETS / "materialasset.cpp"]
        if (JSONCPP / "src/lib_json/json_reader.cpp").exists():
            flags.extend(["-I", str(JSONCPP / "include")])
            common.extend(JSONCPP / f"src/lib_json/json_{p}.cpp" for p in ("reader","value","writer"))
        else:
            link += ["-ljsoncpp"]
        objs = []
        for i, f in enumerate(common):
            obj = f"common{i}.o"
            run([*cc,*flags,"-c",str(f),"-o",obj]); objs.append(obj)
        stats = []
        for label, source in (("old",ref),("new",prod)):
            # Replace only the size query in the test translation unit. The file, stream,
            # parser and FromJson remain real; a stale size mimics a concurrent truncate/append.
            marker = "bool MaterialGraph::Load("
            start = source.index(marker)
            mock = """extern std::uintmax_t graphTestSizeHint;
static auto graphTestFileSize(const std::filesystem::path& path,std::error_code& ec) {
    const auto measured=std::filesystem::file_size(path,ec);
    return !ec && graphTestSizeHint!=UINTMAX_MAX ? graphTestSizeHint : measured;
}
"""
            source = source[:start] + mock + source[start:].replace("std::filesystem::file_size(path, filesystemError)",
                                                                     "graphTestFileSize(path, filesystemError)",1)
            (cwd / "materialgraph.cpp").write_text(source, encoding="utf-8")
            run([*cc,*flags,"materialgraph.cpp",*objs,*link,"-o",label+"-graph-test"])
            lines = run(["./"+label+"-graph-test"],capture_output=True,text=True).stdout.splitlines()
            parity = lines[:-2]
            if label == "old": expected = parity
            else: assert parity == expected, "Different results/errors/graph state from original"
            stats.append([[int(x) for x in line.split()[1:]] for line in lines[-2:]])
        if "GraphReadResult ReadGraphDocument(" in prod:
            helpers = prod[prod.index("    constexpr size_t MaxGraphDocumentBytes"):prod.index("    constexpr size_t MaxNodes")]
            (cwd/"changing.cpp").write_text('#include <json/json.h>\n#include <memory>\n#include <istream>\n'+helpers+RACE)
            run([*cc,*flags,"changing.cpp",*link,"-o","changing"]); run(["./changing"])
        print(f"{len(expected)-1} equivalent file/memory cases. JsonCpp {expected[0]}")
        for i, mode in enumerate(("file","memory")):
            old, new = stats[0][i], stats[1][i]
            print(mode, "old / new (C++ requested bytes, peak live requested bytes, >=256 KiB requests)",old,new)
            assert new[0] < old[0] and new[1] < old[1] and new[2] < old[2], mode+" intake still stages full graph copies"
if __name__ == "__main__": main()
