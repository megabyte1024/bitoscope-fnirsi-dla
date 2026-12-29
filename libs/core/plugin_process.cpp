/*
 * SPDX-License-Identifier: MIT
 */

#include "plugin_process.h"
#include "path_text.h"
#include "wait_guard.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/resource.h>
#endif

extern char** environ;
#endif

namespace bitoscope::host {

using display_text::pathText;

StderrLines::StderrLines(std::string prefix, StderrLineFn sink) : prefix_(std::move(prefix)), sink_(std::move(sink)) {}

void StderrLines::feed(std::span<const uint8_t> bytes) {
  for (uint8_t byte : bytes) {
    if (byte == '\n') {
      if (!line_.empty() && line_.back() == '\r') line_.pop_back();
      emit();
      continue;
    }
    line_.push_back(static_cast<char>(byte));
    if (line_.size() >= kMaxLineBytes) emit();
  }
}

void StderrLines::finish() {
  if (line_.empty()) return;
  if (line_.back() == '\r') line_.pop_back();
  emit();
}

void StderrLines::emit() {
  if (sink_) sink_(std::format("{}: {}", prefix_, line_));
  line_.clear();
}

namespace {

void placeStderrThread(const cpu::WorkPlacement& placement, const std::string& prefix, const StderrLineFn& sink) {
  if (placement.asksNothing()) return;
  if (auto placed = cpu::applyToThisThread(placement); !placed && sink) {
    sink(std::format("{}: stderr thread: {}", prefix, placed.error()));
  }
}

WriteError notReadInTime(bool cut) {
  return cut ? WriteError{WriteFailure::Cut, "plugin stopped reading its stdin in middle of message"}
             : WriteError{WriteFailure::TimedOut, "plugin does not read its stdin"};
}

WriteError inputClosed(std::size_t written) {
  return WriteError{written == 0 ? WriteFailure::Failed : WriteFailure::Cut, "plugin's stdin is closed"};
}

class KillLimit {
 public:
  void startOnce() {
    Deadline notStarted = Deadline::max();
    until_.compare_exchange_strong(notStarted, std::chrono::steady_clock::now() + kKilledProgramIsGoneAfter);
  }
  bool started() const { return until_.load() != Deadline::max(); }
  std::chrono::milliseconds left() const {
    return std::chrono::ceil<std::chrono::milliseconds>(until_.load() - std::chrono::steady_clock::now());
  }

 private:
  static constexpr std::chrono::milliseconds kKilledProgramIsGoneAfter{5000};

  std::atomic<Deadline> until_{Deadline::max()};
};

}

#if defined(_WIN32)

namespace {

constexpr DWORD kLargestEventWriteBytes = 32 * 1024;
constexpr DWORD kPluginOutputPipeBytes = 32 * kLargestEventWriteBytes;
constexpr DWORD kPluginInputPipeBytes = 64 * 1024;
constexpr DWORD kPluginErrorPipeBytes = 4 * 1024;

std::string windowsError(DWORD error) {
  char* text = nullptr;
  const DWORD length = FormatMessageA(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error,
      MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), reinterpret_cast<char*>(&text), 0, nullptr);
  std::string out = std::format("error {}", error);
  if (length != 0 && text != nullptr) {
    std::string message(text, length);
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == ' ' ||
                                message.back() == '.')) {
      message.pop_back();
    }
    out += std::format(" ({})", message);
  }
  if (text != nullptr) LocalFree(text);
  return out;
}

std::wstring widen(std::string_view utf8) {
  if (utf8.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), size);
  return out;
}

