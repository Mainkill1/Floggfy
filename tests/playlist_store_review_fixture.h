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
    auto live=saved;live.name=L"Live name";live.tracks={last,first};
    assert(UpdatePlaylistDetails(live,options,detail,error));
    assert(detail.saved&&detail.name==L"Live name"&&detail.total==4&&detail.local==2);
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
        assert(database.Open(root)&&database.RefreshCounts(root,nullptr,nullptr));
        assert(database.Read(snapshot.uri,detail)&&detail.local==2);
        // A later song save must not resurrect the stale deleted path's count.
        assert(database.Begin()&&database.UpdateTrackPath(snapshot.uri,b,kept)&&database.Commit());
        assert(database.Read(snapshot.uri,detail)&&detail.local==2);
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

static void RunPlaylistStoreReviewTests(const fs::path& root) {
    RunPlaylistStoreOrderReviewTest(root);
    RunPlaylistStorePathReviewTest(root);
    RunPlaylistStoreCacheReviewTest(root);
    std::puts("PASS: exported playlist order survives live changes, verified paths persist with counts, and large played caches refresh");
}
