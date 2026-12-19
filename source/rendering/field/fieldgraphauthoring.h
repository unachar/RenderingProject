#pragma once

#include "fieldgraph.h"
#include "fieldsurface.h"

#include <array>
#include <cstdint>
#include <limits>
#include <span>

namespace UnifiedField::FieldGraphAuthoring
{
    namespace Graph = FieldGraph;
    using Graph::Node;
    using Graph::NodeId;
    using Graph::Op;

    // These limits are for editor baking only, not a claim about the infinite field.
    inline constexpr std::uint32_t MinCells = 12, MaxCells = 48;
    inline constexpr double MinHalfExtent = 0.5, MaxHalfExtent = 12.0;
    inline constexpr std::uint32_t ExpandedVertexBytes = 48;
    inline constexpr std::uint32_t TriangleListByteBudget = 8u * 1024u * 1024u;
    inline constexpr std::uint32_t MaxBakeTriangles = TriangleListByteBudget / (3u * ExpandedVertexBytes);
    inline constexpr NodeId MaxCanvasNodeId = (std::numeric_limits<NodeId>::max)() >> 3;
    inline constexpr NodeId NoNode = Graph::NoNode;

    inline bool IsBinary(Op op) noexcept { return op == Op::Union || op == Op::Difference; }

    enum class EditStatus { Applied, Unchanged, MissingNode, InvalidSlot, Cycle };

    struct DraftSnapshot
    {
        std::array<Node, Graph::MaxProgramNodes> nodes{};
        std::size_t count = 0;
        NodeId output = NoNode;
    };

    class History;

    class Draft
    {
      public:
        std::span<const Node> Nodes() const noexcept { return {m_Nodes.data(), m_Size}; }
        NodeId Output() const noexcept { return m_Output; }
        std::uint64_t Revision() const noexcept { return m_Revision; }

        const Node* Find(NodeId id) const noexcept
        {
            const auto index = Index(id);
            return index == m_Size ? nullptr : &m_Nodes[index];
        }

        NodeId Add(Op op) noexcept
        {
            if (m_Size == m_Nodes.size() || m_NextId > MaxCanvasNodeId)
                return NoNode;
            Node node;
            node.op = op;
            switch (op)
            {
            case Op::Sphere: node.a[3] = 1.25; break;
            case Op::Box: node.b = {1, 1, 1, 0}; break;
            case Op::RoundedBox: node.a[3] = .24; node.b = {1, 1, 1, 0}; break;
            case Op::Capsule: node.a = {0, -.8, 0, .45}; node.b = {0, .8, 0, 0}; break;
            case Op::Plane: node.b[1] = 1; break;
            case Op::Gyroid: node.a[3] = 2; node.b[0] = .12; break;
            case Op::Union:
            case Op::Difference: break;
            default: return NoNode;
            }
            node.id = m_NextId++;
            m_Nodes[m_Size++] = node;
            ++m_Revision;
            return node.id;
        }

        bool Remove(NodeId id) noexcept
        {
            const auto index = Index(id);
            if (index == m_Size)
                return false;
            for (std::size_t j = index + 1; j < m_Size; ++j)
                m_Nodes[j - 1] = m_Nodes[j];
            --m_Size;
            for (std::size_t j = 0; j < m_Size; ++j)
            {
                if (m_Nodes[j].first == id)
                    m_Nodes[j].first = NoNode;
                if (m_Nodes[j].second == id)
                    m_Nodes[j].second = NoNode;
            }
            if (m_Output == id)
                m_Output = NoNode;
            ++m_Revision;
            return true;
        }

        bool SetParameters(NodeId id, const std::array<double, 4>& a, const std::array<double, 4>& b,
                           std::uint32_t material) noexcept
        {
            const auto index = Index(id);
            if (index == m_Size || IsBinary(m_Nodes[index].op))
                return false;
            auto& node = m_Nodes[index];
            if (a == node.a && b == node.b && material == node.material)
                return false;
            node.a = a;
            node.b = b;
            node.material = material;
            ++m_Revision; // Drafts can be incomplete or have an invalid field; Compile diagnoses them.
            return true;
        }

