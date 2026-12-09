#pragma once
#include <cstddef>
#include <string>
#include <string_view>
namespace history {
void StartLogger();
enum class LogKind {Finished,Activity,Warning,Failure,Diagnostic,Notice};
// The producer owns classification. Message wording never selects a destination.
void LogEvent(LogKind kind,const char* event,const std::string& detail);
void QueueDiagnostic(const char* message);
// Trusted, constructed callback/stall summaries only; written to the hook lane.
void QueueHookDiagnostic(const char* message) noexcept;
// Claims all reserved renderer diagnostics, including rejected/disabled input.
// False means an unrelated console message; never forwards raw renderer text.
bool QueueRendererDiagnostic(std::wstring_view message) noexcept;
// Trusted, constructed summaries only; renderer IPC must pass the field allowlist.
// Never pass bodies, URLs, headers, credentials or media to this function.
void QueueNetworkingDiagnostic(const char* message) noexcept;
bool WriteCappedLog(const std::wstring& path,const std::string& line);
// For early writers that read the cap before the process initializes settings.
bool WriteCappedLog(const std::wstring& path,const std::string& line,std::size_t max_bytes);
}
