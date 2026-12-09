#pragma once
// Included after the Windows export fixture's filesystem/audio helpers.
static void RunPlaylistStoreOrderReviewTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Saved snapshot preservation";fs::create_directories(root);indexed_root=root;
    const auto a="spotify:track:"+std::string(22,'A'),b="spotify:track:"+std::string(22,'B'),c="spotify:track:"+std::string(22,'C');
    Catalog first;first.spotify_uri=a;first.title=L"First";
    Catalog arriving;arriving.spotify_uri=b;arriving.title=L"Arriving";
    Catalog last;last.spotify_uri=c;last.title=L"Last";
    Ogg(root/L"First.ogg",a);Ogg(root/L"Last.ogg",c);
    PlaylistSnapshot saved;saved.uri="spotify:playlist:"+std::string(22,'S');saved.name=L"Saved snapshot";
    saved.tracks={first,arriving,last,arriving};
    PlaylistExportOptions options;options.root=root.native();options.missing_tracks=PlaylistMissingTracks::LocalOnly;
    PlaylistExportResult result;PlaylistDetails detail;std::wstring error;
    assert(WritePlaylistExport(saved,options,result,error));const auto bytes=Read(result.path);
    auto live=saved;live.name=L"Live name";live.tracks={last,first};live.unavailable={0};
    assert(UpdatePlaylistDetails(live,options,detail,error));
    assert(detail.saved&&detail.name==live.name&&detail.total==2&&detail.local==2&&detail.unavailable==1);
    assert(Read(result.path)==bytes);
    {
        PlaylistDatabase database;std::vector<PlaylistStoredEntry> entries;
        assert(database.Open(root)&&database.ReadEntries(saved.uri,entries));
        assert(entries.size()==4&&entries[0].uri==a&&entries[1].uri==b&&entries[2].uri==c&&entries[3].uri==b);
    }
    Ogg(root/L"Arriving.ogg",b);
    assert(RefreshSavedPlaylistsForTrack(options.root,(root/L"Arriving.ogg").native(),arriving,error));
    const auto updated=Read(result.path);
    assert(Occurrences(updated,"#FLOGGFY-URI:"+b)==2);
    const auto first_at=updated.find("#FLOGGFY-URI:"+a),middle=updated.find("#FLOGGFY-URI:"+b),last_at=updated.find("#FLOGGFY-URI:"+c);
    assert(first_at<middle&&middle<last_at&&last_at<updated.rfind("#FLOGGFY-URI:"+b));
    // Explicit extraction replaces the durable exported snapshot.
    assert(WritePlaylistExport(live,options,result,error));
    {
        PlaylistDatabase database;std::vector<PlaylistStoredEntry> entries;
        assert(database.Open(root)&&database.ReadEntries(saved.uri,entries));
        assert(entries.size()==2&&entries[0].uri==c&&entries[1].uri==a);
    }
    indexed_root=before;
}

static void RunPlaylistStorePathReviewTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Verified count paths";fs::create_directories(root);indexed_root=root;
    const auto a="spotify:track:"+std::string(22,'D'),b="spotify:track:"+std::string(22,'E'),c="spotify:track:"+std::string(22,'F');
    const auto deleted=root/L"Deleted.ogg",kept=root/L"Kept.ogg",old=root/L"Old.ogg",moved=root/L"Moved.ogg";
    Ogg(deleted,a);Ogg(kept,b);Ogg(old,c);
    Catalog first;first.spotify_uri=a;Catalog second;second.spotify_uri=b;Catalog third;third.spotify_uri=c;
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'V');snapshot.name=L"Verified";
    snapshot.tracks={first,second,third};
    {
        PlaylistDatabase database;assert(database.Open(root)&&database.Begin());
        assert(database.Store(snapshot,{deleted,kept,old})&&database.Commit());
    }
    fs::remove(deleted);fs::remove(old);Ogg(moved,c);
    {
        PlaylistDatabase database;PlaylistDetails detail;
        assert(database.Open(root));
        fail_count_read=true;
        assert(!database.RefreshCounts(root,nullptr,nullptr)&&!fail_count_read);
        assert(database.Read(snapshot.uri,detail)==PlaylistReadResult::Found&&detail.local==3);
        assert(database.RefreshCounts(root,nullptr,nullptr));
        assert(database.Read(snapshot.uri,detail)==PlaylistReadResult::Found&&detail.local==2);
        // A later song save must not resurrect the stale deleted path's count.
        assert(database.Begin()&&database.UpdateTrackPath(snapshot.uri,b,kept)&&database.Commit());
        assert(database.Read(snapshot.uri,detail)==PlaylistReadResult::Found&&detail.local==2);
    }
    const auto path=MarkedCatalogPath(current_settings.data_root,root.native());
    auto database=sqlite::Open(path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(database);
    auto statement=sqlite::Prepare(database,"SELECT media_uri,local_path FROM playlist_entries ORDER BY position");assert(statement);
    sqlite::Execution rows(statement);
    assert(rows.Step()==SQLITE_ROW&&rows.Text(0)==a&&rows.Text(1).empty());
    assert(rows.Step()==SQLITE_ROW&&rows.Text(0)==b&&fs::u8path(rows.Text(1))==kept);
    assert(rows.Step()==SQLITE_ROW&&rows.Text(0)==c&&fs::u8path(rows.Text(1))==moved);
    assert(rows.Step()==SQLITE_DONE);
    indexed_root=before;
}

static void RunPlaylistStoreCacheReviewTest(const fs::path& parent) {
    const auto root=parent/L"Large played playlist cache";fs::create_directories(root);
    PlaylistDatabase database;assert(database.Open(root));
    assert(database.Exec("WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<1100) "
        "INSERT INTO playlist_details(uri,name,total,local) SELECT printf('played-%04d',x),'Played',0,0 FROM n"));
    assert(database.RefreshCounts(root,nullptr,nullptr));
}

static void RunPlaylistStoreCountRaceTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Playlist count verification race";fs::create_directories(root);indexed_root=root;
    Catalog old;old.spotify_uri="spotify:track:"+std::string(22,'O');
    Catalog next;next.spotify_uri="spotify:track:"+std::string(22,'N');
    const auto old_audio=root/L"Old.ogg",next_audio=root/L"New.ogg";
    Ogg(old_audio,old.spotify_uri);Ogg(next_audio,next.spotify_uri);
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'J');snapshot.name=L"Race";
    snapshot.tracks={old};
    const auto saved=(root/L"Frozen.m3u8").native();
    PlaylistDatabase reader,writer;
    assert(reader.Open(root)&&writer.Open(root)&&writer.Begin()&&writer.Store(snapshot,{{}},saved)&&writer.Commit());
    snapshot.tracks={next};
    struct Race {
        PlaylistDatabase& writer;const PlaylistSnapshot& next;const fs::path& audio;const std::wstring& saved;
        bool attempted=false,written=false;
    } race{writer,snapshot,next_audio,saved};
    observed_playlist_index_row=false;
    const auto permit=[](void* value) {
        auto& race=*static_cast<Race*>(value);
        // Pause in the audio verification phase, where a remote media read
        // could block, and commit replacement membership on another connection.
        if(observed_playlist_index_row&&!race.attempted) {
            race.attempted=true;
            race.written=race.writer.Begin()&&race.writer.Store(race.next,{race.audio},race.saved)&&race.writer.Commit();
        }
        return true;
    };
    assert(reader.RefreshCounts(root,permit,&race));
    assert(race.attempted&&race.written);
    PlaylistDetails details;
    assert(reader.Read(snapshot.uri,details,false)==PlaylistReadResult::Found&&details.total==1&&details.local==1);
    const auto database_path=MarkedCatalogPath(current_settings.data_root,root.native());
    auto raw=sqlite::Open(database_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
    auto select=sqlite::Prepare(raw,"SELECT media_uri,local_path FROM playlist_entries UNION ALL "
        "SELECT media_uri,local_path FROM playlist_export_entries");assert(select);
    sqlite::Execution rows(select);
    for(int table=0;table<2;++table)
        assert(rows.Step()==SQLITE_ROW&&rows.Text(0)==next.spotify_uri&&fs::u8path(rows.Text(1))==next_audio);
    assert(rows.Step()==SQLITE_DONE);
    indexed_root=before;
}

