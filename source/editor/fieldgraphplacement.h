#pragma once

// No ImGui, render device or ECS dependency. This job prepares an ordinary
// field mesh; a later editor integration supplies the existing placement callback.
#include "../rendering/field/fieldgraphasset.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace FieldGraphPlacement
{
    namespace Asset = UnifiedField::FieldGraphAsset;
    namespace Graph = UnifiedField::FieldGraph;
    namespace Author = UnifiedField::FieldGraphAuthoring;

    struct Context
    {
        std::uint64_t scene = 0, play = 0, owner = 0;
        bool editing = false;
        bool operator==(const Context&) const = default;
    };

    struct Request
    {
        Context context;
        std::uint64_t deliveryId = 0; // Nonzero, strictly increasing across all contexts of this controller.
        std::filesystem::path assetRoot, source; // Absolute, source beneath assetRoot.
        std::array<float,3> position{};
    };

    enum class Status
    {
        Idle, Pending, Accepted, Busy, Duplicate, Stale, InvalidRequest, OutsideRoot, Symlink, NotRegular,
        ReadFailed, FileLimit, ParseFailed, CompileFailed, BakeFailed, Ready, WorkerFailed, Published, PublishFailed
    };

    struct Result
    {
        Status status = Status::WorkerFailed;
        std::error_code error;
        Asset::Result asset;
        Graph::CompileResult compile;
        Author::BakeStatus bake = Author::BakeStatus::InvalidProgram;
        std::string name;
        FieldSurface::Mesh mesh;
    };

    namespace Detail
    {
        inline bool HasExtension(const std::filesystem::path& path)
        {
            const auto actual = path.extension().native();
            constexpr std::string_view expected = ".fieldgraph";
            return actual.size() == expected.size() &&
                std::equal(actual.begin(),actual.end(),expected.begin(),[](auto c,char e) {
                    return (c >= 'A' && c <= 'Z' ? c + ('a'-'A') : c) == e;
                });
        }

        inline bool IsChild(const std::filesystem::path& value, const std::filesystem::path& root)
        {
            const auto relative = value.lexically_relative(root);
            return !relative.empty() && relative != "." && *relative.begin() != "..";
        }

        // Refuse symlinks along the source path, also checking canonical
        // containment (including redirections not reported as symlinks).
        // Filesystem checks do not claim handle-based security against a
        // concurrent external process changing the asset tree.
        inline Status Resolve(const Request& request, std::filesystem::path& resolved, std::error_code& error)
        {
            namespace fs = std::filesystem;
            if (!request.assetRoot.is_absolute() || !request.source.is_absolute() || !HasExtension(request.source))
                return Status::InvalidRequest;
            for (const auto& part : request.source.relative_path())
                if (part == "..")
                    return Status::OutsideRoot;
            const auto origin = request.assetRoot.lexically_normal();
            const auto input = request.source.lexically_normal();
            if (!IsChild(input,origin))
                return Status::OutsideRoot;
            const auto anchor = fs::canonical(origin,error);
            if (error)
                return Status::ReadFailed;
            if (!fs::is_directory(anchor,error))
                return error ? Status::ReadFailed : Status::NotRegular;

            auto candidate = anchor;
            const auto path = input.lexically_relative(origin);
            for (auto it = path.begin(); it != path.end(); ++it)
            {
                // No drive names, alternate streams or similar URI-like
                // spellings are valid content-browser path components.
                const auto& part = it->native();
                if (part.find(static_cast<fs::path::value_type>(':')) != fs::path::string_type::npos)
                    return Status::InvalidRequest;
                candidate /= *it;
                const auto status = fs::symlink_status(candidate,error);
                if (error)
                    return Status::ReadFailed;
                if (fs::is_symlink(status))
                    return Status::Symlink;
                if (!fs::exists(status))
                    return Status::ReadFailed;
                if (std::next(it) == path.end() ? !fs::is_regular_file(status) : !fs::is_directory(status))
                    return Status::NotRegular;
            }
            auto final = fs::canonical(candidate,error);
            if (error)
                return Status::ReadFailed;
            if (!IsChild(final,anchor))
                return Status::OutsideRoot;
            resolved = std::move(final);
            return Status::Ready;
        }

        inline std::error_code Read(const std::filesystem::path& path, std::span<char> bytes, std::size_t& count)
        {
            count = 0;
            errno = 0;
            std::ifstream file(path,std::ios::binary);
            if (!file)
                return errno ? std::error_code(errno,std::generic_category()) : std::make_error_code(std::errc::io_error);
            file.read(bytes.data(),static_cast<std::streamsize>(bytes.size()));
            if (file.bad() || (file.fail() && !file.eof()))
                return std::make_error_code(std::errc::io_error);
            count = static_cast<std::size_t>(file.gcount());
            return {};
        }
    }

    // Optional reader injection for access-denied and bounded I/O tests.
    template<class Reader>
    [[nodiscard]] Result Prepare(const Request& request, Reader&& read)
    {
        Result result;
        std::filesystem::path path;
        result.status = Detail::Resolve(request,path,result.error);
        if (result.status != Status::Ready)
            return result;

        std::array<char,Asset::MaxGraphBytes+1> bytes;
        std::size_t count = 0;
        result.error = read(path,std::span<char>(bytes),count);
        if (result.error)
        {
            result.status = Status::ReadFailed;
            return result;
        }
        if (count > Asset::MaxGraphBytes)
        {
            result.status = Status::FileLimit;
            return result;
        }
        std::filesystem::path rechecked;
        result.status = Detail::Resolve(request,rechecked,result.error);
        if (result.status != Status::Ready)
            return result;
        if (rechecked != path)
        {
            result.status = Status::ReadFailed;
            return result;
        }

        Asset::Document document;
        result.asset = Asset::Parse(std::string_view(bytes.data(),count),document);
        if (!result.asset.Succeeded())
        {
            result.status = Status::ParseFailed;
            return result;
        }

        Graph::Program program;
        result.compile = Graph::Compile({document.draft.nodes.data(),document.draft.count},document.draft.output,program);
        if (!result.compile.Succeeded())
        {
            result.status = Status::CompileFailed;
            return result;
        }

        auto baked = Author::Bake(program,document.bake);
        result.bake = baked.status;
        if (baked.status != Author::BakeStatus::Ok)
        {
            result.status = Status::BakeFailed;
            return result;
        }
        const auto stem = path.stem().u8string();
        result.name.assign(stem.begin(),stem.end());
        result.mesh = std::move(baked.mesh);
        return result;
    }

    [[nodiscard]] inline Result Prepare(const Request& request)
    {
        return Prepare(request,Detail::Read);
    }

    // Editor-thread owner. Resets/scene cuts only revoke the result; never
    // destroy the std::async future during normal editor use. Keep this object
    // alive for the editor session; its destructor may join only at shutdown.
    class Controller
    {
    public:
        Controller() = default;
        Controller(const Controller&) = delete;
        Controller& operator=(const Controller&) = delete;

        void SetContext(Context context) noexcept
        {
            if (m_Context != context)
            {
                Cancel();
                m_Context = context;
            }
        }

        void Cancel() noexcept
        {
            if (m_Ticket)
                m_Ticket->revoked = true;
        }

        [[nodiscard]] Status Queue(Request request)
        {
            return Queue(std::move(request),[](const Request& job) { return Prepare(job); });
        }

        template<class Worker>
        [[nodiscard]] Status Queue(Request request, Worker worker)
        {
            if (request.context != m_Context)
                return Status::Stale;
            if (!m_Context.editing || !m_Context.owner || !m_Context.scene || !request.deliveryId ||
                !std::all_of(request.position.begin(),request.position.end(),[](float v) { return std::isfinite(v); }))
                return Status::InvalidRequest;
            if (request.deliveryId <= m_LastDelivery)
                return Status::Duplicate;
            if (m_Ticket)
                return Status::Busy;
            const auto id = request.deliveryId;
            const auto point = request.position;
            try
            {
                // No editor pointers, views into buffers or mutable ECS state.
                m_Work = std::async(std::launch::async,std::move(worker),std::move(request));
            }
            catch (const std::exception&)
            {
                return Status::WorkerFailed;
            }
            m_Ticket = Ticket{point,false};
            m_LastDelivery = id;
            return Status::Accepted;
        }

        // Publish runs on the caller's editor thread, exactly once for the
        // accepted delivery, after taking the result out of the worker slot.
        template<class Publish>
        [[nodiscard]] Status Poll(Publish&& publish, Result* details = nullptr)
        {
            if (!m_Ticket)
                return Status::Idle;
            if (m_Work.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return Status::Pending;
            const auto ticket = std::exchange(m_Ticket,std::nullopt);
            Result result;
            try { result = m_Work.get(); }
            catch (...) { result.status = Status::WorkerFailed; }
            if (ticket->revoked)
                return Status::Stale;
            if (result.status == Status::Ready)
            {
                try
                {
                    result.status = publish(result.mesh,result.name.c_str(),ticket->position.data()) ?
                        Status::Published : Status::PublishFailed;
                }
                catch (...) { result.status = Status::PublishFailed; }
            }
            const auto status = result.status;
            if (details)
            {
                result.mesh = {}; // Diagnostic records do not extend payload lifetime.
                *details = std::move(result);
            }
            return status;
        }

    private:
        struct Ticket { std::array<float,3> position; bool revoked; };
        Context m_Context;
        std::optional<Ticket> m_Ticket;
        std::future<Result> m_Work;
        std::uint64_t m_LastDelivery = 0;
    };
}
