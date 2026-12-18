#include "format_capture.h"
#include "exclusive_capture.h"
#include "stereo_fifo.h"

#include <evntrace.h>
#include <tdh.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace bridge::wasapi;
using bridge::capture::Format;
using bridge::capture::Sink;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr GUID audioProvider{0xae4bd3be, 0xf36f, 0x45b6, {0x8d, 0x21, 0xbd, 0xd6, 0xfb, 0x83, 0x28, 0x53}};
constexpr GUID noActivity{};
std::atomic<unsigned> traceStarts{};

struct Notice {
    Format format;
    Clock::time_point received;
    LONGLONG sourceTicks = 0;
    double deliveryMs = 0;
};

void winCheck(ULONG status, const char *operation) { check(HRESULT_FROM_WIN32(status), operation); }

double elapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::vector<BYTE> property(EVENT_RECORD &event, PCWSTR name) {
    PROPERTY_DATA_DESCRIPTOR descriptor{};
    descriptor.PropertyName = reinterpret_cast<ULONGLONG>(name);
    descriptor.ArrayIndex = ULONG_MAX;
    ULONG size = 0;
    if (TdhGetPropertySize(&event, 0, nullptr, 1, &descriptor, &size) != ERROR_SUCCESS || size == 0 ||
        size > 4096) {
        return {};
    }
    std::vector<BYTE> data(size);
    if (TdhGetProperty(&event, 0, nullptr, 1, &descriptor, size, data.data()) != ERROR_SUCCESS) {
        return {};
    }
    return data;
}

DWORD unsignedProperty(EVENT_RECORD &event, PCWSTR name) {
    const auto bytes = property(event, name);
    DWORD result = 0;
    if (!bytes.empty() && bytes.size() <= sizeof(result)) {
        std::memcpy(&result, bytes.data(), bytes.size());
    }
    return result;
}

std::wstring endpointProperty(EVENT_RECORD &event) {
    const auto data = property(event, L"Endpoint Id");
    if (data.empty() || data.size() % sizeof(wchar_t) != 0) {
        return {};
    }
    std::wstring result(data.size() / sizeof(wchar_t), L'\0');
    std::memcpy(result.data(), data.data(), data.size());
    if (const auto end = result.find(L'\0'); end != std::wstring::npos) {
        result.resize(end);
    }
    return result;
}

bool matchesExternalSource(DWORD pid) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return false;
    }
    const std::unique_ptr<void, EventCloser> processes(snapshot);
    PROCESSENTRY32W process{};
    process.dwSize = sizeof(process);
    for (BOOL found = Process32FirstW(processes.get(), &process); found;
         found = Process32NextW(processes.get(), &process)) {
        if (process.th32ProcessID == pid) {
            return _wcsicmp(process.szExeFile, L"audiodg.exe") != 0;
        }
    }
    return false;
}

bool matchesSource(DWORD pid, const std::wstring &source) {
    const bool anySource = source.empty() || source == L"*";
    if (anySource && (!pid || pid == GetCurrentProcessId())) {
        return false;
    }
    const std::unique_ptr<void, EventCloser> process(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    std::array<wchar_t, 4096> path{};
    DWORD size = static_cast<DWORD>(path.size());
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path.data(), &size)) {
        return anySource && matchesExternalSource(pid);
    }
    const std::wstring_view full(path.data(), size);
    const size_t slash = full.find_last_of(L"\\/");
    const wchar_t *name = slash == std::wstring_view::npos ? path.data() : path.data() + slash + 1;
    // Event 150 has no share-mode field. Do not use the Windows mixer's device format.
    return anySource ? _wcsicmp(name, L"audiodg.exe") != 0 : _wcsicmp(name, source.c_str()) == 0;
}

struct Mailbox {
    std::unique_ptr<void, EventCloser> signal;
    std::mutex mutex;
    std::deque<Notice> queue;
    bool overrun = false;

    Mailbox() : signal(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (!signal) {
            throw Failure{"Create ETW event", HRESULT_FROM_WIN32(GetLastError())};
        }
    }
    void push(const Notice &notice) {
        const std::scoped_lock guard(mutex);
        if (queue.size() == 8) {
            overrun = true;
        } else {
            queue.push_back(notice);
        }
        SetEvent(signal.get());
    }
    std::optional<Notice> pop() {
        const std::scoped_lock guard(mutex);
        if (overrun) {
            throw Failure{"ETW format queue overrun", E_FAIL};
        }
        if (queue.empty()) {
            return std::nullopt;
        }
        auto result = queue.front();
        queue.pop_front();
        return result;
    }
};

