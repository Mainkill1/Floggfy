#pragma once
#include "../media/library_layout.h"
#include <string_view>
#include <unordered_set>
#include "playlist_options.h"

namespace history {
struct PlaylistSnapshot {
    std::string uri;
    std::wstring name;
    std::vector<Catalog> tracks;
    std::unordered_set<size_t> unavailable;
};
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
struct PlaylistExportOptions {
    std::wstring root,extension=L".flac",path_template;
    MusicLayout layout=MusicLayout::Organized;
    bool music_folder=false,track_numbers=false;
    PlaylistMissingTracks missing_tracks=PlaylistMissingTracks::LocalOnly;
    bool include_unavailable=false;
};
struct PlaylistExportResult {
    std::wstring path;
    size_t local=0,missing=0,unavailable=0;
};
// Disk work belongs to a worker. Audio files and metadata are read only.
using PlaylistExportPermit=bool(*)(void*);
bool WritePlaylistExport(const PlaylistSnapshot&,const PlaylistExportOptions&,
                        PlaylistExportResult&,std::wstring& error,
                        PlaylistExportPermit permit=nullptr,void* context=nullptr);
struct PlaylistRefreshResult {size_t inspected=0,updated=0,failed=0;};
// Refresh URI-marked generated playlists after a complete catalog rebuild.
// Preserves labels/comments and unresolved paths; audio is only read.
bool RefreshPlaylistExports(const std::wstring& root,PlaylistRefreshResult&,std::wstring& error,
                            PlaylistExportPermit permit=nullptr,void* context=nullptr);
}