        EditStatus CanConnect(NodeId source, NodeId destination, unsigned input) const noexcept
        {
            const auto from = Index(source), to = Index(destination);
            if (from == m_Size || to == m_Size)
                return EditStatus::MissingNode;
            if (input > 1 || !IsBinary(m_Nodes[to].op))
                return EditStatus::InvalidSlot;
            if ((input == 0 ? m_Nodes[to].first : m_Nodes[to].second) == source)
                return EditStatus::Unchanged;
            return DependsOn(from, to) ? EditStatus::Cycle : EditStatus::Applied;
        }

        EditStatus Connect(NodeId source, NodeId destination, unsigned input) noexcept
        {
            const auto status = CanConnect(source, destination, input);
            if (status != EditStatus::Applied)
                return status;
            auto& node = m_Nodes[Index(destination)];
            (input == 0 ? node.first : node.second) = source;
            ++m_Revision;
            return status;
        }

        bool Disconnect(NodeId destination, unsigned input) noexcept
        {
            const auto index = Index(destination);
            if (index == m_Size || input > 1 || !IsBinary(m_Nodes[index].op))
                return false;
            auto& node = m_Nodes[index];
            auto& link = input == 0 ? node.first : node.second;
            if (link == NoNode)
                return false;
            link = NoNode;
            ++m_Revision;
            return true;
        }

        bool SelectOutput(NodeId source) noexcept
        {
            if (source == m_Output || (source != NoNode && Index(source) == m_Size))
                return false;
            m_Output = source;
            ++m_Revision;
            return true;
        }

        Graph::CompileResult Compile(Graph::Program& result) const noexcept
        {
            return Graph::Compile(Nodes(), m_Output, result);
        }

        DraftSnapshot Capture() const noexcept { return {m_Nodes, m_Size, m_Output}; }

        // Unlike Compile, validate every present node and link, even if unused.
        // Missing links and an unselected output are normal, serializable drafts.
        static Graph::CompileResult ValidateSnapshot(const DraftSnapshot& snapshot) noexcept
        {
            using Status = Graph::CompileStatus;
            if (snapshot.count > Graph::MaxProgramNodes)
                return {Status::ProgramLimit, snapshot.output};
            Draft probe;
            probe.m_Size = snapshot.count;
            probe.m_Nodes = snapshot.nodes;
            for (std::size_t i = 0; i < probe.m_Size; ++i)
            {
                const auto& node = probe.m_Nodes[i];
                if (node.id == 0 || node.id > MaxCanvasNodeId)
                    return {Status::InvalidId, node.id};
                if (probe.Index(node.id) != i)
                    return {Status::DuplicateId, node.id};
                Graph::PackedNode packed;
                const auto status = Graph::Detail::Pack(node, packed);
                if (status != Status::Ok)
                    return {status, node.id};
            }
            if (snapshot.output != NoNode && probe.Index(snapshot.output) == probe.m_Size)
                return {Status::MissingOutput, snapshot.output};
            for (std::size_t i = 0; i < probe.m_Size; ++i)
            {
                const auto& node = probe.m_Nodes[i];
                for (const NodeId input : {node.first, node.second})
                {
                    if (input == NoNode)
                        continue;
                    const auto source = probe.Index(input);
                    if (source == probe.m_Size)
                        return {Status::MissingInput, node.id, input};
                    if (probe.DependsOn(source, i))
                        return {Status::Cycle, node.id, input};
                }
            }
            return {};
        }

        [[nodiscard]] Graph::CompileResult Replace(const DraftSnapshot& snapshot) noexcept
        {
            const auto check = ValidateSnapshot(snapshot);
            if (check.Succeeded())
                RestoreCaptured(snapshot);
            return check;
        }

      private:
        friend class History;

        // Undo can restore a trusted, temporarily invalid parameter edit.
        // All data coming from files uses Replace rather than this entry point.
        void RestoreCaptured(const DraftSnapshot& snapshot) noexcept
        {
            m_Nodes = snapshot.nodes;
            m_Size = snapshot.count;
            m_Output = snapshot.output;
            for (const auto& node : Nodes())
                m_NextId = (std::max)(m_NextId, node.id + 1);
            ++m_Revision; // Never restore old revision numbers or reuse removed IDs.
        }

        std::size_t Index(NodeId id) const noexcept
        {
            for (std::size_t i = 0; i < m_Size; ++i)
            {
                if (m_Nodes[i].id == id)
                    return i;
            }
            return m_Size;
        }