static void RunPlaylistStoreConflictingSnapshotTest(const fs::path& parent,int storage_mode) {
    const auto before=indexed_root;
    const auto settings_before=current_settings;
    const auto root=parent/(L"Playlist snapshot provenance "+std::to_wstring(storage_mode));
    fs::create_directories(root);indexed_root=root;
    current_settings.root=root.native();current_settings.floggfy_data_location=storage_mode;
    current_settings.floggfy_log_dir=(parent/L"Shared snapshot catalog").native();
    Catalog a;a.spotify_uri="spotify:track:"+std::string(22,'A');a.title=L"A";
    Catalog b;b.spotify_uri="spotify:track:"+std::string(22,'B');b.title=L"B";
    PlaylistSnapshot old;old.uri="spotify:playlist:"+std::string(22,'M');old.name=L"Offline cache";old.tracks={a};
    auto current=old;current.name=L"Current contents";current.tracks={b,a,b};current.unavailable={2};
    old.revision=L"opaque-99";current.revision=L"opaque-1";
    PlaylistExportOptions options;options.root=root.native();options.missing_tracks=PlaylistMissingTracks::SpotifyUris;
    PlaylistDatabase offline,online;assert(offline.Open(root)&&online.Open(root));
    assert(online.Exec("INSERT INTO playlist_details(uri,name,total,local) VALUES('spotify:playlist:MMMMMMMMMMMMMMMMMMMMMM','Placeholder',0,0)"));
    assert(online.Begin()&&online.Store(current,{{},{},{}})&&online.Commit());
    PlaylistDetails details;
    assert(offline.Read(current.uri,details)==PlaylistReadResult::Found&&details.name==current.name&&details.total==3);
    assert(offline.Begin()&&offline.Store(old,{{}})&&offline.Commit());
    assert(online.Read(current.uri,details)==PlaylistReadResult::Found&&details.name==current.name&&details.total==3&&details.unavailable==1);
    auto reordered=current;reordered.tracks={a,b,b};reordered.revision.clear();
    assert(offline.Begin()&&offline.Store(reordered,{{},{},{}})&&offline.Commit());

    // A matching background observation can still refresh verified counts.
    Flac(root/L"B.flac",b.spotify_uri);
    std::wstring error;
    auto matching=current;matching.unavailable.clear();
    assert(UpdatePlaylistDetails(matching,options,details,error)&&details.total==3&&details.local==2&&details.unavailable==0);
    {
        const auto database_path=CatalogDatabasePath(current_settings,root.native());
        auto raw=sqlite::Open(database_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
        auto select=sqlite::Prepare(raw,"SELECT live_revision FROM playlist_details WHERE uri=?");assert(select);
        sqlite::Execution row(select);assert(row.BindText(1,current.uri)&&row.Step()==SQLITE_ROW&&row.Text(0)=="opaque-1");
    }

    PlaylistExportResult result;
    assert(WritePlaylistExport(current,options,result,error));
    const auto original=Read(result.path);
    assert(offline.Begin()&&offline.Store(old,{{}})&&offline.Commit());
    std::vector<PlaylistStoredEntry> entries;
    assert(online.ReadEntries(current.uri,entries)&&entries.size()==3&&entries[0].uri==b.spotify_uri&&
           entries[1].uri==a.spotify_uri&&entries[2].uri==b.spotify_uri&&entries[2].unavailable);
    assert(Read(result.path)==original);

    // A later user extraction can replace both the shared observation and the
    // frozen order even when Spotify supplied no comparable revision.
    old.name=current.name;
    assert(WritePlaylistExport(old,options,result,error));
    assert(offline.Read(old.uri,details)==PlaylistReadResult::Found&&details.total==1);
    entries.clear();assert(offline.ReadEntries(old.uri,entries)&&entries.size()==1&&entries[0].uri==a.spotify_uri);
    current_settings=settings_before;
    indexed_root=before;
}

// Cached and exported membership each track arriving recordings.
static void RunPlaylistStoreLiveMembershipReviewTest(const fs::path& parent) {
    const auto root=parent/L"Live versus frozen membership";fs::create_directories(root);
    const auto a="spotify:track:"+std::string(22,'G'),b="spotify:track:"+std::string(22,'H');
    Catalog first;first.spotify_uri=a;Catalog second;second.spotify_uri=b;
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'G');snapshot.name=L"Live";
    snapshot.tracks={first,second,first,second};snapshot.unavailable.insert(2);
    PlaylistDatabase database;PlaylistDetails detail;assert(database.Open(root)&&database.Begin());
    assert(database.Store(snapshot,{{},{},{},{}},(root/L"frozen.m3u8").native(),"2020-01-02T03:04:05Z")&&database.Commit());
    snapshot.tracks={second,first};snapshot.unavailable={1};
    assert(database.Begin()&&database.Store(snapshot,{{},{}})&&database.Commit());
    assert(database.Read(snapshot.uri,detail,false)==PlaylistReadResult::Found&&detail.total==2&&detail.local==0&&detail.unavailable==1);
    std::vector<PlaylistStoredEntry> entries;assert(database.ReadEntries(snapshot.uri,entries));
    assert(entries.size()==4&&entries[0].uri==a&&entries[1].uri==b&&entries[2].unavailable&&entries[3].uri==b);
    auto cached=snapshot;cached.uri="spotify:playlist:"+std::string(22,'H');cached.tracks={second};cached.unavailable.clear();
    assert(database.Begin()&&database.Store(cached,{{}})&&database.Commit());
    std::vector<std::string> memberships;assert(database.SavedPlaylistsContaining(b,memberships));
    assert(memberships.size()==1&&memberships[0]==snapshot.uri);
    bool registered=false;assert(database.HasMembership(b,registered)&&registered);
    assert(database.Begin()&&database.UpdateLiveTrackPath(b,root/L"arrived.ogg")&&database.Commit());
    assert(database.Read(cached.uri,detail)==PlaylistReadResult::Found&&!detail.saved&&detail.total==1&&detail.local==1);
    assert(database.Begin()&&database.UpdateTrackPath(snapshot.uri,b,root/L"arrived.ogg")&&database.Commit());
    assert(database.Read(snapshot.uri,detail,false)==PlaylistReadResult::Found&&detail.total==2&&detail.local==1&&detail.unavailable==1);
}

