// Included by the Windows export fixture after its deferred controller worker.
// Exercise the production controller while keeping dispatch deterministic.
static void RunPlaylistDetailsControllerTests() {
    const auto settings_before=current_settings;
    const auto note_before=notification;
    const std::wstring uri=L"spotify:playlist:"+std::wstring(22,L'P');
    auto& state=history::Shared();
    auto reset_view=[&] {
        std::lock_guard<std::mutex> guard(state.mutex);
        assert(!state.job&&pending_workers.empty());
        state.root.clear();state.context_uri.clear();state.details={};
        state.ready=false;state.read_pending=false;state.snapshot_pending=false;state.retries=0;state.next_refresh=0;
    };
    reset_view();
    history::ConsumePlaylistExportMessage(L"0|context|"+uri);
    history::PlaylistDetails details;
    assert(!history::ReadPlayingPlaylistDetails(details)&&details.uri==std::string(uri.begin(),uri.end()));
    const auto read_script=history::PlaylistExportPollScript();
    assert(read_script.find(L"__floggfyPlaylistDetailsPoll(0)")!=std::wstring::npos);
    assert(pending_workers.size()==1);
    RunWorker();
    // The preceding fixture exported this URI; a new RAM view reopens its DB.
    assert(history::ReadPlayingPlaylistDetails(details)&&details.saved&&details.total==0);
    assert(details.name==L"Retry");
    const auto saved_path=details.path;
    const auto saved_bytes=Read(saved_path);
    const auto snapshot_script=history::PlaylistExportPollScript();
    assert(state.job&&state.job->work==history::Work::UpdateDetails&&!state.job->running);
    const auto request=std::to_wstring(state.job->id);
    assert(snapshot_script.find(L"__floggfyPlaylistDetailsPoll("+request+L")")!=std::wstring::npos);
    history::ConsumePlaylistExportMessage(request+L"|begin|"+uri+L"|Background%20details|0");
    history::ConsumePlaylistExportMessage(request+L"|end");
    assert(pending_workers.size()==1);RunWorker();
    assert(history::ReadPlayingPlaylistDetails(details)&&details.name==L"Background details");
    assert(Read(saved_path)==saved_bytes); // Inspecting must never rewrite M3U8.
    for(unsigned i=0;i<20;++i)history::PlaylistExportPollScript();
    assert(!state.job&&pending_workers.empty()); // No repeated full snapshots.

    // Even after the interval expires, unchanged playlists only reread counts.
    state.next_refresh=0;history::PlaylistExportPollScript();
    assert(state.job&&state.job->work==history::Work::ReadDetails&&pending_workers.size()==1);
    RunWorker();history::PlaylistExportPollScript();
    assert(!state.job&&pending_workers.empty());
    {
        history::PlaylistDatabase database;assert(database.Open(current_settings.root));
        assert(database.Exec("UPDATE playlist_details SET total=2,local=1"));
    }
    history::InvalidatePlaylistDetails();history::PlaylistExportPollScript();
    assert(state.job&&state.job->work==history::Work::ReadDetails);
    RunWorker();history::PlaylistExportPollScript();
    assert(!state.job&&pending_workers.empty());
    assert(history::ReadPlayingPlaylistDetails(details)&&details.total==2&&details.local==1);

    // A changed playlist refreshes once; its pending disk update yields to export.
    history::ConsumePlaylistExportMessage(L"0|changed|"+uri);
    history::PlaylistExportPollScript();
    assert(state.job&&state.job->work==history::Work::UpdateDetails);
    const auto canceled=state.job;
    const auto canceled_request=std::to_wstring(canceled->id);
    history::ConsumePlaylistExportMessage(canceled_request+L"|begin|"+uri+L"|Canceled|0");
    history::ConsumePlaylistExportMessage(canceled_request+L"|end");
    assert(pending_workers.size()==1&&history::BeginPlaylistExport(current_settings));
    const auto manual=state.job;assert(manual&&!manual->Background()&&canceled->canceled);
    RunWorker();assert(state.job==manual); // Canceled completion cannot clear user work.
    assert(!history::BeginPlaylistRebuild(current_settings));
    assert(Read(saved_path)==saved_bytes);
    {std::lock_guard<std::mutex> guard(state.mutex);state.job.reset();}
    history::ConsumePlaylistExportMessage(L"0|context|");
    assert(!history::ReadPlayingPlaylistDetails(details)&&details.uri.empty());
    assert(history::PlaylistExportPollScript().find(L"__floggfyPlaylistDetailsPoll(0)")!=std::wstring::npos);
    assert(!state.job&&pending_workers.empty());

    // The same playing URI must refresh against a newly selected save root.
    history::ConsumePlaylistExportMessage(L"0|context|"+uri);
    history::PlaylistExportPollScript();RunWorker();
    current_settings.root+=L"-details-root";
    history::PlaylistExportPollScript();
    assert(!history::ReadPlayingPlaylistDetails(details));
    assert(state.job&&state.job->work==history::Work::ReadDetails);RunWorker();
    history::PlaylistExportPollScript();
    assert(state.job&&state.job->work==history::Work::UpdateDetails);
    current_settings=settings_before;
    history::ConsumePlaylistExportMessage(L"0|context|");

    // Context switches invalidate RAM immediately and discard late URI replies.
    history::ConsumePlaylistExportMessage(L"0|context|"+uri);
    history::PlaylistExportPollScript();RunWorker();
    assert(history::ReadPlayingPlaylistDetails(details));
    history::PlaylistExportPollScript();const auto previous=state.job;
    history::ConsumePlaylistExportMessage(L"0|context|spotify:playlist:"+std::wstring(22,L'Q'));
    assert(previous->canceled&&!history::ReadPlayingPlaylistDetails(details));
    assert(details.uri=="spotify:playlist:"+std::string(22,'Q'));
    history::ConsumePlaylistExportMessage(std::to_wstring(previous->id)+L"|end");
    assert(!state.job&&pending_workers.empty());
    history::ConsumePlaylistExportMessage(L"0|context|spotify:album:"+std::wstring(22,L'X'));
    assert(state.context_uri=="spotify:playlist:"+std::string(22,'Q')); // Malformed protocol ignored.
    history::ConsumePlaylistExportMessage(L"0|context|");

    // Background assembly failures have bounded retries and never notify.
    history::ConsumePlaylistExportMessage(L"0|context|"+uri);
    history::PlaylistExportPollScript();RunWorker();
    for(unsigned retry=0;retry<3;++retry) {
        state.next_refresh=0;history::PlaylistExportPollScript();assert(state.job);
        const auto id=std::to_wstring(state.job->id);
        history::ConsumePlaylistExportMessage(id+L"|error|Expected%20failure");
        assert(!state.job&&state.retries==retry+1&&pending_workers.empty());
        history::PlaylistExportPollScript();assert(!state.job);
    }
    assert(notification==note_before);
    // Retry the disk read after the cooldown so delayed migration can recover.
    state.next_refresh=0;history::PlaylistExportPollScript();
    assert(state.job&&state.job->work==history::Work::ReadDetails);
    RunWorker();assert(history::ReadPlayingPlaylistDetails(details));

    // Allocation and OS dispatch failures release the background slot, back off
    // and leave explicit user work available.
    history::InvalidatePlaylistDetails();fail_worker=true;
    history::PlaylistExportPollScript();fail_worker=false;
    assert(!state.job&&state.retries==1&&pending_workers.empty());
    auto failed=std::make_shared<history::Job>(++state.sequence);
    failed->work=history::Work::UpdateDetails;failed->options.root=current_settings.root;
    failed->running=true;state.job=failed;
    allocations_before_failure=0;
    assert(!history::StartDetailsWorker(failed));
    assert(allocations_before_failure==-1&&!state.job&&state.retries==2&&pending_workers.empty());
    assert(history::BeginPlaylistRebuild(current_settings));
    const auto rebuild=state.job;
    history::ConsumePlaylistExportMessage(L"0|context|");
    assert(state.job==rebuild&&!rebuild->canceled); // Context reports cannot cancel user work.
    current_settings.root+=L"-cancel-fixture";RunWorker();RunWorker();
    current_settings=settings_before;notification=note_before;
    reset_view();
    std::puts("PASS: persisted playlist view, scan throttling, context invalidation, silent bounded retries, dispatch recovery and manual-work priority");
}