        bool DependsOn(std::size_t from, std::size_t target) const noexcept
        {
            std::array<bool, Graph::MaxProgramNodes> seen{};
            std::array<std::size_t, Graph::MaxProgramNodes> pending;
            std::size_t count = 0;
            const auto push = [&](std::size_t index) {
                if (index < m_Size && !seen[index])
                {
                    seen[index] = true;
                    pending[count++] = index;
                }
            };
            push(from);
            while (count > 0)
            {
                const auto current = pending[--count];
                if (current == target)
                    return true;
                const auto& node = m_Nodes[current];
                if (IsBinary(node.op))
                {
                    push(Index(node.first));
                    push(Index(node.second));
                }
            }
            return false;
        }

        std::array<Node, Graph::MaxProgramNodes> m_Nodes{};
        std::size_t m_Size = 0;
        NodeId m_Output = NoNode;
        NodeId m_NextId = 1;
        std::uint64_t m_Revision = 0;
    };

    struct BakeSettings
    {
        std::uint32_t cells = 24;
        double halfExtent = 3.5;

        bool operator==(const BakeSettings&) const = default;
    };

    inline bool ValidBakeSettings(const BakeSettings& settings) noexcept
    {
        return settings.cells >= MinCells && settings.cells <= MaxCells &&
               settings.halfExtent >= MinHalfExtent && settings.halfExtent <= MaxHalfExtent;
    }

    // No scene pointer or mutable draft is owned by a queued worker.
    struct BakeTicket
    {
        std::uint64_t revision = 0;
        BakeSettings settings;

        bool Matches(const Draft& draft, const BakeSettings& current) const noexcept
        {
            return revision == draft.Revision() && settings == current;
        }
    };

    enum class BakeStatus { Ok, InvalidProgram, InvalidSettings, InvalidSample, OpenBoundary, Empty, LimitExceeded };

    struct BakeResult
    {
        BakeStatus status = BakeStatus::InvalidProgram;
        FieldSurface::Mesh mesh;
    };

    [[nodiscard]] inline BakeResult Bake(const Graph::Program& program, const BakeSettings& settings)
    {
        if (program.Nodes().empty())
            return {BakeStatus::InvalidProgram, {}};
        if (!ValidBakeSettings(settings))
            return {BakeStatus::InvalidSettings, {}};

        const double h = settings.halfExtent;
        const auto n = settings.cells;
        const FieldSurface::Grid grid{{-h, -h, -h}, {h, h, h}, n, n, n};
        const auto sample = [&](FieldSurface::Vec3 p) { return Graph::Evaluate(program, {p.x, p.y, p.z}); };
        // Match the extractor's lattice coordinates. This only certifies an
        // uncut sampled boundary, not the continuous field at higher frequencies.
        const auto lattice = [h, n](std::uint32_t i) {
            return i == 0 ? -h : i == n ? h : -h + (2.0 * h) * (static_cast<double>(i) / n);
        };
        for (unsigned axis = 0; axis < 3; ++axis)
        for (double boundary : {-h, h})
        for (std::uint32_t i = 0; i <= n; ++i)
        for (std::uint32_t j = 0; j <= n; ++j)
        {
            const double u = lattice(i), v = lattice(j);
            const auto p = axis == 0 ? FieldSurface::Vec3{boundary, u, v} :
                           axis == 1 ? FieldSurface::Vec3{u, boundary, v} : FieldSurface::Vec3{u, v, boundary};
            const auto value = sample(p);
            if (!value.IsValid())
                return {BakeStatus::InvalidSample, {}};
            if (value.value <= 0.0)
                return {BakeStatus::OpenBoundary, {}};
        }

        const FieldSurface::Limits limits{MaxCells * MaxCells * MaxCells, MaxBakeTriangles * 3u, MaxBakeTriangles};
        BakeResult result;
        const auto status = FieldSurface::Extract(grid, [&](FieldSurface::Vec3 p) {
            const auto value = sample(p);
            return value.IsValid() ? value.value : std::numeric_limits<double>::quiet_NaN();
        }, result.mesh, limits);
        switch (status)
        {
        case FieldSurface::Status::InvalidGrid: return {BakeStatus::InvalidSettings, {}};
        case FieldSurface::Status::InvalidSample: return {BakeStatus::InvalidSample, {}};
        case FieldSurface::Status::LimitExceeded: return {BakeStatus::LimitExceeded, {}};
        default:
            result.status = result.mesh.indices.empty() ? BakeStatus::Empty : BakeStatus::Ok;
            return result;
        }
    }
}
