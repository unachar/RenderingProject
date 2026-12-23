// GPU（Vulkan）の結果を CPU 参照と比べる
#include "../../source/geometrynodes/graphbuilder.h"
#include "vulkandevice.h"
#include <chrono>
#include <cstdio>

using namespace GeoTool;

static int g_Failed = 0, g_Checked = 0;
static void Check(bool ok, const char* text, int line)
{
    ++g_Checked;
    if (!ok)
        ++g_Failed, std::printf("FAILED line %d  %s\n", line, text);
}
#define CHECK(...) Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)
static double Seconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::vector<Float3> Cloud(size_t n, float extent)
{
    std::vector<Float3> p(n);
    for (size_t i = 0; i < n; ++i)
        p[i] = {(Unit(HashU32(uint32_t(i), 1)) - 0.5f) * extent, (Unit(HashU32(uint32_t(i), 2)) - 0.5f) * extent, (Unit(HashU32(uint32_t(i), 3)) - 0.5f) * extent};
    return p;
}

static void TestScan(VulkanDevice& device)
{
    for (const uint32_t n : {1u, 255u, 256u, 257u, 70000u, 200001u})
    {
        std::vector<uint32_t> v(n), out(n);
        for (uint32_t i = 0; i < n; ++i)
            v[i] = HashU32(i) % 5;
        uint32_t total = 0;
        const auto scanned = GpuScan(device, device.CreateBuffer(n * 4, 4, v.data()), n, total);
        device.Read(scanned, 0, n * 4, out.data());
        uint32_t sum = 0;
        bool same = true;
        for (uint32_t i = 0; i < n; ++i)
            same &= out[i] == sum, sum += v[i];
        CHECK(same && total == sum);
    }
}

// Field を出力に持つノードをすべて、GPU と CPU で同じ入力から計算する
static void TestOperations(VulkanDevice& device)
{
    const auto positions = Cloud(4096, 8);
    std::vector<Float3> normals(positions.size());
    for (size_t i = 0; i < normals.size(); ++i)
        normals[i] = Normalize(positions[i]);
    PointCloud cloud;
    cloud.Positions.Set(std::vector<Float3>(positions)), cloud.Attributes.Set("normal", Domain::Point, std::vector<Float3>(normals));
    int compared = 0;
    for (const auto& desc : NodeLibrary::Get().All())
    {
        if (!desc.GpuCapable || desc.Special)
            continue;
        size_t variants = 1;
        for (const auto& p : desc.Properties)
            variants = (std::max)(variants, p.Options.size());
        for (size_t variant = 0; variant < variants; ++variant)
        {
            GraphBuilder b;
            const auto node = b.Add(desc.Type.c_str(), 0, 0);
            for (const auto& p : desc.Properties)
                if (p.What == PropertyDecl::Kind::Enum && variant < p.Options.size())
                    b.Prop(node, p.Id.c_str(), double(variant));
            const auto pos = b.Add("position", -300, 0), sep = b.Add("separate_xyz", -200, 0);
            b.Link(pos, sep, "vector");
            // 数値の Field 入力へ位置の成分を流し込む
            const char* const axes[] = {"x", "y", "z"};
            int k = 0;
            const auto sockets = b.Sockets(node.Node);
            for (const auto& i : sockets.Inputs)
                if (IsNumeric(i.Type) && i.Use == SocketUse::Field && !i.Implicit && i.Id != "scale" && i.Id != "id")
                    b.Link(i.Type == SocketType::Vector ? pos : b.Out(sep, axes[k++ % 3]), node, i.Id.c_str());
            for (const auto& o : sockets.Outputs)
            {
                if (!IsNumeric(o.Type))
                    continue;
                Evaluator e;
                EvalSettings settings;
                GraphBuilder c = b;
                const auto grid = c.Add("mesh_grid", 0, 300), set = c.Add("set_position", 200, 0);
                c.Link(grid, set, "geometry").Link(c.Out(node, o.Id.c_str()), set, "offset").Finish(set);
                const auto r = e.Run(c.Doc, settings);
                const FieldPtr field = r.Report(0, node.Node)->Outputs.at(o.Id).Field;
                if (!field)
                    continue;
                ProgramBuilder builder;
                FieldCompiler compiler(builder, ProgramBuilder::kNone);
                const Program program = builder.Finish({compiler.Compile(field)});
                if (!compiler.External.empty())
                    continue;
                CHECK(program.FitsGpu());
                std::vector<std::vector<Float4>> gpu;
                if (!GpuEvaluateField(device, program, positions, &normals, {}, gpu))
                {
                    CHECK(false);
                    continue;
                }
                const GArray cpu = Evaluate(FieldContext::On(cloud), {field})[0];
                double worst = 0;
                size_t outliers = 0;
                const auto lanes = LaneCount(field->Type);
                const auto reference = ConvertTo<Float4>(GArray(cpu));
                for (size_t i = 0; i < reference.size(); ++i)
                    for (uint32_t l = 0; l < lanes; ++l)
                    {
                        const double x = (&reference[i].x)[l], y = (&gpu[0][i].x)[l], d = std::fabs(x - y) / (std::max)(1.0, std::fabs(x));
                        if (!(d < 2e-3)) // 比較・床関数の境目や tan の発散点だけが外れうる
                            ++outliers;
                        else
                            worst = (std::max)(worst, d);
                    }
                ++compared;
                if (outliers > reference.size() / 200)
                    std::printf("  %s variant %zu %s: %zu outliers, worst %.2g\n", desc.Type.c_str(), variant, o.Id.c_str(), outliers, worst), CHECK(false);
            }
        }
    }
    std::printf("compared %d field outputs on the GPU\n", compared);
    CHECK(compared > 80);
}

