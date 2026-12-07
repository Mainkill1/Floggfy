#pragma once

static void RunPlaylistExportReviewTests(const fs::path& parent) {
    const auto previous_root=indexed_root;
    const auto root=parent/L"Export transaction review";fs::create_directories(root);indexed_root=root;
    PlaylistExportOptions options;options.root=root.native();options.layout=MusicLayout::Flat;
    const auto a="spotify:track:"+std::string(22,'A'),b="spotify:track:"+std::string(22,'B');
    Catalog first;first.spotify_uri=a;first.title=L"First";
    Catalog arriving;arriving.spotify_uri=b;arriving.title=L"Arriving";
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'Z');snapshot.name=L"Transaction";
    snapshot.tracks={first,arriving};
    Flac(root/L"First.flac",a);
    PlaylistExportResult result;PlaylistDetails details;std::wstring error;
    assert(WritePlaylistExport(snapshot,options,result,error));
    const auto path=fs::path(result.path),db_path=MarkedCatalogPath(current_settings.data_root,root.native());
    const auto original=Read(path);
    auto replacement=snapshot;replacement.uri="spotify:playlist:"+std::string(22,'Y');replacement.tracks={arriving};
    {
        // A shared reader allows BEGIN IMMEDIATE and row writes, then blocks COMMIT.
        auto reader=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(reader);
        assert(sqlite3_exec(reader.get(),"BEGIN;SELECT * FROM playlist_details",nullptr,nullptr,nullptr)==SQLITE_OK);
        assert(!WritePlaylistExport(replacement,options,result,error));
        assert(Read(path)==original);
        assert(sqlite3_exec(reader.get(),"ROLLBACK",nullptr,nullptr,nullptr)==SQLITE_OK);
    }
    assert(ReadPlaylistDetails(options.root,snapshot.uri,details,error)&&details.saved&&details.local==1);
    assert(!ReadPlaylistDetails(options.root,replacement.uri,details,error));
    for(const auto& entry:fs::directory_iterator(path.parent_path()))assert(entry.path().extension()==L".m3u8");
    {
        // A failed first export must leave neither a file nor a registered owner.
        replacement.name=L"First failure";
        auto reader=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(reader);
        assert(sqlite3_exec(reader.get(),"BEGIN;SELECT * FROM playlist_details",nullptr,nullptr,nullptr)==SQLITE_OK);
        assert(!WritePlaylistExport(replacement,options,result,error));
        assert(!fs::exists(result.path));
    }
    // The same rollback rule applies when inserting a newly saved member.
    Flac(root/L"Arriving.flac",b);
    {
        auto reader=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(reader);
        assert(sqlite3_exec(reader.get(),"BEGIN;SELECT * FROM playlist_details",nullptr,nullptr,nullptr)==SQLITE_OK);
        assert(!UpdateSavedPlaylistTrack(options.root,snapshot.uri,(root/L"Arriving.flac").native(),arriving,details,error));
        assert(Read(path)==original);
    }
    assert(ReadPlaylistDetails(options.root,snapshot.uri,details,error)&&details.local==1);
    assert(UpdateSavedPlaylistTrack(options.root,snapshot.uri,(root/L"Arriving.flac").native(),arriving,details,error));
    assert(Read(path).find("#FLOGGFY-URI:"+b)!=std::string::npos);
    // A save after path resolution, but before first registration, must either
    // update the file or remain retryable once the registration commits.
    const auto arriving_bytes=Read(root/L"Arriving.flac");
    fs::remove(root/L"Arriving.flac");
    snapshot.uri="spotify:playlist:"+std::string(22,'W');snapshot.name=L"Registration";
    struct SaveDuringExport {
        PlaylistExportOptions options;Catalog track;fs::path path;std::string bytes;bool notified=false;
    } save{options,arriving,root/L"Arriving.flac",arriving_bytes};
    playlist_stage_context=&save;
    playlist_stage_hook=[](void* value) {
        auto& save=*static_cast<SaveDuringExport*>(value);Write(save.path,save.bytes);
        std::wstring error;
        save.notified=RefreshSavedPlaylistsForTrack(save.options.root,save.path.native(),save.track,error);
    };
    assert(WritePlaylistExport(snapshot,options,result,error)&&!playlist_stage_hook);
    assert(ReadPlaylistDetails(options.root,snapshot.uri,details,error));
    const bool in_file=Read(result.path).find("#FLOGGFY-URI:"+b)!=std::string::npos;
    assert(details.local==(in_file?2u:1u));
    assert(!save.notified||in_file);
    if(!save.notified)assert(RefreshSavedPlaylistsForTrack(options.root,save.path.native(),arriving,error));
    assert(Read(result.path).find("#FLOGGFY-URI:"+b)!=std::string::npos);
    // Playback may have cached a legacy playlist before its file is rebuilt.
    auto legacy=snapshot;legacy.uri="spotify:playlist:"+std::string(22,'L');legacy.name=L"Cached legacy";
    assert(UpdatePlaylistDetails(legacy,options,details,error)&&!details.saved);
    const auto legacy_path=root/L"PlayLists"/L"Legacy.m3u8";
    Write(legacy_path,"#EXTM3U\n#FLOGGFY-PLAYLIST:"+legacy.uri+"\n#PLAYLIST:Legacy export\n#FLOGGFY-URI:"+a+"\nold.flac\n");
    PlaylistRefreshResult refresh;
    assert(RefreshPlaylistExports(options.root,refresh,error));
    assert(ReadPlaylistDetails(options.root,legacy.uri,details,error)&&details.saved&&details.path==legacy_path.native());
    assert(details.total==1&&details.local==1);
    indexed_root=previous_root;
}