// Start-of-playback refresh and rehydration of an evicted shared view must
// dispatch a new snapshot without an Extract/Rebuild click or M3U8 rewrite.
static void RunSharedPlaylistControllerSyncTest(const fs::path& parent) {
    const auto before=current_settings;const auto old_index=indexed_root;
    const auto root=parent/L"Shared controller sync";fs::create_directories(root);
    current_settings.root=root.native();current_settings.floggfy_data_location=1;indexed_root=root;
    Catalog track;track.spotify_uri="spotify:track:"+std::string(22,'A');track.title=L"Original";
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'Z');snapshot.name=L"Original";snapshot.tracks={track};
    PlaylistExportOptions options;options.root=root.native();options.missing_tracks=PlaylistMissingTracks::SpotifyUris;
    PlaylistExportResult result;std::wstring error;assert(WritePlaylistExport(snapshot,options,result,error));
    const auto bytes=Read(result.path);const std::wstring uri(snapshot.uri.begin(),snapshot.uri.end());
    auto& state=history::Shared();PlaylistDetails detail;
    ConsumePlaylistExportMessage(L"0|context|"+uri);PlaylistExportPollScript();RunWorker();
    const auto finish=[&](const wchar_t* name) {
        PlaylistExportPollScript();assert(state.job&&state.job->work==history::Work::UpdateDetails);
        const auto id=std::to_wstring(state.job->id);
        ConsumePlaylistExportMessage(id+L"|begin|"+uri+L"|"+name+L"|0");ConsumePlaylistExportMessage(id+L"|end");RunWorker();
        assert(ReadPlayingPlaylistDetails(detail)&&detail.total==0&&detail.saved);
    };
    finish(L"Current");assert(Read(result.path)==bytes);
    auto other=snapshot;other.uri="spotify:playlist:"+std::string(22,'Q');other.tracks.clear();
    assert(UpdatePlaylistDetails(other,options,detail,error)); // Evicts this process's previous context view.
    InvalidatePlaylistDetails();PlaylistExportPollScript();RunWorker();
    assert(state.snapshot_pending);finish(L"Rehydrated");assert(Read(result.path)==bytes);
    current_settings=before;indexed_root=old_index;ConsumePlaylistExportMessage(L"0|context|");
    assert(!state.job&&pending_workers.empty());
    std::puts("PASS: playing-context synchronization and missing-view recovery preserve the saved M3U8");
}