static SdfPtr TestShape()
{
    const FieldPtr noise = Fields::Op(GEO_OP_NOISE, SocketType::Float, {Fields::Mul(Fields::Position(), Fields::Constant(Float3(2.5f)))}, {0, 0, 4, 7, 2, 0.5f, 1});
    const FieldPtr bump = Fields::Op(GEO_OP_MUL, SocketType::Float, {Fields::Op(GEO_OP_SUB, SocketType::Float, {noise, Fields::Constant(0.5f)}), Fields::Constant(0.25f)});
    SdfPtr s = SdfNode::Combine(SdfNode::Op::Union, SdfNode::Leaf(SdfNode::Op::Sphere, {0.8f}), SdfNode::Transform(SdfNode::Leaf(SdfNode::Op::Box, {0.4f, 0.4f, 0.4f, 0.05f}), Matrix::Compose({0.8f, 0.2f, 0}, {0.4f, 0.3f, 0}, {1, 1, 1})), 0.3f);
    s = SdfNode::Combine(SdfNode::Op::Subtract, s, SdfNode::Leaf(SdfNode::Op::Capsule, {1.5f, 0.25f}), 0.05f);
    return SdfNode::Displace(s, bump, 0.5f);
}

static void TestSurface(VulkanDevice& device)
{
    Bounds box;
    box.Add({-1.6f, -1.6f, -1.6f}), box.Add({1.6f, 1.6f, 1.6f});
    const Program program = CompileSdf(TestShape());
    CHECK(program.FitsGpu());
    GpuSurface surface;
    std::string error;
    const float voxel = 3.2f / 61;
    CHECK(GpuExtractSurface(device, program, box, voxel, {1, 1, 1, 1}, surface, error));
    SurfaceSettings settings;
    settings.VoxelSize = voxel;
    float actual = 0;
    const Mesh mesh = ExtractSurface(program, box, settings, actual);
    CHECK(surface.VertexCount == mesh.FaceCount() * 6 && mesh.FaceCount() > 5000);
    std::vector<float> v(size_t(surface.VertexCount) * 12);
    device.Read(surface.Vertices, 0, v.size() * 4, v.data());
    // 四角形の並びは同じ（z → y → x の順）。角の集合と法線の向きを比べる
    double worst = 0;
    size_t opposed = 0;
    for (size_t f = 0; f < mesh.FaceCount(); ++f)
        for (int k = 0; k < 6; ++k)
        {
            const float* p = &v[(f * 6 + k) * 12];
            double best = 1e9;
            for (int c = 0; c < 4; ++c)
                best = (std::min)(best, double(Length(mesh.Positions[mesh.CornerVerts[f * 4 + c]] - Float3{p[0], p[1], p[2]})));
            worst = (std::max)(worst, best), opposed += Dot(mesh.FaceNormals()[f], {p[3], p[4], p[5]}) < 0;
        }
    std::printf("surface: %zu quads, max vertex difference %.2g, %zu of %u normals opposed\n", mesh.FaceCount(), worst, opposed, surface.VertexCount);
    CHECK(worst < 1e-3);
    CHECK(opposed < surface.VertexCount / 200); // 細い溝の折り返しだけ、面と勾配の向きが割れることがある
    // 格子（Mesh to SDF）も GPU で標本化できる
    const auto grid = std::make_shared<const Volume>(MeshToDistance(mesh, 0.08f, 0, actual));
    const Program sampled = CompileSdf(SdfNode::FromGrid(grid));
    CHECK(GpuExtractSurface(device, sampled, grid->Box(), 0.08f, {1, 1, 1, 1}, surface, error));
    settings.VoxelSize = 0.08f;
    const size_t reference = ExtractSurface(sampled, grid->Box(), settings, actual).FaceCount();
    CHECK(std::abs(double(surface.VertexCount / 6) - double(reference)) < double(reference) * 0.002 + 2);
}

