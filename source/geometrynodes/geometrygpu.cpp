#include "geometrygpu.h"
#include <mutex>

namespace GeoNodes
{
    namespace
    {
        constexpr uint32_t kMaxGroups = 65535; // 1 軸あたりの上限（D3D12 と Vulkan の最低保証）
        uint32_t Groups(uint32_t count, uint32_t size) { return (count + size - 1) / size; }

        std::mutex g_AcceleratorLock;
        std::shared_ptr<GpuDevice> g_Accelerator;

        // 1 次元の Dispatch を、上限を超えないよう区切って流す。先頭の要素番号は constants[firstSlot] に入れる
        bool DispatchLinear(GpuDevice& device, GpuKernel kernel, const std::vector<GpuBufferPtr>& srvs, const std::vector<GpuBufferPtr>& uavs,
                            uint32_t* constants, uint32_t constantCount, uint32_t firstSlot, uint32_t count, uint32_t groupSize)
        {
            for (uint32_t first = 0; first < count; first += kMaxGroups * groupSize)
            {
                constants[firstSlot] = first;
                if (!device.Dispatch(kernel, srvs, uavs, constants, constantCount * 4, (std::min)(Groups(count - first, groupSize), kMaxGroups), 1, 1))
                    return false;
            }
            return true;
        }
        uint32_t Bits(float v)
        {
            uint32_t u;
            std::memcpy(&u, &v, 4);
            return u;
        }
    }

    const GpuKernelInfo& KernelInfo(GpuKernel kernel)
    {
        static const GpuKernelInfo kernels[] = {{"GeometryNodesFieldCS", 6, 1},       {"GeometryNodesSurfaceSampleCS", 4, 1}, {"GeometryNodesSurfaceCountCS", 1, 1},
                                                {"GeometryNodesSurfaceEmitCS", 2, 1}, {"GeometryNodesScanCS", 2, 1},          {"GeometryNodesScatterCS", 6, 2},
                                                {"GeometryNodesCompactCS", 3, 1},     {"GeometryNodesCullCS", 1, 2}};
        static_assert(std::size(kernels) == static_cast<size_t>(GpuKernel::Count));
        return kernels[static_cast<size_t>(kernel)];
    }

    bool UploadProgram(GpuDevice& device, const Program& program, GpuProgram& out)
    {
        if (!program.FitsGpu() || program.Code.empty())
            return false;
        std::vector<Instruction> code = program.Code;
        std::vector<float> grids;
        std::vector<uint32_t> first;
        for (const auto& g : program.Grids)
        {
            first.push_back(static_cast<uint32_t>(grids.size()));
            grids.insert(grids.end(), g->Values.Get().begin(), g->Values.Get().end());
        }
        for (auto& in : code)
            if (in.Op == GEO_OP_SD_GRID)
                std::memcpy(&in.P[8], &first[in.Table], 4);
        std::vector<Float4> ramps;
        for (const auto& r : program.Ramps)
            ramps.insert(ramps.end(), r->begin(), r->end());
        if (ramps.empty())
            ramps.emplace_back();
        if (grids.empty())
            grids.push_back(0);
        out.Code = device.CreateBuffer(code.size() * sizeof(Instruction), sizeof(Instruction), code.data());
        out.Ramps = device.CreateBuffer(ramps.size() * 16, 16, ramps.data());
        out.Grids = device.CreateBuffer(grids.size() * 4, 4, grids.data());
        out.Instructions = static_cast<uint32_t>(code.size()), out.Outputs = program.Outputs;
        return out.Code && out.Ramps && out.Grids;
    }

