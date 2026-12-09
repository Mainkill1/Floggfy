#define WIN32_LEAN_AND_MEAN
#include "playlist_export_controller.h"
#include "playlist_export_protocol.h"
#include "../tooling/history_settings.h"
#include "../tooling/async_log.h"
#include <memory>
#include <mutex>
#include <atomic>

namespace history { namespace {
enum class Work {Export,Rebuild,ReadDetails,UpdateDetails};
struct Job {
    std::uint64_t id;
    ULONGLONG started=GetTickCount64();
    PlaylistExportAssembly assembly;
    PlaylistExportOptions options;
    bool running=false;
    Work work=Work::Export;
    std::string context_uri;
    std::atomic<bool> canceled{false};
    bool Background()const{return work==Work::ReadDetails||work==Work::UpdateDetails;}
    explicit Job(std::uint64_t request):id(request),assembly(request){}
};
struct State {
    std::mutex mutex;std::uint64_t sequence=0;std::shared_ptr<Job> job;
    std::wstring root;std::string context_uri;PlaylistDetails details;
    // Retain Spotify membership until context/metadata changes; saves only reread SQLite.
    bool ready=false,read_pending=false,snapshot_pending=false;unsigned retries=0;ULONGLONG next_refresh=0;
};
State& Shared() {static State* state=new State;return *state;}
void Finished(const std::shared_ptr<Job>& job) {
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    if(state.job==job)state.job.reset();
}
DWORD WINAPI NotifyWorker(void* value) {
    const std::unique_ptr<std::wstring> message(static_cast<std::wstring*>(value));
    MessageBoxW(nullptr,message->c_str(),L"Playlist Extractor",MB_OK|MB_ICONINFORMATION);
    return 0;
}
void Notify(std::wstring message) {
    auto value=std::make_unique<std::wstring>(std::move(message));
    const auto thread=CreateThread(nullptr,0,NotifyWorker,value.get(),0,nullptr);
    if(thread){value.release();CloseHandle(thread);}
}
bool CurrentRoot(void* context) {
    const auto* job=static_cast<Job*>(context);
    return !job->canceled.load()&&GetSettings().root==job->options.root;
}
void Options(Job& job,const Settings& settings) {
    job.options.root=settings.root;job.options.layout=settings.music_layout;
    job.options.path_template=settings.music_path_template;
    job.options.missing_tracks=settings.playlist_missing_tracks;
    job.options.include_unavailable=settings.playlist_include_unavailable;
    job.options.music_folder=settings.music_folder;job.options.track_numbers=settings.track_number_in_filename;
    job.options.extension=settings.flac?L".flac":settings.ogg?L".ogg":settings.aac?L".m4a":L".mp3";
}
void CancelBackground(State& state) {
    if(state.job&&state.job->Background()) {state.job->canceled=true;state.job.reset();}
}
void RetryDetails(State& state) {
    ++state.retries;
    state.next_refresh=GetTickCount64()+(state.retries>=3?60000:10000);
}
void Root(State& state,const std::wstring& root) {
    if(state.root==root)return;
    CancelBackground(state);state.root=root;state.details={};state.ready=false;
    state.read_pending=state.snapshot_pending=!state.context_uri.empty();state.retries=0;state.next_refresh=0;
}
void Publish(const std::shared_ptr<Job>& job,const PlaylistDetails& details) {
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    if(!job->canceled&&state.root==job->options.root&&state.context_uri==details.uri) {
        state.details=details;state.ready=true;
    }
}
DWORD WINAPI DetailsWorker(void* value) {
    const std::unique_ptr<std::shared_ptr<Job>> owner(static_cast<std::shared_ptr<Job>*>(value));
    const auto job=*owner;bool updated=false,missing=false;
    try {
        PlaylistDetails details;std::wstring error;
        if(CurrentRoot(job.get())) {
            updated=job->work==Work::ReadDetails?
                ReadPlaylistDetails(job->options.root,job->context_uri,details,error):
                UpdatePlaylistDetails(job->assembly.snapshot,job->options,details,error,CurrentRoot,job.get());
            missing=!updated&&job->work==Work::ReadDetails&&error.empty();
            if(updated&&CurrentRoot(job.get()))Publish(job,details);
        }
    }catch(...) {/* Background reads never interrupt playback with dialogs. */}
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    if(state.job==job) {
        state.job.reset();
        if(updated) {
            state.retries=0;
            if(job->work==Work::UpdateDetails)state.snapshot_pending=false;
            state.next_refresh=state.snapshot_pending?0:GetTickCount64()+60000;
        }else if(missing) {
            state.snapshot_pending=true;state.next_refresh=0;
        }else if(job->work==Work::UpdateDetails||!state.snapshot_pending)RetryDetails(state);
    }
    return 0;
}
bool StartDetailsWorker(const std::shared_ptr<Job>& job) noexcept {
    try {
        auto owner=std::make_unique<std::shared_ptr<Job>>(job);
        const auto thread=CreateThread(nullptr,0,DetailsWorker,owner.get(),0,nullptr);
        if(thread){owner.release();CloseHandle(thread);return true;}
    }catch(...) {/* Failed dispatch must release the background slot too. */}
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    if(state.job==job) {
        state.job.reset();RetryDetails(state);
    }
    return false;
}
DWORD WINAPI ExportWorker(void* value) {
    const std::unique_ptr<std::shared_ptr<Job>> owner(static_cast<std::shared_ptr<Job>*>(value));
    const auto job=*owner;
    try {
        PlaylistExportResult result;std::wstring error;
        if(!CurrentRoot(job.get()))error=L"The save location changed. Export the playlist again.";
        const bool saved=error.empty()&&WritePlaylistExport(job->assembly.snapshot,job->options,result,error,CurrentRoot,job.get());
        LogEvent(saved?LogKind::Activity:LogKind::Failure,"playlist-export",saved?
            "playlist exported; local="+std::to_string(result.local)+" missing="+std::to_string(result.missing):"playlist export failed");
        if(saved) {
            PlaylistDetails details;std::wstring ignored;
            if(ReadPlaylistDetails(job->options.root,job->assembly.snapshot.uri,details,ignored))Publish(job,details);
        }
        Finished(job);
        if(saved) {
            const auto missing=job->options.missing_tracks==PlaylistMissingTracks::LocalOnly?L" missing entries omitted.":
                job->options.missing_tracks==PlaylistMissingTracks::FuturePaths?L" future-file paths included.":L" missing Spotify URI entries included.";
            Notify(L"Playlist saved to:\n"+result.path+L"\n\n"+std::to_wstring(result.local)+
                L" local entries; "+std::to_wstring(result.missing)+missing+
                (result.unavailable?L"\n"+std::to_wstring(result.unavailable)+L" unavailable Spotify entries omitted.":L"")+
                L"\nUse Playlist Extractor > Rebuild Playlists to refresh local paths after saving or upgrading tracks.");
        }
        else Notify(error);
    }catch(...) {Finished(job);}
    return 0;
}
DWORD WINAPI RebuildWorker(void* value) {
    const std::unique_ptr<std::shared_ptr<Job>> owner(static_cast<std::shared_ptr<Job>*>(value));
    const auto job=*owner;
    try {
        PlaylistRefreshResult result;std::wstring error;
        const bool refreshed=RefreshPlaylistExports(job->options.root,result,error,CurrentRoot,job.get());
        if(!refreshed&&error.empty())error=L"The save location is unavailable or changed. Check it and try again.";
        LogEvent(refreshed?LogKind::Activity:LogKind::Failure,"playlist-export",
            "playlist rebuild; updated="+std::to_string(result.updated)+" failed="+std::to_string(result.failed));
        Finished(job);
        if(refreshed)Notify(L"Playlist rebuild complete.\n\n"+std::to_wstring(result.updated)+
            L" playlist(s) updated from existing local media.\nUnresolved entries were kept. Audio files were unchanged.");
        else Notify(L"Playlist rebuild could not complete.\n\n"+error);
    }catch(...) {Finished(job);Notify(L"Playlist rebuild could not complete. Try again.");}
    return 0;
}
} // namespace

bool BeginPlaylistExport(const Settings& settings) {
    if(settings.root.empty())return false;
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    CancelBackground(state);
    if(state.job)return false;
    auto job=std::make_shared<Job>(++state.sequence);
    Options(*job,settings);
    state.job=std::move(job);return true;
}
bool BeginPlaylistRebuild(const Settings& settings) {
    if(settings.root.empty())return false;
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    CancelBackground(state);
    if(state.job)return false;
    auto job=std::make_shared<Job>(++state.sequence);
    job->work=Work::Rebuild;job->options.root=settings.root;job->running=true;
    auto owner=std::make_unique<std::shared_ptr<Job>>(job);
    state.job=job;
    const auto thread=CreateThread(nullptr,0,RebuildWorker,owner.get(),0,nullptr);
    if(!thread){state.job.reset();return false;}
    owner.release();CloseHandle(thread);return true;
}
bool ReadPlayingPlaylistDetails(PlaylistDetails& details) {
    const auto root=GetSettings().root;
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    details={};
    if(state.root!=root)return false;
    details.uri=state.context_uri;
    if(!state.ready||state.context_uri.empty())return false;
    details=state.details;return true;
}
void InvalidatePlaylistDetails() {
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    state.next_refresh=0;state.retries=0;state.read_pending=!state.context_uri.empty();
}
std::wstring PlaylistExportPollScript() {
    const auto settings=GetSettings();
    auto& state=Shared();std::shared_ptr<Job> expired,read;
    std::uint64_t details_request=0,export_request=0;
    {
        std::lock_guard<std::mutex> guard(state.mutex);
        Root(state,settings.root);
        if(state.job&&!state.job->running&&GetTickCount64()-state.job->started>45000) {
            expired=std::move(state.job);
            if(expired->Background())RetryDetails(state);
        }
        if(state.retries>=3&&GetTickCount64()>=state.next_refresh) {
            state.retries=0;state.read_pending=!state.context_uri.empty();
        }
        if(!state.job&&!state.root.empty()&&!state.context_uri.empty()) {
            if(state.read_pending) {
                state.read_pending=false;
                read=std::make_shared<Job>(++state.sequence);Options(*read,settings);
                read->work=Work::ReadDetails;read->context_uri=state.context_uri;read->running=true;state.job=read;
            }else if(state.retries<3&&GetTickCount64()>=state.next_refresh) {
                auto job=std::make_shared<Job>(++state.sequence);Options(*job,settings);
                job->context_uri=state.context_uri;
                if(state.snapshot_pending)job->work=Work::UpdateDetails;
                else {job->work=Work::ReadDetails;job->running=true;read=job;}
                state.job=std::move(job);
            }
        }
        const auto& job=state.job;
        if(job&&!job->running&&job->work==Work::UpdateDetails)details_request=job->id;
        if(job&&!job->running&&job->work==Work::Export)export_request=job->id;
    }
    if(read)StartDetailsWorker(read);
    if(expired&&!expired->Background())Notify(L"The playlist export request timed out. Start a playlist and try exporting again.");
    std::wstring script=L"if(window.__floggfyPlaylistDetailsPoll)window.__floggfyPlaylistDetailsPoll("+std::to_wstring(details_request)+L");";
    if(export_request)script+=L"if(window.__floggfyExportPlayingPlaylist)window.__floggfyExportPlayingPlaylist("+std::to_wstring(export_request)+L");";
    return script;
}
void ConsumePlaylistExportMessage(std::wstring_view message) noexcept {
    std::shared_ptr<Job> job;bool background=false;
    try {
        auto& state=Shared();std::wstring error;
        constexpr std::wstring_view context_prefix=L"0|context|",changed_prefix=L"0|changed|";
        const bool changed=message.substr(0,changed_prefix.size())==changed_prefix;
        if(changed||message.substr(0,context_prefix.size())==context_prefix) {
            const auto uri=message.substr(changed?changed_prefix.size():context_prefix.size());
            constexpr std::wstring_view prefix=L"spotify:playlist:";
            if(!uri.empty()&&(uri.size()!=prefix.size()+22||uri.substr(0,prefix.size())!=prefix))return;
            for(size_t i=prefix.size();i<uri.size();++i)if(!((uri[i]>=L'A'&&uri[i]<=L'Z')||
                (uri[i]>=L'a'&&uri[i]<=L'z')||(uri[i]>=L'0'&&uri[i]<=L'9')))return;
            std::string ascii(uri.begin(),uri.end());
            std::lock_guard<std::mutex> guard(state.mutex);
            Root(state,GetSettings().root);
            if(changed) {
                if(ascii.empty()||state.context_uri!=ascii)return;
                CancelBackground(state);state.snapshot_pending=true;state.retries=0;state.next_refresh=0;
            }else if(state.context_uri!=ascii) {
                CancelBackground(state);state.context_uri=std::move(ascii);state.details={};state.ready=false;
                state.read_pending=state.snapshot_pending=!state.context_uri.empty();state.retries=0;state.next_refresh=0;
            }
            return;
        }
        {
            std::lock_guard<std::mutex> guard(state.mutex);
            if(!state.job||state.job->running)return;
            background=state.job->Background();
            const auto status=state.job->assembly.Accept(message,error);
            if(status==PlaylistMessage::Accepted||status==PlaylistMessage::Unrelated)return;
            if(status==PlaylistMessage::Complete&&(!background||state.job->assembly.snapshot.uri==state.context_uri)) {
                job=state.job;job->running=true;
            } else {
                state.job.reset();
                if(background)RetryDetails(state);
                if(error.empty())error=L"The complete playlist could not be read. Try exporting again.";
            }
        }
        if(!error.empty()){if(!background)Notify(error);return;}
        if(background){StartDetailsWorker(job);return;}
        auto owner=std::make_unique<std::shared_ptr<Job>>(job);
        const auto thread=CreateThread(nullptr,0,ExportWorker,owner.get(),0,nullptr);
        if(thread){owner.release();CloseHandle(thread);}
        else {Finished(job);Notify(L"The playlist export worker could not be started.");}
    }catch(...) {
        if(job)Finished(job);
    }
}
} // namespace history