// A real sharing violation must not discard the only path to unindexed media.
static void RunPlaylistStoreLockedPathReviewTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Locked unindexed episode";fs::create_directories(root);indexed_root=root;
    const auto uri="spotify:episode:"+std::string(22,'K');const auto audio=root/L"episode.ogg";
    Ogg(audio,uri);
    Catalog track;track.spotify_uri=uri;
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'K');snapshot.name=L"Locked";snapshot.tracks={track};
    {
        PlaylistDatabase database;assert(database.Open(root)&&database.Begin());
        assert(database.Store(snapshot,{audio},(root/L"frozen.m3u8").native(),"2020-01-02T03:04:05Z")&&database.Commit());
        assert(database.Exec("DELETE FROM marked_files"));
    }
    const auto lock=CreateFileW(WindowsPath(audio.native()).c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(lock!=INVALID_HANDLE_VALUE);
    {PlaylistDatabase database;PlaylistDetails detail;assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));
        assert(database.Read(snapshot.uri,detail,false)==PlaylistReadResult::Found&&detail.local==1);}
    CloseHandle(lock);
    {
        PlaylistDatabase database;PlaylistDetails detail;
        assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));
        assert(database.Read(snapshot.uri,detail,false)==PlaylistReadResult::Found&&detail.local==1);
        const auto db_path=MarkedCatalogPath(current_settings.data_root,root.native());
        auto raw=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
        auto query=sqlite::Prepare(raw,"SELECT local_path FROM playlist_export_entries WHERE playlist_uri=?");assert(query);
        sqlite::Execution row(query);assert(row.BindText(1,snapshot.uri)&&row.Step()==SQLITE_ROW&&fs::u8path(row.Text(0))==audio);
    }
    // A readable identity mismatch is confirmed absence for this membership.
    Ogg(audio,"spotify:episode:"+std::string(22,'M'));
    {PlaylistDatabase database;PlaylistDetails detail;assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));
        assert(database.Read(snapshot.uri,detail,false)==PlaylistReadResult::Found&&detail.local==0);}
    const auto paths_empty=[&] {
        const auto db_path=MarkedCatalogPath(current_settings.data_root,root.native());
        auto raw=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
        auto query=sqlite::Prepare(raw,"SELECT local_path FROM playlist_entries UNION ALL SELECT local_path FROM playlist_export_entries");assert(query);
        sqlite::Execution rows(query);assert(rows.Step()==SQLITE_ROW&&rows.Text(0).empty());
        assert(rows.Step()==SQLITE_ROW&&rows.Text(0).empty());assert(rows.Step()==SQLITE_DONE);
    };
    paths_empty();
    Ogg(audio,uri);
    {PlaylistDatabase database;assert(database.Open(root)&&database.Begin());
        assert(database.UpdateTrackPath(snapshot.uri,uri,audio)&&database.Commit());}
    fs::remove(audio);
    {PlaylistDatabase database;PlaylistDetails detail;assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));
        assert(database.Read(snapshot.uri,detail,false)==PlaylistReadResult::Found&&detail.local==0);}
    paths_empty();
    indexed_root=before;
}

