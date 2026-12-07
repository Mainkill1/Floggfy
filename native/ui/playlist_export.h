#pragma once
#include "../media/library_layout.h"
#include <unordered_set>
#include "playlist_options.h"

namespace history {
struct PlaylistSnapshot {
    std::string uri;
    std::wstring name;
    std::vector<Catalog> tracks;
    std::unordered_set<size_t> unavailable;
    std::wstring revision; // Opaque revision attached to the contents by Spotify.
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
struct PlaylistDetails {
    std::string uri;
    std::wstring name,path,saved_utc;
    size_t total=0,local=0,unavailable=0;
    bool saved=false;
};
// Worker-only SQLite reads and library refreshes; Update never writes an M3U8.
bool ReadPlaylistDetails(const std::wstring& root,const std::string& uri,
                         PlaylistDetails&,std::wstring& error);
bool UpdatePlaylistDetails(const PlaylistSnapshot&,const PlaylistExportOptions&,
                           PlaylistDetails&,std::wstring& error,
                           PlaylistExportPermit permit=nullptr,void* context=nullptr);
// Worker-only: update existing saved playlists containing this verified recording.
// Membership comes from SQLite; no library or playlist-folder scan is needed.
bool RefreshSavedPlaylistsForTrack(const std::wstring& root,const std::wstring& audio_path,
                                  const Catalog& track,std::wstring& error,
                                  PlaylistExportPermit permit=nullptr,void* context=nullptr);
struct PlaylistRefreshResult {size_t inspected=0,updated=0,failed=0;};
// Refresh URI-marked generated playlists after a complete catalog rebuild.
// Preserves labels/comments and unresolved paths; audio is only read.
bool RefreshPlaylistExports(const std::wstring& root,PlaylistRefreshResult&,std::wstring& error,
                            PlaylistExportPermit permit=nullptr,void* context=nullptr);
}
