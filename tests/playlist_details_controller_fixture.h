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
        state.ready=false;state.read_pending=false;state.retries=0;state.next_refresh=0;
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

    // A pending disk update yields immediately to explicit export/rebuild work.
    history::InvalidatePlaylistDetails();history::PlaylistExportPollScript();RunWorker();
    history::PlaylistExportPollScript();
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