// Upgrade a 75a87ad database once; reopening must never backfill deleted exports.
static void RunPlaylistStoreMigrationReviewTest(const fs::path& parent) {
    const auto root=parent/L"Existing playlist schema";fs::create_directories(root);
    const auto db_path=MarkedCatalogPath(current_settings.data_root,root.native());fs::create_directories(db_path.parent_path());
    {
        auto raw=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,"win32-longpath");assert(raw);
        assert(sqlite3_exec(raw.get(),"CREATE TABLE playlist_details(uri TEXT PRIMARY KEY,name TEXT NOT NULL,path TEXT NOT NULL DEFAULT '',saved_utc TEXT NOT NULL DEFAULT '',total INTEGER NOT NULL,local INTEGER NOT NULL);"
            "CREATE TABLE playlist_entries(playlist_uri TEXT NOT NULL,position INTEGER NOT NULL,media_uri TEXT NOT NULL,local_path TEXT NOT NULL,unavailable INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(playlist_uri,position));"
            "INSERT INTO playlist_details VALUES('saved','Saved','frozen.m3u8','2020-01-02T03:04:05Z',3,1),('cached','Cached','','',1,0);"
            "INSERT INTO playlist_entries VALUES('saved',0,'first','first.ogg',0),('saved',1,'last','',1),('saved',2,'first','',0),('cached',0,'cached-track','',1);"
            "CREATE INDEX playlist_export_entries_media ON playlist_entries(media_uri);",nullptr,nullptr,nullptr)==SQLITE_OK);
    }
    // Fail after CREATE TABLE but before copying; the transaction must remove
    // its migration marker so the next successful open can seed every row.
    {PlaylistDatabase database;assert(!database.Open(root));}
    {
        auto raw=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");assert(raw);
        auto query=sqlite::Prepare(raw,"SELECT count(*) FROM sqlite_master WHERE name='playlist_export_entries'");assert(query);
        {sqlite::Execution row(query);assert(row.Step()==SQLITE_ROW&&row.Integer(0)==0);}
        assert(sqlite3_exec(raw.get(),"DROP INDEX playlist_export_entries_media",nullptr,nullptr,nullptr)==SQLITE_OK);
    }
    {
        PlaylistDatabase database;PlaylistDetails detail;std::vector<PlaylistStoredEntry> entries;
        assert(database.Open(root)&&database.ReadEntries("saved",entries));
        assert(entries.size()==3&&entries[0].uri=="first"&&entries[1].uri=="last"&&entries[1].unavailable&&entries[2].uri=="first");
        assert(database.Read("saved",detail,false)==PlaylistReadResult::Found&&detail.total==3&&detail.local==1&&detail.unavailable==1&&detail.saved_utc==L"2020-01-02T03:04:05Z");
        std::vector<PlaylistStoredEntry> cached_entries;assert(database.ReadEntries("cached",cached_entries)&&cached_entries.empty());
        assert(database.Read("cached",detail,false)==PlaylistReadResult::Found&&detail.total==1&&detail.local==0&&detail.unavailable==1&&!detail.saved);
        PlaylistSnapshot refreshed;refreshed.uri="cached";refreshed.name=L"Empty cached playlist";
        assert(database.Begin()&&database.Store(refreshed,{})&&database.Commit());
        assert(database.Read("cached",detail,false)==PlaylistReadResult::Found&&detail.name==refreshed.name&&detail.total==0&&detail.unavailable==0);
        assert(database.Exec("DELETE FROM playlist_export_entries WHERE playlist_uri='saved' AND position=1"));
    }
    {
        PlaylistDatabase database;std::vector<PlaylistStoredEntry> entries;assert(database.Open(root)&&database.ReadEntries("saved",entries));
        assert(entries.size()==2&&entries[0].uri=="first"&&entries[1].uri=="first");
    }
}

