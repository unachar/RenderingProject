#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using Microsoft::WRL::ComPtr;

static void Check(HRESULT hr)
{
    if (FAILED(hr))
    {
        std::fprintf(stderr, "D3D11 WARP fixture failed: 0x%08X\n", static_cast<unsigned>(hr));
        std::exit(2);
    }
}

struct Moments
{
    double Sum = 0.0;
    double SquareSum = 0.0;

    void Add(float value)
    {
        Sum += value;
        SquareSum += double(value) * value;
    }

    double Deviation(unsigned count) const
    {
        return std::sqrt(std::fmax(0.0, (SquareSum - Sum * Sum / count) / count));
    }
};

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2)
        return 2;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                            &device, nullptr, &context));
    ComPtr<ID3DBlob> blob, errors;
    auto hr = D3DCompileFromFile(argv[1], nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_5_0",
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
    if (errors)
        std::fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
    Check(hr);
    ComPtr<ID3D11ComputeShader> shader;
    Check(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader));
    context->CSSetShader(shader.Get(), nullptr, 0);

    constexpr UINT phases = 96, temporalModes = 4, integralSamples = 8192, stride = 16;
    const UINT bytes = (phases * temporalModes + integralSamples) * stride;
    const D3D11_BUFFER_DESC desc{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                                 D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, stride};
    const D3D11_BUFFER_DESC cpu{bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
    ComPtr<ID3D11Buffer> buffer, readback;
    ComPtr<ID3D11UnorderedAccessView> uav;
    Check(device->CreateBuffer(&desc, nullptr, &buffer));
    Check(device->CreateBuffer(&cpu, nullptr, &readback));
    Check(device->CreateUnorderedAccessView(buffer.Get(), nullptr, &uav));
    context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
    context->Dispatch(phases / 32, temporalModes + 1, 1);
    context->CopyResource(readback.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));

    struct Row { float After, Before, Unused[2]; };
    const auto* const data = static_cast<const Row*>(mapped.pData);
    unsigned failed = 0;
    for (UINT mode = 0; mode < temporalModes; ++mode)
    {
        Moments before, after;
        for (UINT phase = 0; phase < phases; ++phase)
        {
            const Row& row = data[mode * phases + phase];
            if (!(std::isfinite(row.After) && row.After > 0))
                ++failed;
            before.Add(row.Before);
            after.Add(row.After);
        }
        if (mode < 2)
        {
            const double initial = before.Deviation(phases), filtered = after.Deviation(phases);
            if (initial < 10000.0 || filtered > initial * .2 || after.Sum / phases < 500.0)
                ++failed;
            std::printf("Grazing highlight %u: temporal sigma %.1f -> %.1f, mean %.1f after.\n",
                        mode, initial, filtered, after.Sum / phases);
        }
        else
        {
            const double relativeError = std::abs(after.Sum / before.Sum - 1);
            // The zero-width helper is algebraically isotropic. Near its sharp
            // peak, float dot(N,H) rounding differs from the tangent form.
            if (relativeError > (mode == 2 ? .03 : .02))
                ++failed;
            std::printf("Control %u: mean relative change %.5f\n", mode, relativeError);
        }
    }
    double integral = 0;
    for (UINT i = 0; i < integralSamples; ++i)
        integral += data[temporalModes * phases + i].After;
    if (std::abs(integral - 1) > .025)
        ++failed;
    context->Unmap(readback.Get(), 0);
    std::printf("Projected hemisphere NDF energy %.6f (ideal 1), %u failures.\n", integral, failed);
    return failed != 0;
}