    GpuBufferPtr GpuScan(GpuDevice& device, const GpuBufferPtr& values, uint32_t count, uint32_t& total)
    {
        total = 0;
        if (!values || !count)
            return nullptr;
        // 段ごとに 1/256 になる。上の段の累積和が下の段の塊の先頭になる
        std::vector<GpuBufferPtr> levels{values};
        std::vector<uint32_t> counts{count};
        const GpuBufferPtr none = device.CreateBuffer(4, 4);
        while (counts.back() > 256 || levels.size() < 2)
        {
            const uint32_t blocks = Groups(counts.back(), 256);
            const GpuBufferPtr totals = device.CreateBuffer(size_t(blocks) * 4, 4);
            uint32_t constants[4] = {counts.back(), 0, 0, 0};
            if (!totals || !none || !DispatchLinear(device, GpuKernel::Scan, {levels.back(), none}, {totals}, constants, 4, 3, blocks, 64))
                return nullptr;
            levels.push_back(totals), counts.push_back(blocks);
            if (blocks == 1)
                break;
        }
        GpuBufferPtr bases;
        for (size_t i = levels.size(); i-- > 0;)
        {
            const GpuBufferPtr out = device.CreateBuffer(size_t(counts[i]) * 4, 4);
            uint32_t constants[4] = {counts[i], 1, bases ? 1u : 0u, 0};
            if (!out || !DispatchLinear(device, GpuKernel::Scan, {levels[i], bases ? bases : none}, {out}, constants, 4, 3, Groups(counts[i], 256), 64))
                return nullptr;
            bases = out;
        }
        uint32_t last[2]{};
        if (!device.Read(bases, size_t(count - 1) * 4, 4, &last[0]) || !device.Read(values, size_t(count - 1) * 4, 4, &last[1]))
            return nullptr;
        total = last[0] + last[1];
        return bases;
    }

    bool GpuExtractSurface(GpuDevice& device, const Program& distance, const Bounds& box, float voxelSize, const Float4& color, GpuSurface& out, std::string& error)
    {
        out = {};
        if (!box.Valid() || !(voxelSize > 0))
            return error = "範囲か Voxel Size が正しくありません", false;
        GpuProgram program;
        if (!UploadProgram(device, distance, program))
            return error = "この形は GPU で評価できません（式が長すぎます）", false;
        // 標本と個数の 2 本で 8 バイト / 格子点。予算の 1/4 に収まるまで粗くする
        const Float3 size = box.Size();
        const size_t maxCells = std::clamp<size_t>(device.MemoryBudget() / 4 / 12, 32u * 32u * 32u, 256u * 256u * 256u);
        uint32_t n[3];
        for (int guard = 0; guard < 64; ++guard)
        {
            double cells = 1;
            for (int a = 0; a < 3; ++a)
            {
                const double d = std::ceil(double(size[a]) / voxelSize - 1e-4) + 3;
                n[a] = static_cast<uint32_t>((std::min)(d, 4096.0)), cells *= d;
            }
            if (cells <= double(maxCells))
                break;
            voxelSize *= (std::max)(1.01f, static_cast<float>(std::cbrt(cells / double(maxCells))));
        }
        const Float3 origin = box.Center() - Float3(float(n[0] - 1), float(n[1] - 1), float(n[2] - 1)) * (voxelSize * 0.5f);
        const size_t samples = size_t(n[0]) * n[1] * n[2];
        const uint32_t cells = (n[0] - 1) * (n[1] - 1) * (n[2] - 1);
        const GpuBufferPtr values = device.CreateBuffer(samples * 4, 4), counts = device.CreateBuffer(size_t(cells) * 4, 4), none = device.CreateBuffer(16, 16);
        if (!values || !counts || !none)
            return error = "GPU メモリを確保できません", false;
        {
            const uint32_t constants[12] = {Bits(origin.x), Bits(origin.y), Bits(origin.z), Bits(voxelSize), n[0], n[1], n[2], 0, program.Instructions, program.Outputs[0], 0, 0};
            if (!device.Dispatch(GpuKernel::SurfaceSample, program.Srvs(none), {values}, constants, sizeof(constants), Groups(n[0], 4), Groups(n[1], 4), Groups(n[2], 4)))
                return error = "GPU の処理に失敗しました", false;
        }
        const uint32_t constants[12] = {Bits(origin.x), Bits(origin.y), Bits(origin.z), Bits(voxelSize), n[0], n[1], n[2], 0, Bits(color.x), Bits(color.y), Bits(color.z), Bits(color.w)};
        const uint32_t gx = Groups(n[0] - 1, 4), gy = Groups(n[1] - 1, 4), gz = Groups(n[2] - 1, 4);
        if (!device.Dispatch(GpuKernel::SurfaceCount, {values}, {counts}, constants, sizeof(constants), gx, gy, gz))
            return error = "GPU の処理に失敗しました", false;
        uint32_t quads = 0;
        const GpuBufferPtr offsets = GpuScan(device, counts, cells, quads);
        if (!offsets)
            return error = "GPU の累積和に失敗しました", false;
        out.VoxelSize = voxelSize;
        if (!quads)
            return true;
        const size_t bytes = size_t(quads) * 6 * 48;
        if (bytes > device.MemoryBudget() / 2 || bytes > 0xffffffffull)
            return error = "表面の三角形が多すぎます。Voxel Size を大きくしてください", false;
        out.Vertices = device.CreateBuffer(bytes, 4);
        if (!out.Vertices || !device.Dispatch(GpuKernel::SurfaceEmit, {values, offsets}, {out.Vertices}, constants, sizeof(constants), gx, gy, gz))
            return error = "GPU の処理に失敗しました", false;
        out.VertexCount = quads * 6;
        return true;
    }