std::wstring quoted(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
  std::wstring out = L"\"";
  for (auto it = arg.begin();; ++it) {
    size_t backslashes = 0;
    while (it != arg.end() && *it == L'\\') {
      ++it;
      ++backslashes;
    }
    if (it == arg.end()) {
      out.append(backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
    } else {
      out.append(backslashes, L'\\');
    }
    out.push_back(*it);
  }
  out.push_back(L'"');
  return out;
}

class Handle {
 public:
  Handle() = default;
  explicit Handle(HANDLE handle) : handle_(handle) {}
  ~Handle() { reset(); }
  Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  Handle& operator=(Handle&& other) noexcept {
    if (this != &other) {
      reset();
      handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
  }
  HANDLE get() const { return handle_; }
  void reset() {
    if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    handle_ = nullptr;
  }

 private:
  HANDLE handle_ = nullptr;
};

class PipeSource final : public ipc::ByteSource {
 public:
  PipeSource(Handle handle, Handle arrived, Handle end)
      : handle_(std::move(handle)), arrived_(std::move(arrived)), end_(std::move(end)) {}

  std::expected<std::size_t, std::string> read(std::span<uint8_t> into) override {
    if (leftAfterEnd_ == 0) return std::size_t{0};
    const bool beginsAfterEnd = WaitForSingleObject(end_.get(), 0) == WAIT_OBJECT_0;
    const DWORD want = into.size() > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(into.size());
    OVERLAPPED io{};
    io.hEvent = arrived_.get();
    DWORD got = 0;
    bool ok = ReadFile(handle_.get(), into.data(), want, nullptr, &io) != FALSE;
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (ok || error == ERROR_IO_PENDING) {
      if (!ok && !arrivesBeforeEnd()) CancelIoEx(handle_.get(), &io);
      ok = GetOverlappedResult(handle_.get(), &io, &got, TRUE) != FALSE;
      error = ok ? ERROR_SUCCESS : GetLastError();
    }
    if (!ok) {
      if (error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF || error == ERROR_OPERATION_ABORTED) {
        return std::size_t{0};
      }
      return std::unexpected(std::format("reading plugin's stdout failed: {}", windowsError(error)));
    }
    if (beginsAfterEnd) leftAfterEnd_ -= (std::min)(leftAfterEnd_, got);
    return static_cast<std::size_t>(got);
  }

  void waitForNothingMore() { SetEvent(end_.get()); }

 private:
  bool arrivesBeforeEnd() const {
    const std::array either{arrived_.get(), end_.get()};
    return WaitForMultipleObjects(static_cast<DWORD>(either.size()), either.data(), FALSE, INFINITE) == WAIT_OBJECT_0;
  }

  Handle handle_;
  Handle arrived_;
  Handle end_;
  DWORD leftAfterEnd_ = kPluginOutputPipeBytes;
};

class PipeSink {
 public:
  PipeSink(Handle handle, Handle written) : handle_(std::move(handle)), written_(std::move(written)) {}
  ~PipeSink() {
    closed_.store(true);
    std::lock_guard lock(mutex_);
    handle_.reset();
  }

  std::expected<void, WriteError> write(std::span<const uint8_t> bytes, Deadline until) {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (!lock.try_lock_until(until)) return std::unexpected(notReadInTime(false));
    std::size_t done = 0;
    while (done < bytes.size()) {
      if (closed_.load()) return std::unexpected(inputClosed(done));
      const std::size_t left = bytes.size() - done;
      const DWORD piece = left > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(left);
      OVERLAPPED io{};
      io.hEvent = written_.get();
      DWORD wrote = 0;
      bool ok = WriteFile(handle_.get(), bytes.data() + done, piece, nullptr, &io) != FALSE;
      DWORD error = ok ? ERROR_SUCCESS : GetLastError();
      if (ok || error == ERROR_IO_PENDING) {
        if (!ok && WaitForSingleObject(io.hEvent, millisecondsUntil(until)) != WAIT_OBJECT_0) CancelIoEx(handle_.get(), &io);
        constexpr BOOL untilSystemLetsGoOfIoAndBytes = TRUE;
        ok = GetOverlappedResult(handle_.get(), &io, &wrote, untilSystemLetsGoOfIoAndBytes) != FALSE;
        error = ok ? ERROR_SUCCESS : GetLastError();
      }
      if (ok) {
        done += wrote;
        continue;
      }
      if (closed_.load()) return std::unexpected(inputClosed(done));
      if (error == ERROR_OPERATION_ABORTED) {
        closed_.store(true);
        return std::unexpected(notReadInTime(true));
      }
      return std::unexpected(WriteError{WriteFailure::Failed, std::format("writing plugin's stdin failed: {}",
                                                                          windowsError(error))});
    }
    return {};
  }

  void close() {
    if (!closed_.exchange(true)) CancelIoEx(handle_.get(), nullptr);
    std::unique_lock lock(mutex_, std::defer_lock);
    if (lock.try_lock_for(std::chrono::milliseconds(200))) handle_.reset();
  }

 private:
  static DWORD millisecondsUntil(Deadline until) {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
    return static_cast<DWORD>((std::max<int64_t>)(0, (std::min<int64_t>)(left, 0x7FFFFFFE)));
  }

  std::timed_mutex mutex_;
  std::atomic<bool> closed_{false};
  Handle handle_;
  Handle written_;
};

struct Pipe {
  Handle host;
  Handle plugin;
};

enum class Flow { ToPlugin, FromPlugin };

std::expected<Pipe, DWORD> makeOverlappedPipe(Flow flow, DWORD bytes) {
  static std::atomic<uint64_t> made{0};
  const std::wstring name =
      std::format(L"\\\\.\\pipe\\bitoscope-{}-{}", GetCurrentProcessId(), made.fetch_add(1));
  const bool toPlugin = flow == Flow::ToPlugin;
  Pipe pipe;
  pipe.host = Handle(CreateNamedPipeW(
      name.c_str(),
      (toPlugin ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, toPlugin ? bytes : 0, toPlugin ? 0 : bytes, 0, nullptr));
  if (pipe.host.get() == INVALID_HANDLE_VALUE) return std::unexpected(GetLastError());
  pipe.plugin = Handle(CreateFileW(name.c_str(), toPlugin ? GENERIC_READ : GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                                   nullptr));
  if (pipe.plugin.get() == INVALID_HANDLE_VALUE) return std::unexpected(GetLastError());
  return pipe;
}

struct SourcePipe {
  std::unique_ptr<PipeSource> host;
  Handle plugin;
};

std::expected<SourcePipe, DWORD> makeSourcePipe(DWORD bytes) {
  auto pipe = makeOverlappedPipe(Flow::FromPlugin, bytes);
  if (!pipe) return std::unexpected(pipe.error());
  Handle arrived(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (arrived.get() == nullptr) return std::unexpected(GetLastError());
  Handle end(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (end.get() == nullptr) return std::unexpected(GetLastError());
  return SourcePipe{std::make_unique<PipeSource>(std::move(pipe->host), std::move(arrived), std::move(end)),
                    std::move(pipe->plugin)};
}

std::expected<Handle, DWORD> makeJob(std::optional<uint64_t> memoryLimitBytes) {
  Handle job(CreateJobObjectW(nullptr, nullptr));
  if (job.get() == nullptr) return std::unexpected(GetLastError());
  if (memoryLimitBytes) {
    constexpr DWORD limited = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    static_assert((limited & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) == 0,
                  "plugin of a killed host must still let go of its device");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = limited;
    limits.ProcessMemoryLimit = static_cast<SIZE_T>(*memoryLimitBytes);
    if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
      return std::unexpected(GetLastError());
    }
  }
  return job;
}

}

struct PluginProcess::Native {
  std::string name;
  Handle job;
  Handle process;
  DWORD pid = 0;
  std::unique_ptr<PipeSource> out;
  std::unique_ptr<PipeSink> in;
  std::unique_ptr<PipeSource> err;
  std::thread errThread;
  std::mutex exitMutex;
  std::optional<int> exitCode;
  KillLimit killLimit;

  void endReading() {
    out->waitForNothingMore();
    err->waitForNothingMore();
  }
};

std::expected<std::unique_ptr<PluginProcess>, std::string> PluginProcess::start(PluginProcessOptions options) {
  wait_guard::mayWait("PluginProcess::start");
  auto native = std::make_unique<Native>();
  native->name = options.name.empty() ? pathText(options.executable.stem()) : options.name;
  const std::string what = std::format("cannot start plugin {}", pathText(options.executable));
  const auto affinity = cpu::hardwareThreadMask(options.placement.hardware_threads);
  if (!affinity) return std::unexpected(std::format("{}: {}", what, affinity.error()));

  auto in = makeOverlappedPipe(Flow::ToPlugin, kPluginInputPipeBytes);
  if (!in) return std::unexpected(std::format("{}: CreateNamedPipe failed: {}", what, windowsError(in.error())));
  Handle inRead = std::move(in->plugin);
  Handle inWritten(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (inWritten.get() == nullptr) return std::unexpected(std::format("{}: CreateEvent failed: {}", what,
                                                                     windowsError(GetLastError())));
  auto job = makeJob(options.memoryLimitBytes);
  if (!job) return std::unexpected(std::format("{}: job object could not be made: {}", what,
                                               windowsError(job.error())));
  auto out = makeSourcePipe(kPluginOutputPipeBytes);
  if (!out) return std::unexpected(std::format("{}: output pipe could not be made: {}", what, windowsError(out.error())));
  auto err = makeSourcePipe(kPluginErrorPipeBytes);
  if (!err) return std::unexpected(std::format("{}: error pipe could not be made: {}", what, windowsError(err.error())));
  Handle outWrite = std::move(out->plugin);
  Handle errWrite = std::move(err->plugin);
  for (HANDLE child : {inRead.get(), outWrite.get(), errWrite.get()}) {
    if (!SetHandleInformation(child, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
      return std::unexpected(std::format("{}: SetHandleInformation failed: {}", what, windowsError(GetLastError())));
    }
  }

  HANDLE inherited[3] = {inRead.get(), outWrite.get(), errWrite.get()};
  SIZE_T attributeBytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
  std::vector<uint8_t> attributeStorage(attributeBytes);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes)) {
    return std::unexpected(std::format("{}: InitializeProcThreadAttributeList failed: {}", what,
                                       windowsError(GetLastError())));
  }
  struct AttributeListGuard {
    LPPROC_THREAD_ATTRIBUTE_LIST list;
    ~AttributeListGuard() { DeleteProcThreadAttributeList(list); }
  } attributeGuard{attributes};
  if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited,
                                 nullptr, nullptr)) {
    return std::unexpected(std::format("{}: UpdateProcThreadAttribute failed: {}", what, windowsError(GetLastError())));
  }

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = inRead.get();
  startup.StartupInfo.hStdOutput = outWrite.get();
  startup.StartupInfo.hStdError = errWrite.get();
  startup.lpAttributeList = attributes;

  const std::wstring application = options.executable.wstring();
  std::wstring commandLine = quoted(application);
  for (const std::string& arg : options.arguments) commandLine += std::format(L" {}", quoted(widen(arg)));

  constexpr DWORD outOfReachOfCtrlCInHostsConsole = CREATE_NO_WINDOW;
  DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED |
                outOfReachOfCtrlCInHostsConsole;
  if (options.placement.below_normal_priority) flags |= BELOW_NORMAL_PRIORITY_CLASS;
  PROCESS_INFORMATION info{};
  const BOOL created = CreateProcessW(application.c_str(), commandLine.data(), nullptr, nullptr, TRUE, flags, nullptr,
                                      nullptr, &startup.StartupInfo, &info);
  const DWORD createError = created ? 0 : GetLastError();
  inRead.reset();
  outWrite.reset();
  errWrite.reset();
  if (!created) return std::unexpected(std::format("{}: {}", what, windowsError(createError)));
  Handle process(info.hProcess);
  Handle mainThread(info.hThread);
  std::optional<std::string> failure;
  if (!AssignProcessToJobObject(job->get(), process.get())) {
    failure = std::format("process could not be put into its job object: {}", windowsError(GetLastError()));
  } else if (*affinity != 0 && !SetProcessAffinityMask(process.get(), static_cast<DWORD_PTR>(*affinity))) {
    failure = std::format("process could not be placed on hardware threads {}: {}",
                          cpu::hardwareThreadList(options.placement.hardware_threads), windowsError(GetLastError()));
  } else if (ResumeThread(mainThread.get()) == static_cast<DWORD>(-1)) {
    failure = std::format("process could not be let run: {}", windowsError(GetLastError()));
  }
  if (failure) {
    TerminateProcess(process.get(), 1);
    WaitForSingleObject(process.get(), 5000);
    return std::unexpected(std::format("{}: {}", what, *failure));
  }

  native->job = std::move(*job);
  native->process = std::move(process);
  native->pid = info.dwProcessId;
  native->out = std::move(out->host);
  native->in = std::make_unique<PipeSink>(std::move(in->host), std::move(inWritten));
  native->err = std::move(err->host);
  Native* raw = native.get();
  native->errThread = std::thread([raw, prefix = native->name, sink = std::move(options.onStderrLine),
                                   placement = std::move(options.placement)] {
    placeStderrThread(placement, prefix, sink);
    StderrLines lines(prefix, sink);
    uint8_t buffer[4096];
    for (auto got = raw->err->read(buffer); got && *got > 0; got = raw->err->read(buffer)) {
      lines.feed(std::span<const uint8_t>(buffer).first(*got));
    }
    lines.finish();
  });
  return std::unique_ptr<PluginProcess>(new PluginProcess(std::move(native)));
}

std::optional<int> PluginProcess::waitForExit(std::chrono::milliseconds wait) {
  if (wait > std::chrono::milliseconds::zero() && !exitSeen()) wait_guard::mayWait("PluginProcess::waitForExit");
  const DWORD ms = static_cast<DWORD>((std::max<int64_t>)(0, (std::min<int64_t>)(wait.count(), 0x7FFFFFFE)));
  if (WaitForSingleObject(native_->process.get(), ms) != WAIT_OBJECT_0) return std::nullopt;
  std::lock_guard lock(native_->exitMutex);
  return lookForEnd(lock);
}

std::optional<int> PluginProcess::lookForEnd([[maybe_unused]] const std::lock_guard<std::mutex>& holding) {
  if (native_->exitCode) return native_->exitCode;
  DWORD code = 0;
  if (WaitForSingleObject(native_->process.get(), 0) != WAIT_OBJECT_0 ||
      !GetExitCodeProcess(native_->process.get(), &code)) {
    return std::nullopt;
  }
  TerminateJobObject(native_->job.get(), 1);
  native_->exitCode = static_cast<int>(code);
  native_->endReading();
  return native_->exitCode;
}

void PluginProcess::kill() {
  {
    std::lock_guard lock(native_->exitMutex);
    if (lookForEnd(lock)) return;
    TerminateJobObject(native_->job.get(), 1);
    native_->endReading();
    native_->killLimit.startOnce();
  }
  (void)waitForExit(native_->killLimit.left());
}

uint64_t PluginProcess::processId() const { return native_->pid; }

#else

namespace {

std::string posixError(const char* what, int error) { return std::format("{}: {}", what, std::strerror(error)); }

bool makePipe(int fds[2]) {
#if defined(__linux__)
  return ::pipe2(fds, O_CLOEXEC) == 0;
#else
  if (::pipe(fds) != 0) return false;
  ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return true;
#endif
}

#if defined(__linux__)
std::expected<void, std::string> limitMemory(pid_t pid, uint64_t bytes) {
  rlimit before{};
  if (::prlimit(pid, RLIMIT_DATA, nullptr, &before) != 0) return std::unexpected(posixError("prlimit", errno));
  const rlim_t most = (std::min)(static_cast<rlim_t>(bytes), before.rlim_max);
  const rlimit limit{most, most};
  if (::prlimit(pid, RLIMIT_DATA, &limit, nullptr) != 0) return std::unexpected(posixError("prlimit", errno));
  return {};
}
#endif

constexpr std::chrono::milliseconds kLookSlice{100};

int pollMilliseconds(Deadline until) {
  const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
  return static_cast<int>(std::clamp(left, std::chrono::milliseconds(0), kLookSlice).count());
}

class FdReader {
 public:
  explicit FdReader(int fd) : fd_(fd) {}
  ~FdReader() { ::close(fd_); }
  FdReader(const FdReader&) = delete;
  FdReader& operator=(const FdReader&) = delete;

  std::expected<std::size_t, int> read(std::span<uint8_t> into) {
    for (;;) {
      const Deadline end = end_.load();
      if (std::chrono::steady_clock::now() >= end) return std::size_t{0};
      pollfd p{fd_, POLLIN, 0};
      const int ready = ::poll(&p, 1, pollMilliseconds(end));
      if (ready > 0) {
        const ssize_t got = ::read(fd_, into.data(), into.size());
        if (got >= 0) return static_cast<std::size_t>(got);
      }
      if (ready != 0 && errno != EINTR) return std::unexpected(errno);
    }
  }

  void endAfter(std::chrono::milliseconds patience) { end_.store(std::chrono::steady_clock::now() + patience); }

 private:
  int fd_;
  std::atomic<Deadline> end_{Deadline::max()};
};

class FdSource final : public ipc::ByteSource {
 public:
  explicit FdSource(int fd) : reader_(fd) {}
  std::expected<std::size_t, std::string> read(std::span<uint8_t> into) override {
    return reader_.read(into).transform_error(
        [](int error) { return posixError("reading plugin's stdout failed", error); });
  }
  void endAfter(std::chrono::milliseconds patience) { reader_.endAfter(patience); }

 private:
  FdReader reader_;
};

class FdSink {
 public:
  explicit FdSink(int fd) : fd_(fd) { ::fcntl(fd_, F_SETFL, ::fcntl(fd_, F_GETFL) | O_NONBLOCK); }
  ~FdSink() { close(); }
  FdSink(const FdSink&) = delete;
  FdSink& operator=(const FdSink&) = delete;

  std::expected<void, WriteError> write(std::span<const uint8_t> bytes, Deadline until) {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (!lock.try_lock_until(until)) return std::unexpected(notReadInTime(false));
    std::size_t done = 0;
    while (done < bytes.size()) {
      if (closed_.load()) return std::unexpected(inputClosed(done));
      const ssize_t wrote = ::write(fd_, bytes.data() + done, bytes.size() - done);
      if (wrote >= 0) {
        done += static_cast<std::size_t>(wrote);
        continue;
      }
      if (errno == EINTR) continue;
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        return std::unexpected(WriteError{WriteFailure::Failed, posixError("writing plugin's stdin failed", errno)});
      }
      if (std::chrono::steady_clock::now() >= until) {
        const bool cut = done != 0;
        if (cut) closed_.store(true);
        return std::unexpected(notReadInTime(cut));
      }
      pollfd p{fd_, POLLOUT, 0};
      (void)::poll(&p, 1, pollMilliseconds(until));
    }
    return {};
  }

  void close() {
    closed_.store(true);
    std::lock_guard lock(mutex_);
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
  }

 private:
  std::timed_mutex mutex_;
  std::atomic<bool> closed_{false};
  int fd_;
};

}

