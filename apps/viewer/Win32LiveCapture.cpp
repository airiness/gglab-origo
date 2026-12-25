#include "LiveCapture.h"

#include <origo/core/Require.h>

#include <format>
#include <random>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::viewer
{
    namespace
    {
        // One command per connection. Bound time spent on a silent or slow peer, including
        // the final read that lets the client consume the reply before DisconnectNamedPipe.
        constexpr DWORD kPeerTimeoutMs = 500;
        constexpr DWORD kMinimumIntervalMs = 50;
        constexpr DWORD kRequestBytes = 256;
        constexpr DWORD kResponseBytes = 4096;

        struct Close
        {
            void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
        };
        using Handle = std::unique_ptr<void, Close>;

        Handle Event()
        {
            Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            core::Require(event != nullptr, "Cannot create live capture event");
            return event;
        }

        std::vector<std::byte> TokenInfo(HANDLE token, TOKEN_INFORMATION_CLASS kind)
        {
            DWORD bytes = 0;
            GetTokenInformation(token, kind, nullptr, 0, &bytes);
            std::vector<std::byte> data(bytes);
            core::Require(bytes && GetTokenInformation(token, kind, data.data(), bytes, &bytes),
                          "Cannot identify live capture logon");
            return data;
        }

        bool SameUser(DWORD pid, PSID owner)
        {
            // The pipe DACL checks the logon at open. Also require the connecting
            // process to run as the Viewer user, without impersonating the client.
            Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
            HANDLE token = nullptr;
            if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, &token))
            {
                return false;
            }
            Handle writer{token};
            alignas(TOKEN_USER) std::byte user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
            DWORD bytes = 0;
            return GetTokenInformation(writer.get(), TokenUser, user, sizeof(user), &bytes) &&
                   EqualSid(owner, reinterpret_cast<TOKEN_USER*>(user)->User.Sid);
        }

        Handle OpenPipe(const std::string& endpoint, std::vector<std::byte>& owner)
        {
            HANDLE raw = nullptr;
            core::Require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw) != FALSE,
                          "Cannot open live capture owner token");
            Handle token{raw};
            owner = TokenInfo(token.get(), TokenUser);
            const auto groups = TokenInfo(token.get(), TokenLogonSid);
            const auto* logon = reinterpret_cast<const TOKEN_GROUPS*>(groups.data());
            core::Require(logon->GroupCount == 1, "Expected one interactive logon SID");

            // Grant the current logon data access only. FILE_GENERIC_WRITE would also
            // grant FILE_CREATE_PIPE_INSTANCE. The pipe name is public, never a credential.
            alignas(ACL) std::byte
                storage[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
            auto* acl = reinterpret_cast<ACL*>(storage);
            SECURITY_DESCRIPTOR descriptor{};
            core::Require(
                InitializeAcl(acl, sizeof(storage), ACL_REVISION) &&
                    AddAccessAllowedAce(acl, ACL_REVISION, FILE_GENERIC_READ | FILE_WRITE_DATA,
                                        logon->Groups[0].Sid) &&
                    InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) &&
                    SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE),
                "Cannot restrict live capture to this logon");
            SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
            const auto path = LR"(\\.\pipe\)" + std::wstring(endpoint.begin(), endpoint.end());
            const auto pipe = CreateNamedPipeW(
                path.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1,
                kResponseBytes, kRequestBytes, kPeerTimeoutMs, &security);
            core::Require(pipe != INVALID_HANDLE_VALUE, "Cannot open local live capture pipe");
            return Handle{pipe};
        }

        std::string Registration(std::string_view backend, uint64_t run, uint64_t generation)
        {
            std::random_device random;
            return std::format("origo.viewer.v1.{}.{}.{:08x}{:08x}{:08x}{:08x}.{}.{}",
                               GetCurrentProcessId(), backend, random(), random(), random(),
                               random(), run, generation);
        }
    }

    struct LiveCapture::Service
    {
        std::unique_ptr<LiveWork> jobs;
        LiveEvidence evidence;
        Handle stop = Event();
        Handle completed = Event();
        std::vector<std::byte> owner;
        Handle pipe = OpenPipe(evidence.Endpoint(), owner);
        std::atomic<DWORD> peer{0};
        std::thread worker;

        Service(const capture::EvidenceIndex& history, std::string_view backend,
                uint64_t generation, bool work, uint32_t exportItems)
            : jobs(work || exportItems
                       ? std::make_unique<LiveWork>(
                             [thread = GetCurrentThreadId()]
                             {
                                 // The window pump drains thread messages even while minimized.
                                 core::Require(PostThreadMessageW(thread, WM_NULL, 0, 0) != 0,
                                               "Cannot wake live capture host");
                             },
                             work, exportItems)
                       : nullptr),
              evidence(Registration(backend, history.Head().run, generation), history.Head().run,
                       backend, generation, jobs.get())
        {
            evidence.Publish(history, false);
            worker = std::thread([this] { Serve(); });
        }

        ~Service()
        {
            SetEvent(stop.get());
            worker.join();
        }

        template <typename Start>
        bool Transfer(Start start, DWORD& bytes, DWORD timeout = kPeerTimeoutMs) const
        {
            OVERLAPPED io{};
            io.hEvent = completed.get();
            ResetEvent(io.hEvent);
            if (start(&io))
            {
                return GetOverlappedResult(pipe.get(), &io, &bytes, FALSE) != FALSE;
            }
            if (GetLastError() != ERROR_IO_PENDING)
            {
                return false;
            }
            const HANDLE events[]{stop.get(), completed.get()};
            if (WaitForMultipleObjects(2, events, FALSE, timeout) != WAIT_OBJECT_0 + 1)
            {
                CancelIoEx(pipe.get(), &io);
                // Even when cancellation loses a race, keep the buffers and OVERLAPPED
                // alive until the kernel has retired the request.
                GetOverlappedResult(pipe.get(), &io, &bytes, TRUE);
                return false;
            }
            return GetOverlappedResult(pipe.get(), &io, &bytes, FALSE) != FALSE;
        }

        bool Connect() const
        {
            DWORD ignored = 0;
            bool connected = false;
            const bool accepted = Transfer(
                [&](OVERLAPPED* io)
                {
                    const BOOL pending = ConnectNamedPipe(pipe.get(), io);
                    connected = !pending && GetLastError() == ERROR_PIPE_CONNECTED;
                    return pending;
                },
                ignored, INFINITE);
            return accepted || connected;
        }

        void Respond()
        {
            ULONG pid = 0, session = 0;
            DWORD localSession = 0;
            if (!GetNamedPipeClientProcessId(pipe.get(), &pid) ||
                !GetNamedPipeClientSessionId(pipe.get(), &session) ||
                !ProcessIdToSessionId(GetCurrentProcessId(), &localSession) ||
                session != localSession)
            {
                return;
            }
            peer.store(pid);
            const auto policy = evidence.Policy();
            std::array<char, kRequestBytes> input;
            DWORD count = 0;
            const auto read = [&](OVERLAPPED* io)
            { return ReadFile(pipe.get(), input.data(), kRequestBytes, nullptr, io); };
            if (!Transfer(read, count) || !count ||
                WaitForSingleObject(stop.get(), 0) != WAIT_TIMEOUT ||
                !SameUser(pid, reinterpret_cast<TOKEN_USER*>(owner.data())->User.Sid))
            {
                return;
            }
            const auto reply = evidence.Answer({input.data(), count}, policy);
            if (reply.size() > kResponseBytes || evidence.Policy() != policy ||
                WaitForSingleObject(stop.get(), 0) != WAIT_TIMEOUT)
            {
                return;
            }
            const auto write = [&](OVERLAPPED* io)
            {
                return WriteFile(pipe.get(), reply.data(), static_cast<DWORD>(reply.size()),
                                 nullptr, io);
            };
            if (Transfer(write, count) && count == reply.size())
            {
                Transfer(read, count);
            }
        }

        void Serve() noexcept
        {
            try
            {
                while (WaitForSingleObject(stop.get(), 0) == WAIT_TIMEOUT)
                {
                    if (Connect())
                    {
                        Respond();
                    }
                    peer.store(0);
                    DisconnectNamedPipe(pipe.get());
                    if (WaitForSingleObject(stop.get(), kMinimumIntervalMs) != WAIT_TIMEOUT)
                    {
                        break;
                    }
                }
            }
            catch (...)
            {
                // An optional diagnostic failure retires this endpoint only.
            }
            if (jobs)
            {
                jobs->Revoke();
            }
            SetEvent(stop.get());
            pipe.reset();
        }
    };

    LiveCapture::LiveCapture(const capture::EvidenceIndex& history, std::string_view backend,
                             bool work, uint32_t exportItems)
    {
        // A Viewer host owns exactly one device until shutdown. Hub re-entry attaches
        // a new device even when the backend, adapter and process do not change.
        static std::atomic<uint64_t> generation{0};
        m_Service = std::make_unique<Service>(history, backend, ++generation, work, exportItems);
    }

    LiveCapture::~LiveCapture() = default;

    LiveWork* LiveCapture::Jobs() const noexcept
    {
        return m_Service->jobs.get();
    }

    void LiveCapture::Advance(WindowCapture& capture, bool restricted, bool available) noexcept
    {
        if (auto* jobs = Jobs())
        {
            const auto policy = m_Service->evidence.Policy();
            jobs->Advance(capture.ActiveWork(), restricted || !Active() ? policy | 1 : policy,
                          available && capture.CanStartWork(), ObservationTime(), &capture);
        }
    }

    void LiveCapture::Publish(const capture::EvidenceIndex& history, bool restricted,
                              const SharedSelection& selection) noexcept
    {
        if (Active())
        {
            m_Service->evidence.Publish(history, restricted, selection);
        }
    }

    void LiveCapture::Revoke() noexcept
    {
        if (auto* jobs = Jobs())
        {
            jobs->Revoke();
        }
        SetEvent(m_Service->stop.get());
    }

    bool LiveCapture::Active() const noexcept
    {
        return WaitForSingleObject(m_Service->stop.get(), 0) == WAIT_TIMEOUT;
    }

    uint32_t LiveCapture::Peer() const noexcept
    {
        return m_Service->peer.load();
    }

    const std::string& LiveCapture::Endpoint() const noexcept
    {
        return m_Service->evidence.Endpoint();
    }
}