// A normal details read must not take the Saved worker's write reservation.
static void RunPlaylistStoreConcurrentOpenReviewTest(const fs::path& parent) {
    const auto root=parent/L"Read while Saved writes";fs::create_directories(root);
    PlaylistDatabase writer;assert(writer.Open(root));
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'R');snapshot.name=L"Committed";
    assert(writer.Begin()&&writer.Store(snapshot,{})&&writer.Commit()&&writer.Begin());
    PlaylistDatabase reader;PlaylistDetails detail;assert(reader.Open(root)&&reader.Read(snapshot.uri,detail)==PlaylistReadResult::Found);
    assert(detail.name==L"Committed");
}

// Background playback refreshes must preserve the only known noncanonical
// path when a real exclusive audio handle prevents metadata lookup.
static void RunPlaylistStoreBackgroundPathReviewTest(const fs::path& parent) {
    const auto before=indexed_root;
    const auto root=parent/L"Background locked episode";fs::create_directories(root);indexed_root=root;
    const auto a="spotify:episode:"+std::string(22,'U'),b="spotify:episode:"+std::string(22,'W');
    const auto audio=root/L"Archive"/L"noncanonical.ogg";Ogg(audio,a);
    Catalog first;first.spotify_uri=a;first.title=L"Expected episode";
    Catalog removed;removed.spotify_uri=b;removed.title=L"Removed episode";
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'U');snapshot.name=L"Background";snapshot.tracks={first,removed};
    const auto seed=[&](bool frozen) {
        PlaylistDatabase database;assert(database.Open(root)&&database.Begin());
        assert(database.Store(snapshot,{audio,{}},frozen?(root/L"frozen.m3u8").native():std::wstring{})&&database.Commit());
        assert(database.Exec("DELETE FROM marked_files"));
    };
    seed(false);
    PlaylistExportOptions options;options.root=root.native();PlaylistDetails detail;std::wstring error;
    const auto lock=CreateFileW(WindowsPath(audio.native()).c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(lock!=INVALID_HANDLE_VALUE);
    auto live=snapshot;live.tracks={first};
    assert(UpdatePlaylistDetails(live,options,detail,error)&&detail.total==1&&detail.local==1);
    seed(true);
    // Removing a URI updates live membership even while its old path is locked.
    live.tracks.clear();assert(UpdatePlaylistDetails(live,options,detail,error)&&detail.total==0&&detail.local==0);
    // Frozen membership is also a recovery source if this URI reappears live.
    live.tracks={first};assert(UpdatePlaylistDetails(live,options,detail,error)&&detail.total==1&&detail.local==1);
    CloseHandle(lock);
    {PlaylistDatabase database;assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));
        assert(database.Read(live.uri,detail,false)==PlaylistReadResult::Found&&detail.total==1&&detail.local==1);}
    const auto live_membership=[&] {
        const auto db_path=MarkedCatalogPath(current_settings.data_root,root.native());
        auto database=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(database);
        auto query=sqlite::Prepare(database,"SELECT media_uri FROM playlist_entries ORDER BY position");assert(query);
        sqlite::Execution row(query);
        assert(row.Step()==SQLITE_ROW&&row.Text(0)==a&&row.Step()==SQLITE_DONE);
    };
    live_membership();
    // Readable conflicting identity and confirmed deletion clear the cache.
    Ogg(audio,"spotify:episode:"+std::string(22,'Y'));
    assert(UpdatePlaylistDetails(live,options,detail,error)&&detail.local==0);
    Ogg(audio,a);seed(false);fs::remove(audio);
    assert(UpdatePlaylistDetails(live,options,detail,error)&&detail.total==1&&detail.local==0);
    // Explicit extraction must keep precisely the caller's rendered paths.
    Ogg(audio,a);seed(false);
    {PlaylistDatabase database;assert(database.Open(root)&&database.Begin());
        assert(database.Store(live,{{}},(root/L"new.m3u8").native())&&database.Commit());
        assert(database.Read(live.uri,detail,false)==PlaylistReadResult::Found&&detail.local==0);}
    indexed_root=before;
}