struct PluginProcess::Native {
  std::string name;
  pid_t pid = -1;
  std::unique_ptr<FdSource> out;
  std::unique_ptr<FdSink> in;
  std::unique_ptr<FdReader> err;
  std::thread errThread;
  std::mutex exitMutex;
  std::optional<int> exitCode;
  KillLimit killLimit;
  bool reapedElsewhere = false;

  void endReading() {
    constexpr std::chrono::milliseconds kRestIsRead{500};
    out->endAfter(kRestIsRead);
    err->endAfter(kRestIsRead);
  }
};

std::expected<std::unique_ptr<PluginProcess>, std::string> PluginProcess::start(PluginProcessOptions options) {
  wait_guard::mayWait("PluginProcess::start");
  std::signal(SIGPIPE, SIG_IGN);
  auto native = std::make_unique<Native>();
  native->name = options.name.empty() ? pathText(options.executable.stem()) : options.name;
  const std::string what = std::format("cannot start plugin {}", pathText(options.executable));

  int in[2], out[2], err[2];
  if (!makePipe(in)) return std::unexpected(posixError(std::format("{}: pipe", what).c_str(), errno));
  if (!makePipe(out)) {
    ::close(in[0]), ::close(in[1]);
    return std::unexpected(posixError(std::format("{}: pipe", what).c_str(), errno));
  }
  if (!makePipe(err)) {
    ::close(in[0]), ::close(in[1]), ::close(out[0]), ::close(out[1]);
    return std::unexpected(posixError(std::format("{}: pipe", what).c_str(), errno));
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, in[0], 0);
  posix_spawn_file_actions_adddup2(&actions, out[1], 1);
  posix_spawn_file_actions_adddup2(&actions, err[1], 2);
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setpgroup(&attributes, 0);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);

  const std::string program = options.executable.string();
  std::vector<std::string> args{program};
  args.insert(args.end(), options.arguments.begin(), options.arguments.end());
  std::vector<char*> argv;
  for (std::string& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);

  pid_t pid = -1;
  int spawned = 0;
  std::optional<std::string> notPlaced;
  const auto spawn = [&] { spawned = posix_spawn(&pid, program.c_str(), &actions, &attributes, argv.data(), environ); };
  if (options.placement.asksNothing()) {
    spawn();
  } else {
    std::thread spawner([&] {
      if (auto placed = cpu::applyToThisThread(options.placement); !placed) {
        notPlaced = placed.error();
      } else {
        spawn();
      }
    });
    spawner.join();
  }
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  ::close(in[0]);
  ::close(out[1]);
  ::close(err[1]);
  if (notPlaced || spawned != 0) {
    ::close(in[1]), ::close(out[0]), ::close(err[0]);
    return std::unexpected(notPlaced ? std::format("{}: {}", what, *notPlaced) : posixError(what.c_str(), spawned));
  }
  native->pid = pid;
