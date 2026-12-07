#pragma once
#include <cstring>

static void (*playlist_commit_hook)(void*)=nullptr;
static void* playlist_commit_context=nullptr;
static void (*playlist_begin_hook)(void*)=nullptr;
static void* playlist_begin_context=nullptr;
static bool count_playlist_database_opens=false;
static unsigned playlist_database_opens=0;
static int PlaylistReviewTrace(unsigned event,void*,void* statement,void*) {
    if(event==SQLITE_TRACE_STMT&&playlist_begin_hook&&
       std::strcmp(sqlite3_sql(static_cast<sqlite3_stmt*>(statement)),"BEGIN IMMEDIATE")==0) {
        const auto hook=playlist_begin_hook;playlist_begin_hook=nullptr;hook(playlist_begin_context);
    }
    if(event==SQLITE_TRACE_PROFILE&&playlist_commit_hook&&
       std::strcmp(sqlite3_sql(static_cast<sqlite3_stmt*>(statement)),"COMMIT")==0) {
        const auto hook=playlist_commit_hook;playlist_commit_hook=nullptr;hook(playlist_commit_context);
    }
    return 0;
}
static int PlaylistReviewExtension(sqlite3* database,char**,const sqlite3_api_routines*) {
    if(count_playlist_database_opens)++playlist_database_opens;
    return sqlite3_trace_v2(database,SQLITE_TRACE_PROFILE|SQLITE_TRACE_STMT,PlaylistReviewTrace,nullptr);
}

static void RunCachedOnlyPlaylistSaveCostTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Cached-only save cost";fs::create_directories(root);indexed_root=root;
    Catalog track;track.spotify_uri="spotify:track:"+std::string(22,'N');track.title=L"Arriving";
    {
        PlaylistDatabase database;assert(database.Open(root)&&database.Begin());
        for(unsigned index=0;index<100;++index) {
            PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(19,'C')+std::to_string(100+index);
            snapshot.name=L"Cached";snapshot.tracks={track};
            assert(database.Store(snapshot,{{}}));
        }
        assert(database.Commit());
    }
    const auto audio=root/L"Arriving.flac";Flac(audio,track.spotify_uri);
    const auto extension=PlaylistReviewExtension;void (*entry)()=nullptr;
    static_assert(sizeof(entry)==sizeof(extension));std::memcpy(&entry,&extension,sizeof(entry));
    assert(sqlite3_auto_extension(entry)==SQLITE_OK);
    count_playlist_database_opens=true;playlist_database_opens=0;
    std::wstring error;const bool updated=RefreshSavedPlaylistsForTrack(root.native(),audio.native(),track,error);
    count_playlist_database_opens=false;
    assert(sqlite3_cancel_auto_extension(entry));
    assert(updated&&playlist_database_opens==1&&!fs::exists(root/L"PlayLists"));
    auto raw=sqlite::Open(MarkedCatalogPath(current_settings.data_root,root.native()).u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
    auto query=sqlite::Prepare(raw,"SELECT count(*) FROM playlist_details WHERE total=1 AND local=1");assert(query);
    sqlite::Execution row(query);assert(row.Step()==SQLITE_ROW&&row.Integer(0)==100);
    indexed_root=before;
}

static void RunPlaylistCorruptPathTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Invalid versus locked recording";fs::create_directories(root);indexed_root=root;
    const auto audio=root/L"Previously valid.flac";
    Catalog track;track.spotify_uri="spotify:track:"+std::string(22,'Z');track.title=L"Known";
    Flac(audio,track.spotify_uri);
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'Z');snapshot.name=L"Known";snapshot.tracks={track};
    PlaylistExportOptions options;options.root=root.native();PlaylistExportResult result;PlaylistDetails detail;
    MarkedRecording recording;std::string reason;std::wstring error;
    assert(WritePlaylistExport(snapshot,options,result,error));
    const auto lock=CreateFileW(WindowsPath(audio.native()).c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(lock!=INVALID_HANDLE_VALUE&&ReadMarkedRecordingStatus(audio.native(),recording,reason)==MarkedReadStatus::Unavailable);
    {PlaylistDatabase database;assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));}
    assert(ReadPlaylistDetails(options.root,snapshot.uri,detail,error)&&detail.local==1);
    CloseHandle(lock);
    for(const auto& bytes:{std::string{},std::string("garbage!")}) {
        {PlaylistDatabase database;assert(database.Open(root)&&database.Begin());
            assert(database.UpdateTrackPath(snapshot.uri,track.spotify_uri,audio)&&database.Commit());}
        Write(audio,bytes);
        assert(ReadMarkedRecordingStatus(audio.native(),recording,reason)==MarkedReadStatus::Invalid);
        {PlaylistDatabase database;assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));}
        assert(ReadPlaylistDetails(options.root,snapshot.uri,detail,error)&&detail.local==0);
        auto raw=sqlite::Open(MarkedCatalogPath(current_settings.data_root,root.native()).u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
        auto query=sqlite::Prepare(raw,"SELECT local_path FROM playlist_entries UNION ALL SELECT local_path FROM playlist_export_entries");assert(query);
        sqlite::Execution rows(query);assert(rows.Step()==SQLITE_ROW&&rows.Text(0).empty());
        assert(rows.Step()==SQLITE_ROW&&rows.Text(0).empty()&&rows.Step()==SQLITE_DONE);
    }
    assert(UpdatePlaylistDetails(snapshot,options,detail,error)&&detail.local==0);
    indexed_root=before;
}

static void RunPlaylistLiveRegistrationTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"First live registration";fs::create_directories(root);indexed_root=root;
    PlaylistExportOptions options;options.root=root.native();options.layout=MusicLayout::Flat;
    Catalog track;track.spotify_uri="spotify:track:"+std::string(22,'S');track.title=L"First";
    const auto template_path=root/L"Template.flac";Flac(template_path,track.spotify_uri);
    const auto bytes=Read(template_path);fs::remove(template_path);
    {PlaylistDatabase init;assert(init.Open(root));}
    struct Save {PlaylistExportOptions options;Catalog track;fs::path path;std::string bytes;bool notified=false;};
    Save save{options,track,root/L"First.flac",bytes,false};
    playlist_begin_context=&save;
    playlist_begin_hook=[](void* value) {
        auto& save=*static_cast<Save*>(value);Write(save.path,save.bytes);std::wstring error;
        save.notified=RefreshSavedPlaylistsForTrack(save.options.root,save.path.native(),save.track,error);
    };
    const auto extension=PlaylistReviewExtension;void (*entry)()=nullptr;
    static_assert(sizeof(entry)==sizeof(extension));std::memcpy(&entry,&extension,sizeof(entry));
    assert(sqlite3_auto_extension(entry)==SQLITE_OK);
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'S');snapshot.name=L"First live";snapshot.tracks={track};
    PlaylistDetails detail;std::wstring error;
    const bool updated=UpdatePlaylistDetails(snapshot,options,detail,error);
    assert(sqlite3_cancel_auto_extension(entry));
    assert(updated&&save.notified&&!playlist_begin_hook&&detail.total==1&&detail.local==1&&!detail.saved);
    indexed_root=before;
}

static void RunPlaylistLiveSaveTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Live save details";fs::create_directories(root);indexed_root=root;
    PlaylistExportOptions options;options.root=root.native();
    Catalog first;first.spotify_uri="spotify:track:"+std::string(22,'Q');first.title=L"First";
    Catalog second;second.spotify_uri="spotify:track:"+std::string(22,'R');second.title=L"Second";
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'Q');snapshot.name=L"Playing";snapshot.tracks={first};
    PlaylistDetails detail;std::wstring error;
    assert(UpdatePlaylistDetails(snapshot,options,detail,error)&&detail.local==0&&!detail.saved);
    const auto audio=root/L"First.flac";Flac(audio,first.spotify_uri);
    assert(RefreshSavedPlaylistsForTrack(options.root,audio.native(),first,error));
    assert(ReadPlaylistDetails(options.root,snapshot.uri,detail,error)&&detail.local==1&&!detail.saved);
    assert(!fs::exists(root/L"PlayLists"));
    snapshot.tracks.push_back(second);PlaylistExportResult result;
    assert(WritePlaylistExport(snapshot,options,result,error)&&result.local==1&&result.missing==1);
    const auto bytes=Read(result.path);const auto second_audio=root/L"Second.flac";Flac(second_audio,second.spotify_uri);
    const auto lock=CreateFileW(WindowsPath(result.path).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    assert(lock!=INVALID_HANDLE_VALUE);
    assert(!RefreshSavedPlaylistsForTrack(options.root,second_audio.native(),second,error));
    assert(ReadPlaylistDetails(options.root,snapshot.uri,detail,error)&&detail.local==2&&Read(result.path)==bytes);
    CloseHandle(lock);
    // Live counts can commit while the frozen snapshot remains tied to its file.
    {
        auto raw=sqlite::Open(MarkedCatalogPath(current_settings.data_root,root.native()).u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
        auto query=sqlite::Prepare(raw,"SELECT local_path FROM playlist_export_entries WHERE position=1");assert(query);
        sqlite::Execution row(query);assert(row.Step()==SQLITE_ROW&&row.Text(0).empty());
    }
    assert(RefreshSavedPlaylistsForTrack(options.root,second_audio.native(),second,error));
    assert(Read(result.path).find("#FLOGGFY-URI:"+second.spotify_uri)!=std::string::npos);
    indexed_root=before;
}

static void RunPlaylistRebuildOwnershipTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Rebuild ownership";fs::create_directories(root);indexed_root=root;
    PlaylistExportOptions options;options.root=root.native();
    const auto a="spotify:track:"+std::string(22,'A'),b="spotify:track:"+std::string(22,'B');
    Catalog first;first.spotify_uri=a;first.title=L"First";
    Catalog second;second.spotify_uri=b;second.title=L"Second";
    Flac(root/L"First.flac",a);Flac(root/L"Second.flac",b);
    PlaylistSnapshot old;old.uri="spotify:playlist:"+std::string(22,'A');old.name=L"Mix";old.tracks={first};
    auto next=old;next.uri="spotify:playlist:"+std::string(22,'B');next.tracks={second};
    PlaylistExportResult initial;PlaylistDetails details;std::wstring error;
    assert(WritePlaylistExport(old,options,initial,error));
    struct ConcurrentExport {
        PlaylistSnapshot snapshot;PlaylistExportOptions options;
        bool count_refresh_finished=false,attempted=false,saved=false;
        std::string bytes;
    } update{next,options,false,false,false,{}};
    playlist_commit_context=&update;
    playlist_commit_hook=[](void* value) {
        static_cast<ConcurrentExport*>(value)->count_refresh_finished=true;
        observed_playlist_index_row=false;
    };
    const auto permit=[](void* value) {
        auto& update=*static_cast<ConcurrentExport*>(value);
        if(!update.count_refresh_finished||!observed_playlist_index_row||update.attempted)return true;
        update.attempted=true;
        PlaylistExportResult result;std::wstring error;
        update.saved=WritePlaylistExport(update.snapshot,update.options,result,error);
        if(update.saved)update.bytes=Read(result.path);
        return true;
    };
    // Let another export replace the cached file while the rebuild verifies
    // audio for legacy registration, after the count refresh has finished.
    const auto extension=PlaylistReviewExtension;
    void (*entry)()=nullptr;
    static_assert(sizeof(entry)==sizeof(extension));std::memcpy(&entry,&extension,sizeof(entry));
    assert(sqlite3_auto_extension(entry)==SQLITE_OK);
    PlaylistRefreshResult result;
    const bool rebuilt=RefreshPlaylistExports(options.root,result,error,permit,&update);
    assert(sqlite3_cancel_auto_extension(entry));
    assert(update.saved&&!playlist_commit_hook&&rebuilt&&Read(initial.path)==update.bytes);
    assert(ReadPlaylistDetails(options.root,next.uri,details,error)&&details.saved&&details.path==initial.path);
    assert(ReadPlaylistDetails(options.root,old.uri,details,error)&&!details.saved);
    indexed_root=before;
}

static void RunPlaylistRebuildReadFailureTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Playlist rebuild read failure";fs::create_directories(root);indexed_root=root;
    PlaylistExportOptions options;options.root=root.native();options.missing_tracks=PlaylistMissingTracks::LocalOnly;
    Catalog local;local.spotify_uri="spotify:track:"+std::string(22,'D');local.title=L"Local";
    Catalog missing;missing.spotify_uri="spotify:track:"+std::string(22,'E');missing.title=L"Missing";
    Flac(root/L"Local.flac",local.spotify_uri);
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'D');snapshot.name=L"Complete";
    snapshot.tracks={local,missing,local};snapshot.unavailable={1};
    PlaylistExportResult saved;std::wstring error;
    assert(WritePlaylistExport(snapshot,options,saved,error));
    const auto bytes=Read(saved.path);
    assert(Occurrences(bytes,"#FLOGGFY-URI:")==2);

    fail_details_read=true;
    PlaylistRefreshResult result;
    const auto rebuilt=RefreshPlaylistExports(options.root,result,error);
    assert(!fail_details_read&&Read(saved.path)==bytes);
    PlaylistDatabase database;std::vector<PlaylistStoredEntry> entries;
    assert(database.Open(root)&&database.ReadEntries(snapshot.uri,entries));
    assert(entries.size()==3&&entries[0].uri==local.spotify_uri&&entries[1].uri==missing.spotify_uri&&
           entries[1].unavailable&&entries[2].uri==local.spotify_uri);
    assert(!rebuilt&&!error.empty());
    assert(RefreshPlaylistExports(options.root,result,error));
    indexed_root=before;
}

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
        const auto publications=playlist_publications;
        assert(!WritePlaylistExport(replacement,options,result,error));
        assert(playlist_publications>publications&&Read(path)==original);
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
    legacy.unavailable.insert(1);
    assert(UpdatePlaylistDetails(legacy,options,details,error)&&!details.saved&&details.total==2&&details.local==2);
    const auto legacy_path=root/L"PlayLists"/L"Legacy.m3u8";
    Write(legacy_path,"#EXTM3U\n#FLOGGFY-PLAYLIST:"+legacy.uri+
        "\n#FLOGGFY-SAVED:2021-02-03T04:05:06Z\n#PLAYLIST:Legacy export\n#FLOGGFY-URI:"+a+"\nold.flac\n");
    PlaylistRefreshResult refresh;
    assert(RefreshPlaylistExports(options.root,refresh,error));
    assert(ReadPlaylistDetails(options.root,legacy.uri,details,error)&&details.saved&&details.path==legacy_path.native());
    assert(details.total==2&&details.local==2&&details.unavailable==1&&details.name==legacy.name&&
           details.saved_utc==L"2021-02-03T04:05:06Z");
    {PlaylistDatabase database;std::vector<PlaylistStoredEntry> entries;
        assert(database.Open(root)&&database.ReadEntries(legacy.uri,entries)&&entries.size()==1&&entries[0].uri==a);}
    // A file-only legacy import carries incomplete live evidence. The first
    // complete playback observation can seed its live membership and counts.
    auto legacy_only=legacy;legacy_only.uri="spotify:playlist:"+std::string(22,'O');
    const auto legacy_only_path=root/L"PlayLists"/L"Legacy-only.m3u8";
    Write(legacy_only_path,"#EXTM3U\n#FLOGGFY-PLAYLIST:"+legacy_only.uri+"\n#FLOGGFY-URI:"+a+"\nold.flac\n");
    assert(RefreshPlaylistExports(options.root,refresh,error));
    assert(ReadPlaylistDetails(options.root,legacy_only.uri,details,error)&&details.saved&&details.total==1);
    assert(UpdatePlaylistDetails(legacy_only,options,details,error)&&details.saved&&details.total==2&&details.unavailable==1);
    {PlaylistDatabase database;std::vector<PlaylistStoredEntry> entries;
        assert(database.Open(root)&&database.ReadEntries(legacy_only.uri,entries)&&entries.size()==1&&entries[0].uri==a);}
    RunPlaylistRebuildOwnershipTest(parent);
    RunPlaylistRebuildReadFailureTest(parent);
    RunPlaylistLiveSaveTest(parent);
    RunPlaylistLiveRegistrationTest(parent);
    RunPlaylistCorruptPathTest(parent);
    RunCachedOnlyPlaylistSaveCostTest(parent);
    indexed_root=previous_root;
}
