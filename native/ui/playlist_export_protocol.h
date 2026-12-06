#pragma once
#include "playlist_export.h"
#include <string_view>

namespace history {
enum class PlaylistMessage { Accepted, Complete, Rejected, Unrelated, Error };
class PlaylistExportAssembly {
    std::uint64_t request_;
    size_t expected_=0,bytes_=0;
    bool begun_=false,ended_=false;
public:
    PlaylistSnapshot snapshot;
    explicit PlaylistExportAssembly(std::uint64_t request):request_(request){}
    PlaylistMessage Accept(std::wstring_view message,std::wstring& error);
};
} // namespace history