    bool GpuScatter(GpuDevice& device, const Mesh& source, const FieldPtr& density, const ScatterSettings& settings, GpuInstances& out, std::string& error)
    {
        out = {};
        ProgramBuilder builder;
        FieldCompiler compiler(builder, ProgramBuilder::kNone);
        const Program program = builder.Finish({compiler.Compile(Fields::Convert(density, SocketType::Float))});
        GpuProgram gpu;
        if (!compiler.External.empty() || !UploadProgram(device, program, gpu))
            return error = "この密度は GPU で評価できません", false;
        const Mesh mesh = Triangulated(source);
        const uint32_t triangles = static_cast<uint32_t>(mesh.FaceCount());
        if (!triangles)
            return true;
        const auto normals = FieldContext::On(mesh, Domain::Corner).Normals();
        std::vector<float> data(size_t(triangles) * 18);
        for (size_t t = 0; t < triangles; ++t)
            for (int k = 0; k < 3; ++k)
            {
                const Float3 p = mesh.Positions[mesh.CornerVerts[t * 3 + k]], n = normals[t * 3 + k];
                std::memcpy(&data[t * 18 + k * 3], &p, 12), std::memcpy(&data[t * 18 + 9 + k * 3], &n, 12);
            }
        const GpuBufferPtr triangleBuffer = device.CreateBuffer(data.size() * 4, 4, data.data()), counts = device.CreateBuffer(size_t(triangles) * 4, 4),
                           none = device.CreateBuffer(80, 16), noOffsets = device.CreateBuffer(4, 4);
        if (!triangleBuffer || !counts || !none || !noOffsets)
            return error = "GPU メモリを確保できません", false;
        uint32_t constants[12] = {triangles, 0, settings.Seed, gpu.Instructions, gpu.Outputs[0], 0, 0, settings.AlignToNormal, Bits(settings.ScaleMin), Bits(settings.ScaleMax), Bits(settings.Density), 0};
        auto srvs = gpu.Srvs(none);
        srvs.insert(srvs.end(), {triangleBuffer, noOffsets});
        if (!DispatchLinear(device, GpuKernel::Scatter, srvs, {counts, none}, constants, 12, 5, triangles, 16))
            return error = "GPU の処理に失敗しました", false;
        uint32_t candidates = 0;
        const GpuBufferPtr offsets = GpuScan(device, counts, triangles, candidates);
        if (!offsets)
            return error = "GPU の累積和に失敗しました", false;
        if (candidates > settings.MaxInstances)
            return error = "配置する数が上限を超えます（" + std::to_string(candidates) + "）", false;
        if (!candidates)
            return true;
        const GpuBufferPtr keep = device.CreateBuffer(size_t(candidates) * 4, 4), all = device.CreateBuffer(size_t(candidates) * 80, 16);
        if (!keep || !all)
            return error = "GPU メモリを確保できません", false;
        constants[1] = 1, constants[6] = candidates;
        srvs.back() = offsets;
        if (!DispatchLinear(device, GpuKernel::Scatter, srvs, {keep, all}, constants, 12, 5, triangles, 16))
            return error = "GPU の処理に失敗しました", false;
        const GpuBufferPtr target = GpuScan(device, keep, candidates, out.Count);
        if (!target)
            return error = "GPU の累積和に失敗しました", false;
        if (!out.Count)
            return true;
        out.Data = device.CreateBuffer(size_t(out.Count) * 80, 16);
        uint32_t compact[4] = {candidates, 0, 0, 0};
        if (!out.Data || !DispatchLinear(device, GpuKernel::Compact, {keep, target, all}, {out.Data}, compact, 4, 1, candidates, 64))
            return error = "GPU の処理に失敗しました", false;
        return true;
    }