struct Activity {
    GUID key{};
    Clock::time_point seen{};
    std::optional<Notice> notice;
    bool endpointMatches = false;
    bool sent = false;
};

class FormatTrace {
  public:
    FormatTrace(std::wstring endpoint, std::wstring source, Mailbox &mailbox)
        : endpoint_(std::move(endpoint)), source_(std::move(source)), mailbox_(mailbox),
          name_(L"DspBridgeFormat-" + std::to_wstring(GetCurrentProcessId())) {
        QueryPerformanceFrequency(&frequency_);
        properties_.trace.Wnode.BufferSize = sizeof(properties_);
        properties_.trace.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        properties_.trace.Wnode.ClientContext = 1;
        properties_.trace.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
        properties_.trace.FlushTimer = 1;
        properties_.trace.LoggerNameOffset = offsetof(Properties, name);
        ++traceStarts;
        winCheck(StartTraceW(&session_, name_.c_str(), &properties_.trace), "StartTrace");
        try {
            struct FormatEvents {
                BOOLEAN filterIn = TRUE;
                UCHAR reserved = 0;
                USHORT count = 2;
                std::array<USHORT, 2> ids{127, 150};
            } events;
            static_assert(offsetof(FormatEvents, ids) == offsetof(EVENT_FILTER_EVENT_ID, Events));
            EVENT_FILTER_DESCRIPTOR filter{reinterpret_cast<ULONG_PTR>(&events), sizeof(events),
                                           EVENT_FILTER_TYPE_EVENT_ID};
            ENABLE_TRACE_PARAMETERS enable{};
            enable.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
            enable.EnableFilterDesc = &filter;
            enable.FilterDescCount = 1;
            winCheck(EnableTraceEx2(session_, &audioProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                    TRACE_LEVEL_VERBOSE, UINT64_MAX, 0, 0, &enable),
                     "Enable Microsoft-Windows-Audio");
            EVENT_TRACE_LOGFILEW logfile{};
            logfile.LoggerName = name_.data();
            logfile.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD |
                                       PROCESS_TRACE_MODE_RAW_TIMESTAMP;
            logfile.EventRecordCallback = callback;
            logfile.Context = this;
            consumer_ = OpenTraceW(&logfile);
            if (consumer_ == INVALID_PROCESSTRACE_HANDLE) {
                winCheck(GetLastError(), "OpenTrace");
            }
            reader_ = std::jthread([this, consumer = consumer_]() mutable {
                readerStatus_ = ProcessTrace(&consumer, 1, nullptr, nullptr);
                SetEvent(mailbox_.signal.get());
            });
            flusher_ = std::jthread([this](std::stop_token token) {
                while (!token.stop_requested()) {
                    std::this_thread::sleep_for(40ms);
                    if (token.stop_requested()) {
                        break;
                    }
                    Properties snapshot{};
                    snapshot.trace.Wnode.BufferSize = sizeof(snapshot);
                    snapshot.trace.LoggerNameOffset = offsetof(Properties, name);
                    const ULONG status =
                        ControlTraceW(session_, name_.c_str(), &snapshot.trace, EVENT_TRACE_CONTROL_FLUSH);
                    if (status != ERROR_SUCCESS) {
                        flushStatus_ = status;
                        break;
                    }
                }
            });
        } catch (...) {
            stop();
            throw;
        }
    }
    ~FormatTrace() { stop(); }
    FormatTrace(const FormatTrace &) = delete;
    FormatTrace &operator=(const FormatTrace &) = delete;

