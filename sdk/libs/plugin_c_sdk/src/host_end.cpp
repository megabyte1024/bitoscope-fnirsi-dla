/*
 * SPDX-License-Identifier: MIT
 */

#include "host_end.h"

#include <format>
#include <system_error>
#include <thread>
#include <utility>

#include "plugin_session.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <winternl.h>
#else
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace bitoscope::plugin_c_sdk {

namespace {

constexpr std::chrono::milliseconds kLookEvery{250};

#if defined(_WIN32)

bool tellsItsEnd(HANDLE input) { return GetFileType(input) == FILE_TYPE_PIPE; }

std::expected<HANDLE, std::string> ownHandleOf(HANDLE input) {
  HANDLE own = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), input, GetCurrentProcess(), &own, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
    return std::unexpected(std::format("DuplicateHandle failed (error {})", GetLastError()));
  }
  return own;
}

void closeHandle(HANDLE input) { CloseHandle(input); }

struct PipeLocalInformation {
  ULONG type;
  ULONG configuration;
  ULONG maximumInstances;
  ULONG currentInstances;
  ULONG inboundQuota;
  ULONG readDataAvailable;
  ULONG outboundQuota;
  ULONG writeQuotaAvailable;
  ULONG state;
  ULONG end;
};

constexpr int kFilePipeLocalInformation = 24;
constexpr ULONG kPipeClosingState = 4;

using QueryInformationFile = NTSTATUS(NTAPI*)(HANDLE, IO_STATUS_BLOCK*, void*, ULONG, int);

QueryInformationFile queryInformationFile() {
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll == nullptr) return nullptr;
  void* const address = reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryInformationFile"));
  return reinterpret_cast<QueryInformationFile>(address);
}

bool stateSaysClosed(HANDLE input, QueryInformationFile query) {
  if (query == nullptr) return false;
  IO_STATUS_BLOCK outcome{};
  PipeLocalInformation pipe{};
  const NTSTATUS answered = query(input, &outcome, &pipe, sizeof pipe, kFilePipeLocalInformation);
  return NT_SUCCESS(answered) && pipe.state == kPipeClosingState;
}

bool peekSaysClosed(HANDLE input) {
  if (PeekNamedPipe(input, nullptr, 0, nullptr, nullptr, nullptr)) return false;
  const DWORD error = GetLastError();
  return error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED;
}

void waitUntilGone(HANDLE input) {
  const QueryInformationFile query = queryInformationFile();
  while (!stateSaysClosed(input, query) && !peekSaysClosed(input)) std::this_thread::sleep_for(kLookEvery);
}

#else

bool tellsItsEnd([[maybe_unused]] int input) { return true; }

std::expected<int, std::string> ownHandleOf(int input) {
  const int own = ::fcntl(input, F_DUPFD_CLOEXEC, 3);
  if (own < 0) return std::unexpected(std::format("it cannot be duplicated: {}", std::strerror(errno)));
  return own;
}

void closeHandle(int input) { ::close(input); }

void waitUntilGone(int input) {
  constexpr short kOnlyHangUp = 0;
  constexpr int kForAsLongAsItTakes = -1;
  pollfd host{input, kOnlyHangUp, 0};
  while (::poll(&host, 1, kForAsLongAsItTakes) <= 0) std::this_thread::sleep_for(kLookEvery);
}

#endif

}

void endThisProcessWithoutCleanup(int exit) noexcept {
#if defined(_WIN32)
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exit));
#else
  ::_exit(exit);
#endif
}

void endThisProcess() noexcept { endThisProcessWithoutCleanup(kExitFailed); }

std::expected<void, std::string> endAfterHost(HostPipe input, std::chrono::milliseconds limit, std::function<void()> end) {
  if (!tellsItsEnd(input)) return {};
  const auto own = ownHandleOf(input);
  if (!own) return std::unexpected(own.error());
  try {
    std::thread([watched = *own, limit, end = std::move(end)] {
      waitUntilGone(watched);
      closeHandle(watched);
      std::this_thread::sleep_for(limit);
      end();
    }).detach();
  } catch (const std::system_error& error) {
    closeHandle(*own);
    return std::unexpected(std::format("system gives no thread to watch it: {}", error.what()));
  }
  return {};
}

}