static int RunOtherPlaylistObserver(const fs::path& root,int mode) {
    indexed_root=root;current_settings.root=root.native();current_settings.floggfy_data_location=mode;
    current_settings.data_root=(root.parent_path()/L"Floggfy").native();
    current_settings.floggfy_log_dir=(root.parent_path()/L"Shared start sync catalog").native();
    Catalog a;a.spotify_uri="spotify:track:"+std::string(22,'A');a.title=L"On disk";
    Catalog b;b.spotify_uri="spotify:track:"+std::string(22,'B');b.title=L"Missing";
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'Y');snapshot.name=L"Offline client";
    snapshot.tracks.assign(400,a);snapshot.tracks.insert(snapshot.tracks.end(),600,b);
    PlaylistExportOptions options;options.root=root.native();PlaylistDetails detail;std::wstring error;
    assert(UpdatePlaylistDetails(snapshot,options,detail,error)&&detail.total==1000&&detail.local==400);
    assert(ReadPlaylistDetails(options.root,snapshot.uri,detail,error)&&detail.total==1000);
    return 0;
}

// Starting an edited playlist refreshes the current client's statistics;
// the saved M3U8 keeps its explicit export-time membership.
static void RunPlaylistStartSyncReviewTest(const fs::path& parent,int mode) {
    const auto before=indexed_root;const auto settings_before=current_settings;
    const auto root=parent/(L"Playlist start sync "+std::to_wstring(mode));
    fs::create_directories(root);indexed_root=root;current_settings.root=root.native();
    current_settings.floggfy_data_location=mode;
    current_settings.floggfy_log_dir=(parent/L"Shared start sync catalog").native();
    Catalog a;a.spotify_uri="spotify:track:"+std::string(22,'A');a.title=L"On disk";
    Catalog b;b.spotify_uri="spotify:track:"+std::string(22,'B');b.title=L"Missing";
    Flac(root/L"A.flac",a.spotify_uri);
    PlaylistSnapshot original;original.uri="spotify:playlist:"+std::string(22,'Y');
    original.name=L"Before removal";original.revision=L"before";
    original.tracks.assign(400,a);original.tracks.insert(original.tracks.end(),600,b);original.unavailable={999};
    PlaylistExportOptions options;options.root=root.native();options.missing_tracks=PlaylistMissingTracks::SpotifyUris;options.include_unavailable=true;
    PlaylistExportResult result;std::wstring error;
    assert(WritePlaylistExport(original,options,result,error));const auto exported=Read(result.path);
    auto current=original;current.name=L"After removal";current.revision=L"after";
    current.tracks.resize(800);current.unavailable={799};
    PlaylistDetails detail;
    assert(UpdatePlaylistDetails(current,options,detail,error));
    assert(detail.total==800&&detail.local==400&&detail.unavailable==1&&detail.name==current.name);
    assert(ReadPlaylistDetails(options.root,current.uri,detail,error)&&detail.total==800&&detail.saved&&detail.path==result.path);
    assert(Read(result.path)==exported);
    PlaylistDatabase database;std::vector<PlaylistStoredEntry> entries;
    assert(database.Open(root)&&database.ReadEntries(current.uri,entries)&&entries.size()==1000);
    if(mode) {
        // Another process has its own Spotify cache; it cannot change our view
        // or the durable exported membership while reporting its own 1,000 rows.
        assert(database.Exec("DELETE FROM marked_files")); // A fresh client must retain real export paths too.
        wchar_t exe[32768]{};assert(GetModuleFileNameW(nullptr,exe,32768));
        std::wstring command=L"\""+std::wstring(exe)+L"\" --observe-client ";
        command.push_back(L'"');command+=root.native();command+=L"\" "+std::to_wstring(mode);
        STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
        assert(CreateProcessW(exe,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process));
        const auto waited=WaitForSingleObject(process.hProcess,10000);DWORD exit=1;
        if(waited!=WAIT_OBJECT_0)TerminateProcess(process.hProcess,1);
        assert(GetExitCodeProcess(process.hProcess,&exit));CloseHandle(process.hThread);CloseHandle(process.hProcess);
        assert(waited==WAIT_OBJECT_0&&exit==0);
        assert(ReadPlaylistDetails(options.root,current.uri,detail,error)&&detail.total==800&&detail.local==400);
        entries.clear();assert(database.ReadEntries(current.uri,entries)&&entries.size()==1000&&Read(result.path)==exported);
        assert(database.Exec("INSERT INTO playlist_details(uri,name,saved_utc,total,local) VALUES"
            "('floggfy-view:expired|old','Expired','2020-01-01T00:00:00Z',1,0);"
            "INSERT INTO playlist_entries VALUES('floggfy-view:expired|old',0,'old','',0);"));
        assert(UpdatePlaylistDetails(current,options,detail,error)&&detail.total==800);
        const auto db_path=CatalogDatabasePath(current_settings,root.native());
        auto raw=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(raw);
        auto stale=sqlite::Prepare(raw,"SELECT (SELECT count(*) FROM playlist_details WHERE uri='floggfy-view:expired|old')+"
            "(SELECT count(*) FROM playlist_entries WHERE playlist_uri='floggfy-view:expired|old')");assert(stale);
        sqlite::Execution rows(stale);assert(rows.Step()==SQLITE_ROW&&rows.Integer(0)==0);
        PlaylistDetails canonical;assert(database.Read(current.uri,canonical,false)==PlaylistReadResult::Found&&canonical.total==1000);
    }
    const auto arrived=root/L"B.flac";Flac(arrived,b.spotify_uri);
    assert(RefreshSavedPlaylistsForTrack(options.root,arrived.native(),b,error));
    assert(ReadPlaylistDetails(options.root,current.uri,detail,error)&&detail.total==800&&detail.local==800);
    const auto old_path=result.path;current.name=original.name;
    assert(WritePlaylistExport(current,options,result,error)&&result.path==old_path);
    assert(Occurrences(Read(result.path),"#FLOGGFY-URI:")==800);
    assert(ReadPlaylistDetails(options.root,current.uri,detail,error)&&detail.total==800);
    current.tracks.clear();current.unavailable.clear();current.revision=L"empty";
    assert(UpdatePlaylistDetails(current,options,detail,error)&&detail.total==0&&detail.local==0&&detail.unavailable==0);
    assert(ReadPlaylistDetails(options.root,current.uri,detail,error)&&detail.total==0);
    current_settings=settings_before;indexed_root=before;
}

static void RunPlaylistStoreReviewTests(const fs::path& root) {
    for(int mode:{0,1,2})RunPlaylistStartSyncReviewTest(root,mode);
    std::puts("PASS: automatic playlist statistics 1000 -> 800 -> 0, independent clients, view expiry and re-extraction");
    RunPlaylistStoreOrderReviewTest(root);
    RunPlaylistStorePathReviewTest(root);
    RunPlaylistStoreCacheReviewTest(root);
    RunPlaylistStoreCountRaceTest(root);
    for(int storage_mode:{1,2})RunPlaylistStoreConflictingSnapshotTest(root,storage_mode);
    RunPlaylistStoreLiveMembershipReviewTest(root);
    RunPlaylistStoreLockedPathReviewTest(root);
    RunPlaylistStoreMigrationReviewTest(root);
    RunPlaylistStoreConcurrentOpenReviewTest(root);
    RunPlaylistStoreBackgroundPathReviewTest(root);
    std::puts("PASS: exported playlist order survives live changes, verified paths persist with counts, and large played caches refresh");
}