static void TestScatter(VulkanDevice& device)
{
    // CPU のノードと同じ点になる
    GraphBuilder b;
    const auto terrain = b.Add("height_field", 0, 0), noise = b.Add("terrain_noise", -200, 0), vegetation = b.Add("vegetation_distribution", 0, 200), points = b.Add("distribute_points_on_faces", 200, 0);
    b.Set(terrain, "resolution", 65.f).Set(terrain, "scale", 4.f).Set(vegetation, "altitude_min", -5.f).Set(vegetation, "density", 6.f).Set(points, "seed", 9.f);
    b.Link(noise, terrain, "height").Link(terrain, points, "mesh").Link(vegetation, points, "density").Finish(points);
    Evaluator e;
    const auto r = e.Run(b.Doc, {});
    CHECK(!r.HasError);
    const auto& cpu = *r.Geometry.Points;
    const Mesh& mesh = *r.Report(0, terrain.Node)->Outputs.at("terrain").Geometry->MeshData;
    ScatterSettings settings;
    settings.Seed = 9;
    GpuInstances instances;
    std::string error;
    CHECK(GpuScatter(device, mesh, r.Report(0, vegetation.Node)->Outputs.at("density").Field, settings, instances, error));
    const double difference = std::fabs(double(instances.Count) - double(cpu.Positions.Size()));
    std::printf("scatter: CPU %zu, GPU %u points\n", cpu.Positions.Size(), instances.Count);
    CHECK(cpu.Positions.Size() > 1000 && difference <= cpu.Positions.Size() * 0.002);
    std::vector<Float4> data(size_t(instances.Count) * 5);
    device.Read(instances.Data, 0, data.size() * 16, data.data());
    const auto ids = std::get<std::vector<int32_t>>(*cpu.Attributes.Find("id")->Data);
    std::map<std::pair<int, int>, Float3> reference;
    for (size_t i = 0; i < ids.size(); ++i)
        reference[{ids[i], int(std::floor(cpu.Positions[i].x * 4))}] = cpu.Positions[i];
    size_t matched = 0;
    for (size_t i = 0; i < instances.Count; ++i)
    {
        const Float4 p = data[i * 5 + 3];
        const auto it = reference.find({int(data[i * 5 + 4].x), int(std::floor(p.x * 4))});
        matched += it != reference.end() && Length(it->second - Float3{p.x, p.y, p.z}) < 1e-3f;
    }
    CHECK(matched > instances.Count * 0.995);

    // カリング：半分だけ見える平面
    struct
    {
        Float4 Planes[6];
        Float3 Center;
        float Radius;
        Float3 Camera;
        float MinimumPixels;
        uint32_t Count, First, Capacity;
        float PixelScale;
    } constants{};
    static_assert(sizeof(constants) == 144);
    constants.Planes[0] = {1, 0, 0, 0}, constants.Radius = 0, constants.Count = instances.Count, constants.Capacity = instances.Count, constants.PixelScale = 1000;
    for (int i = 1; i < 6; ++i)
        constants.Planes[i] = {0, 0, 0, 1};
    const uint32_t arguments[4] = {3, 0, 0, 0};
    const auto visible = device.CreateBuffer(size_t(instances.Count) * 4, 4), args = device.CreateBuffer(16, 4, arguments);
    device.Dispatch(GpuKernel::Cull, {instances.Data}, {visible, args}, &constants, sizeof(constants), (instances.Count + 63) / 64, 1, 1);
    uint32_t result[4];
    device.Read(args, 0, 16, result);
    uint32_t expected = 0;
    for (size_t i = 0; i < instances.Count; ++i)
        expected += data[i * 5 + 3].x >= 0;
    CHECK(result[1] == expected && result[0] == 3);
}

// 評価器から使ったときも同じ形になる
static void TestAccelerator(VulkanDevice& device, const std::shared_ptr<VulkanDevice>& shared)
{
    GraphBuilder b;
    const auto terrain = b.Add("height_field", 0, 0), noise = b.Add("terrain_noise", -200, 0);
    b.Set(terrain, "resolution", 513.f).Set(terrain, "scale", 4.f).Link(noise, terrain, "height").Finish(terrain);
    double t = Seconds();
    const auto cpu = Evaluator().Run(b.Doc, {});
    const double cpuTime = Seconds() - t;
    SetFieldAccelerator(shared);
    const uint64_t before = device.DispatchCount;
    t = Seconds();
    const auto gpu = Evaluator().Run(b.Doc, {});
    const double gpuTime = Seconds() - t;
    SetFieldAccelerator(nullptr);
    CHECK(device.DispatchCount > before);
    double worst = 0;
    for (size_t i = 0; i < cpu.Geometry.MeshData->VertexCount(); ++i)
        worst = (std::max)(worst, double(Length(cpu.Geometry.MeshData->Positions[i] - gpu.Geometry.MeshData->Positions[i])));
    std::printf("accelerated height field 513x513: max difference %.2g (CPU %.0f ms, software Vulkan %.0f ms)\n", worst, cpuTime * 1000, gpuTime * 1000);
    CHECK(worst < 5e-3);
}

int main(int argc, char** argv)
{
    const auto device = std::make_shared<VulkanDevice>(argc > 1 ? argv[1] : "spv");
    std::printf("device: %s\n", device->Name().c_str());
    TestScan(*device);
    TestOperations(*device);
    TestSurface(*device);
    TestScatter(*device);
    TestAccelerator(*device, device);
    CHECK(device->ValidationErrors() == 0);
    std::printf("%d checks, %d failed\n", g_Checked, g_Failed);
    return g_Failed ? 1 : 0;
}
