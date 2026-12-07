#pragma once
#include <string>

namespace history {
// Best-effort relocation of known logs and verified dump sessions.
bool MigrateLegacyDiagnostics(const std::wstring& library_root,const std::wstring& data_root,
                             const std::wstring& log_directory={});
// Call after the launcher readiness signal. All library I/O is on the worker.
void StartLegacyDiagnosticsMigration(const std::wstring& library_root,const std::wstring& data_root,
                                    const std::wstring& log_directory={}) noexcept;
}