    GpuInstances UploadInstances(GpuDevice& device, const std::vector<Matrix>& transforms)
    {
        std::vector<Float4> data(transforms.size() * 5);
        for (size_t i = 0; i < transforms.size(); ++i)
        {
            std::memcpy(&data[i * 5], transforms[i].m, 64);
            data[i * 5 + 4] = {float(i & 0xffffff), 0, 1, 0};
        }
        GpuInstances out;
        if (!data.empty())
            out.Data = device.CreateBuffer(data.size() * 16, 16, data.data());
        out.Count = out.Data ? static_cast<uint32_t>(transforms.size()) : 0;
        return out;
    }

    bool GpuEvaluateField(GpuDevice& device, const Program& program, const std::vector<Float3>& positions, const std::vector<Float3>* normals,
                          const std::vector<GArray>& arrays, std::vector<std::vector<Float4>>& out)
    {
        const uint32_t count = static_cast<uint32_t>(positions.size());
        GpuProgram gpu;
        if (!count || program.Outputs.size() > 2 || !UploadProgram(device, program, gpu))
            return false;
        std::vector<Float4> inputs((std::max)(size_t(count) * arrays.size(), size_t{1}));
        for (size_t a = 0; a < arrays.size(); ++a)
        {
            const auto converted = std::visit([](const auto& v) {
                using T = std::decay_t<decltype(v[0])>;
                std::vector<Float4> r(v.size());
                for (size_t i = 0; i < v.size(); ++i)
                    if constexpr (std::is_same_v<T, Float4>)
                        r[i] = v[i];
                    else if constexpr (std::is_same_v<T, Float3>)
                        r[i] = {v[i].x, v[i].y, v[i].z, 0};
                    else
                        r[i] = {float(v[i]), float(v[i]), float(v[i]), float(v[i])};
                return r;
            }, arrays[a]);
            std::copy(converted.begin(), converted.end(), inputs.begin() + static_cast<std::ptrdiff_t>(a * count));
        }
        const float zero[3]{};
        const GpuBufferPtr p = device.CreateBuffer(size_t(count) * 12, 4, positions.data()), n = device.CreateBuffer(normals ? size_t(count) * 12 : 12, 4, normals ? static_cast<const void*>(normals->data()) : zero),
                           in = device.CreateBuffer(inputs.size() * 16, 16, inputs.data()), result = device.CreateBuffer(size_t(count) * 16 * program.Outputs.size(), 16);
        if (!p || !n || !in || !result)
            return false;
        auto srvs = gpu.Srvs(in);
        srvs.insert(srvs.end(), {p, n});
        uint32_t constants[8] = {count, gpu.Instructions, gpu.Outputs[0], gpu.Outputs.back(), normals ? 1u : 0u, static_cast<uint32_t>(gpu.Outputs.size()), 0, 0};
        if (!DispatchLinear(device, GpuKernel::Field, srvs, {result}, constants, 8, 6, count, 64))
            return false;
        out.assign(gpu.Outputs.size(), std::vector<Float4>(count));
        for (size_t o = 0; o < out.size(); ++o)
            if (!device.Read(result, o * count * 16, size_t(count) * 16, out[o].data()))
                return false;
        return true;
    }

    void SetFieldAccelerator(std::shared_ptr<GpuDevice> device)
    {
        const std::lock_guard<std::mutex> lock(g_AcceleratorLock);
        g_Accelerator = std::move(device);
    }
    std::shared_ptr<GpuDevice> FieldAccelerator()
    {
        const std::lock_guard<std::mutex> lock(g_AcceleratorLock);
        return g_Accelerator;
    }
}