#if defined(__linux__)
  if (options.memoryLimitBytes) {
    if (auto limited = limitMemory(pid, *options.memoryLimitBytes); !limited) {
      ::kill(pid, SIGKILL);
      int status = 0;
      while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
      }
      ::close(in[1]), ::close(out[0]), ::close(err[0]);
      return std::unexpected(std::format("{}: its memory could not be limited: {}", what, limited.error()));
    }
  }
#endif
  native->out = std::make_unique<FdSource>(out[0]);
  native->in = std::make_unique<FdSink>(in[1]);
  native->err = std::make_unique<FdReader>(err[0]);
  Native* raw = native.get();
  native->errThread = std::thread([raw, prefix = native->name, sink = std::move(options.onStderrLine),
                                   placement = std::move(options.placement)] {
    placeStderrThread(placement, prefix, sink);
    StderrLines lines(prefix, sink);
    uint8_t buffer[4096];
    for (auto got = raw->err->read(buffer); got && *got > 0; got = raw->err->read(buffer)) {
      lines.feed(std::span<const uint8_t>(buffer).first(*got));
    }
    lines.finish();
  });
  return std::unique_ptr<PluginProcess>(new PluginProcess(std::move(native)));
}

namespace {

void killGroupOfUnreapedLeader(pid_t leader) { ::kill(-leader, SIGKILL); }

}