    void stop() {
        if (flusher_.joinable()) {
            flusher_.request_stop();
            flusher_.join();
        }
        if (session_ != 0) {
            ControlTraceW(session_, name_.c_str(), &properties_.trace, EVENT_TRACE_CONTROL_STOP);
            session_ = 0;
        }
        if (consumer_ != INVALID_PROCESSTRACE_HANDLE) {
            CloseTrace(consumer_);
            consumer_ = INVALID_PROCESSTRACE_HANDLE;
        }
        if (reader_.joinable()) {
            reader_.join();
        }
    }
    void printStats() const {
        std::printf(
            "etw_selected=%u duplicates=%u other_endpoints=%u wrong_source=%u unrecognized=%u lost=%lu "
            "flush_status=%lu\n",
            selected_, duplicates_, otherEndpoints_, wrongSource_, unrecognized_,
            properties_.trace.EventsLost + properties_.trace.RealTimeBuffersLost, flushStatus_);
    }
    ULONG readerStatus() const { return readerStatus_.load(); }

  private:
    struct Properties {
        EVENT_TRACE_PROPERTIES trace{};
        wchar_t name[128]{};
    };

    static void WINAPI callback(EVENT_RECORD *event) noexcept {
        auto &owner = *static_cast<FormatTrace *>(event->UserContext);
        try {
            owner.select(*event);
        } catch (...) {
            ++owner.unrecognized_;
        }
    }

    Activity &activity(const GUID &id, Clock::time_point now) {
        const auto found = std::ranges::find_if(cache_, [&](const Activity &candidate) {
            return candidate.key == id && now - candidate.seen < 5s;
        });
        if (found != cache_.end()) {
            return *found;
        }
        auto &entry = cache_[cacheNext_++ % cache_.size()];
        entry = {};
        entry.key = id;
        entry.seen = now;
        return entry;
    }

    void select(EVENT_RECORD &event) {
        const auto &header = event.EventHeader;
        const auto id = header.EventDescriptor.Id;
        if (header.ProviderId != audioProvider || header.ActivityId == noActivity ||
            header.EventDescriptor.Version != 0 || (id != 127 && id != 150)) {
            return;
        }
        const auto now = Clock::now();
        if (id == 127) {
            const auto endpoint = endpointProperty(event);
            if (_wcsicmp(endpoint.c_str(), endpoint_.c_str()) != 0) {
                ++otherEndpoints_;
                return;
            }
            activity(header.ActivityId, now).endpointMatches = true;
        } else {
            if (!matchesSource(header.ProcessId, source_)) {
                ++wrongSource_;
                return;
            }
            const Format format{unsignedProperty(event, L"SampleRate"), unsignedProperty(event, L"Channels"),
                                unsignedProperty(event, L"BitsPerSample")};
            if (!format.channels || !format.rate || !format.bits) {
                ++unrecognized_;
                return;
            }
            auto &entry = activity(header.ActivityId, now);
            if (entry.notice) {
                if (entry.notice->format == format) {
                    ++duplicates_;
                } else {
                    ++unrecognized_;
                }
                return;
            }
            LARGE_INTEGER counter{};
            QueryPerformanceCounter(&counter);
            const double delivery = 1000.0 *
                                    static_cast<double>(counter.QuadPart - header.TimeStamp.QuadPart) /
                                    static_cast<double>(frequency_.QuadPart);
            entry.notice = Notice{format, now, header.TimeStamp.QuadPart, delivery};
        }
        auto &entry = activity(header.ActivityId, now);
        if (entry.endpointMatches && entry.notice && !entry.sent) {
            auto confirmed = *entry.notice;
            confirmed.deliveryMs +=
                std::chrono::duration<double, std::milli>(now - confirmed.received).count();
            confirmed.received = now;
            mailbox_.push(confirmed);
            entry.sent = true;
            ++selected_;
        }
    }

    const std::wstring endpoint_;
    const std::wstring source_;
    Mailbox &mailbox_;
    std::wstring name_;
    Properties properties_{};
    TRACEHANDLE session_ = 0;
    TRACEHANDLE consumer_ = INVALID_PROCESSTRACE_HANDLE;
    LARGE_INTEGER frequency_{};
    std::jthread reader_;
    std::jthread flusher_;
    std::atomic<ULONG> readerStatus_{ERROR_IO_PENDING};
    ULONG flushStatus_ = ERROR_SUCCESS;
    std::array<Activity, 32> cache_{};
    size_t cacheNext_ = 0;
    unsigned selected_ = 0;
    unsigned duplicates_ = 0;
    unsigned otherEndpoints_ = 0;
    unsigned wrongSource_ = 0;
    unsigned unrecognized_ = 0;
};

