// Standalone, from the repository root in an x64 VS shell with DXC_ROOT set to the project's DXC build\native directory:
// cl /nologo /utf-8 /std:c17 /c External\zstd\zstd.c
// cl /nologo /utf-8 /std:c++20 /EHsc /I"%DXC_ROOT%\include" tools\megalights_dxc_test.cpp zstd.obj /link /LIBPATH:"%DXC_ROOT%\lib\x64" d3dcompiler.lib
// Run with %DXC_ROOT%\bin\x64 on PATH. No GPU, editor, cache, or warmup manifest is required.
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>
using namespace std;
#include "../source/dxccompiler.h"

// Capture the final request, but always send it through the real compiler.
static wstring submittedTarget;
namespace DxcShaderWarmup
{
    uint64_t RequestKey(const vector<wstring>&) { return 0; }
    void RecordRequest(uint64_t, const vector<wstring>& arguments)
    {
        submittedTarget = DxcArgumentValue(arguments, L"-T");
    }
    bool TryTakeResult(uint64_t, ID3DBlob**, ID3DBlob**, HRESULT&) { return false; }
    void BeginCompile() {}
    void EndCompile() {}
}
bool IsStartupTimingEnabled() { return false; }
void WriteGraphicsLog(const char*, ...) {}

int main()
{
    SetEnvironmentVariableW(L"DX12_DISABLE_SHADER_CACHE", L"1");
    constexpr auto grid = L"shader/hlsl/MegaLightsGridCS.hlsl";
    constexpr auto samples = L"shader/hlsl/MegaLightsSampleCS.hlsl";
    constexpr auto rtxdi = L"shader/hlsl/RtxdiSampleCS.hlsl";
    const D3D_SHADER_MACRO wave[] = {{"USE_SM610", "1"}, {nullptr, nullptr}};
    const D3D_SHADER_MACRO largeGsm[] = {{"USE_SM610_LARGE_GSM", "1"}, {nullptr, nullptr}};
    const D3D_SHADER_MACRO cb[] = {{"MEGALIGHTS_CB_REGISTER", "b0"}, {nullptr, nullptr}};
    int checks = 0;
    int failures = 0;
    for (const bool bindless : {false, true})
    {
        g_BindlessShaderSettings = {bindless, 153600u};
        const auto check = [&](const wchar_t* file, const char* entry, const char* requested,
                               const wchar_t* expected, const D3D_SHADER_MACRO* defines = nullptr) {
            ComPtr<ID3DBlob> code, errors;
            ++checks;
            submittedTarget.clear();
            const HRESULT status = DxcCompileFromFileCompat(file, defines, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                entry, requested, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
            if (FAILED(status) || !code || !code->GetBufferSize() || submittedTarget != expected)
            {
                ++failures;
                fprintf(stderr, "FAIL %s bindless=%d %s -> %ls (expected %ls): %s\n", entry, bindless,
                        requested, submittedTarget.c_str(), expected,
                        errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            }
        };
        const auto baseline = bindless ? L"cs_6_6" : L"cs_6_5";
        check(grid, "CoarseCull", "cs_6_5", baseline);
        check(grid, "FineCull", "cs_6_5", baseline);
        check(samples, "BuildHash", "cs_6_5", baseline);
        check(grid, "CoarseCull", "cs_6_10", L"cs_6_10", wave);
        check(grid, "FineCull", "cs_6_10", L"cs_6_10", largeGsm);
        check(grid, "ClearCounters", "cs_5_0", bindless ? L"cs_6_6" : L"cs_6_0");
        check(grid, "ClearCounters", "cs_6_6", L"cs_6_6");
        check(grid, "ClearCounters", "cs_6_9", L"cs_6_9");
        check(L"shader/hlsl/MegaLightsCommon.hlsli", "", "lib_6_5", L"lib_6_5", cb);
        check(L"shader/hlsl/MegaLightsCommon.hlsli", "", "lib_6_10", L"lib_6_10", cb);
        check(rtxdi, "RtxdiInitialTemporal", "cs_6_5", baseline);
        check(rtxdi, "RtxdiSpatial", "cs_6_5", baseline);
    }
    printf("MegaLights DXC: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