std::optional<int> PluginProcess::lookForEnd([[maybe_unused]] const std::lock_guard<std::mutex>& holding) {
  if (native_->exitCode) return native_->exitCode;
  siginfo_t ended{};
  if (::waitid(P_PID, static_cast<id_t>(native_->pid), &ended, WEXITED | WNOHANG | WNOWAIT) != 0) {
    native_->reapedElsewhere = native_->reapedElsewhere || errno == ECHILD;
    return std::nullopt;
  }
  if (ended.si_pid != native_->pid) return std::nullopt;
  killGroupOfUnreapedLeader(native_->pid);
  int status = 0;
  if (::waitpid(native_->pid, &status, 0) != native_->pid) return std::nullopt;
  native_->exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : kSignalExitBase + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
  native_->endReading();
  return native_->exitCode;
}

std::optional<int> PluginProcess::waitForExit(std::chrono::milliseconds wait) {
  if (wait > std::chrono::milliseconds::zero() && !exitSeen()) wait_guard::mayWait("PluginProcess::waitForExit");
  const auto deadline = std::chrono::steady_clock::now() + wait;
  for (;;) {
    {
      std::lock_guard lock(native_->exitMutex);
      const auto code = lookForEnd(lock);
      if (code || native_->reapedElsewhere) return code;
    }
    if (std::chrono::steady_clock::now() >= deadline) return std::nullopt;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void PluginProcess::kill() {
  {
    std::lock_guard lock(native_->exitMutex);
    if (lookForEnd(lock)) return;
    native_->endReading();
    if (native_->reapedElsewhere) return;
    ::kill(native_->pid, SIGKILL);
    native_->killLimit.startOnce();
  }
  (void)waitForExit(native_->killLimit.left());
}

uint64_t PluginProcess::processId() const { return static_cast<uint64_t>(native_->pid); }

#endif

PluginProcess::PluginProcess(std::unique_ptr<Native> native) : native_(std::move(native)) {}

PluginProcess::~PluginProcess() {
  shutdown(kShutdownGrace);
  native_->errThread.join();
}

void PluginProcess::closeInput() { native_->in->close(); }

bool PluginProcess::shutdown(std::chrono::milliseconds grace) {
  if (!exitSeen()) wait_guard::mayWait("PluginProcess::shutdown");
  closeInput();
  const bool ended = !waitForExit(native_->killLimit.started() ? std::chrono::milliseconds(0) : grace);
  if (ended) kill();
  return ended;
}

bool PluginProcess::exitSeen() const {
  std::lock_guard lock(native_->exitMutex);
  return native_->exitCode.has_value();
}

const std::string& PluginProcess::name() const { return native_->name; }
ipc::ByteSource& PluginProcess::fromPlugin() { return *native_->out; }
std::expected<void, WriteError> PluginProcess::write(std::span<const uint8_t> bytes, Deadline until) {
  return native_->in->write(bytes, until);
}

std::vector<std::filesystem::path> listPluginExecutables(const std::filesystem::path& directory) {
  std::vector<std::filesystem::path> found;
  std::error_code error;
  for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
    std::error_code statusError;
    if (!it->is_regular_file(statusError) || statusError) continue;
#if defined(_WIN32)
    std::string extension = pathText(it->path().extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    if (extension != ".exe") continue;
#else
    const auto mode = it->status(statusError).permissions();
    using std::filesystem::perms;
    if (statusError || (mode & (perms::owner_exec | perms::group_exec | perms::others_exec)) == perms::none) continue;
#endif
    found.push_back(it->path());
  }
  std::sort(found.begin(), found.end());
  return found;
}

}