class Capture {
  public:
    Capture(IMMDevice *device, Notice request)
        : notice(request), format(pcm(notice.format.rate, static_cast<WORD>(notice.format.bits),
                                      static_cast<WORD>(notice.format.bits))),
          stream(device, format) {}
    void start() {
        stream.start();
        std::printf("started=%lu/%lu etw_delivery_ms=%.3f event_to_start_ms=%.3f\n", notice.format.rate,
                    notice.format.bits, notice.deliveryMs, elapsedMs(notice.received));
        std::fflush(stdout);
    }
    ~Capture() {
        stream.stop();
        std::printf("closed=%lu/%lu frames=%llu discontinuities=%u\n", notice.format.rate, notice.format.bits,
                    static_cast<unsigned long long>(frames), discontinuities);
    }
    Capture(const Capture &) = delete;
    Capture &operator=(const Capture &) = delete;

    bool read(Sink *sink) {
        UINT32 count{};
        DWORD flags{};
        const auto arrival = Clock::now();
        if (!stream.read(sink, count, flags)) {
            return false;
        }
        discontinuities += (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
        const bool first = frames == 0;
        frames += count;
        if (first) {
            std::printf("first_packet=%lu/%lu event_to_packet_ms=%.3f frames=%u flags=0x%08lX\n",
                        notice.format.rate, notice.format.bits,
                        std::chrono::duration<double, std::milli>(arrival - notice.received).count(), count,
                        flags);
            std::fflush(stdout);
        }
        return first;
    }

    const Notice notice;
    WAVEFORMATEXTENSIBLE format{};
    bridge::capture::ExclusiveCapture stream;
    UINT64 frames = 0;
    unsigned discontinuities = 0;
};

std::unique_ptr<Capture> reopen(IMMDevice *output, const Notice &notice) {
    for (unsigned attempt = 1;; ++attempt) {
        try {
            return std::make_unique<Capture>(output, notice);
        } catch (const Failure &error) {
            if (error.result != AUDCLNT_E_DEVICE_IN_USE || attempt >= 5) {
                throw;
            }
            std::printf("device_in_use_retry=%u\n", attempt);
            std::this_thread::sleep_for(2ms);
        }
    }
}

} // namespace

namespace bridge::capture {
namespace {
int runObserver(const wchar_t *source, unsigned wanted, Sink *sink, const wchar_t *captureId, HANDLE stop, Result *result = nullptr) {
    const auto input = findCable(eRender);
    const auto output = findCable(eCapture);
    if (captureId && endpointId(output.Get()) != captureId) {
        throw Failure{"Selected capture endpoint is not the paired Hi-Fi Cable output", E_INVALIDARG};
    }
    const auto endpoint = endpointId(output.Get());
    const auto devices = enumerateDevices();
    std::uint64_t segment = 0;
    Mailbox mailbox;
    FormatTrace trace(endpointId(input.Get()), source, mailbox);
    std::puts("ready");
    std::fflush(stdout);
    if (sink) {
        sink->ready();
    }

    struct RunningCapture {
        std::unique_ptr<Capture> stream;
        Sink *sink = nullptr;
        HANDLE pendingStart{};
        ~RunningCapture() { close(); }
        void close() noexcept {
            if (!stream) {
                return;
            }
            pendingStart = nullptr;
            if (sink) {
                sink->end();
            }
            stream.reset();
        }
    } current{nullptr, sink};
    LONGLONG latestTicks = 0;
    unsigned firstPackets = 0;
    Clock::time_point finalPacket{};
    const auto drain = sink ? sink->finalCaptureTime() : 0ms;
    const auto until = Clock::now() + 60s;
    const auto stopRequested = [&] { return stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0; };
    while (!stopRequested() &&
           (stop || (Clock::now() < until && (firstPackets < wanted || Clock::now() - finalPacket < drain)))) {
        while (!stopRequested()) {
            const auto next = mailbox.pop();
            if (!next) {
                break;
            }
            if (next->sourceTicks <= latestTicks) {
                continue;
            }
            latestTicks = next->sourceTicks;
            const auto &format = next->format;
            // ETW gives no subtype or valid-bit width for a 32-bit container.
            if (format.channels != 2 || format.rate < 8000 || format.rate > 384000 ||
                format.bits == 32 || !pcm::sampleBytesFor(format.bits, format.bits)) {
                current.close();
                std::printf("hifi unsupported_input_format %lu %lu %lu\n", format.rate, format.bits, format.channels);
                std::fflush(stdout);
                continue;
            }
            if (!current.stream || current.stream->notice.format != next->format) {
                current.close();
                if (!stop && firstPackets == wanted) {
                    return 0;
                }
                try {
                    // Rebind only the selected endpoint; the old IMMDevice can outlive its activation.
                    ComPtr<IMMDevice> selected;
                    const auto lookup = devices->GetDevice(endpoint.c_str(), &selected);
                    DWORD state{};
                    if (FAILED(lookup) || FAILED(selected->GetState(&state)) || state != DEVICE_STATE_ACTIVE) {
                        if (!stop) {
                            throw Failure{"Selected Hi-Fi Cable endpoint is unavailable", AUDCLNT_E_DEVICE_INVALIDATED};
                        }
                        continue;
                    }
                    current.stream = reopen(selected.Get(), *next);
                } catch (const Failure &error) {
                    if (stop && (error.result == AUDCLNT_E_DEVICE_INVALIDATED ||
                                 error.result == AUDCLNT_E_RESOURCES_INVALIDATED)) {
                        continue;
                    }
                    if (error.result != AUDCLNT_E_UNSUPPORTED_FORMAT || !stop) {
                        throw;
                    }
                    std::printf("hifi unsupported_input_format %lu %lu %lu\n", format.rate, format.bits,
                                format.channels);
                    std::fflush(stdout);
                    continue;
                }
                std::puts("hifi input_format_match");
                if (sink) {
                    sink->begin({Backend::HiFiEtw, endpoint.c_str()}, ++segment, current.stream->format);
                    if (result) {
                        ++result->segments;
                    }
                }
                current.pendingStart = sink ? sink->captureReadyEvent() : nullptr;
                if (!current.pendingStart) {
                    current.stream->start();
                }
            }
        }
        if (trace.readerStatus() != ERROR_IO_PENDING) {
            throw Failure{"Real-time ETW consumer stopped", HRESULT_FROM_WIN32(trace.readerStatus())};
        }
        std::array<HANDLE, 3> handles{};
        DWORD count = 0;
        if (stop) {
            handles[count++] = stop;
        }
        handles[count++] = mailbox.signal.get();
        const DWORD captureWait = WAIT_OBJECT_0 + count;
        if (current.stream) {
            handles[count++] = current.pendingStart ? current.pendingStart : current.stream->stream.event();
        }
        const DWORD wait = WaitForMultipleObjects(count, handles.data(), FALSE, 500);
        if (stop && wait == WAIT_OBJECT_0) {
            break;
        }
        if (current.stream && wait == captureWait) {
            try {
                if (current.pendingStart) {
                    current.pendingStart = nullptr;
                    current.stream->start();
                    continue;
                }
                if (current.stream->read(sink) && !stop && ++firstPackets == wanted) {
                    finalPacket = Clock::now();
                }
            } catch (const Failure &error) {
                if (error.result != AUDCLNT_E_DEVICE_INVALIDATED &&
                    error.result != AUDCLNT_E_RESOURCES_INVALIDATED) {
                    throw;
                }
                std::puts("capture_invalidated; waiting for a confirmed format");
                current.close();
            }
        } else if (wait == WAIT_FAILED) {
            winCheck(GetLastError(), "Wait for ETW or capture");
        }
    }
    current.close();
    trace.stop();
    trace.printStats();
    return stop || firstPackets == wanted ? 0 : 2;
}
} // namespace

int observe(const wchar_t *source, unsigned wanted, Sink *sink) {
    return runObserver(source, wanted, sink, nullptr, nullptr);
}

void observeContinuous(const wchar_t *source, const wchar_t *captureId, HANDLE stop, Sink &sink) {
    runObserver(source, 0, &sink, captureId, stop);
}
Result observeContinuous(Route route, const wchar_t *source, HANDLE stop, Sink &sink) {
    if (route.backend == Backend::Vac) {
        return observeVac(route, stop, sink);
    }
    Result result;
    runObserver(source, 0, &sink, route.captureId, stop, &result);
    return result;
}

unsigned etwStarts() noexcept { return traceStarts.load(); }
} // namespace bridge::capture
