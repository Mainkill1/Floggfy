#define WIN32_LEAN_AND_MEAN
#include "playlist_export_controller.h"
#include "playlist_export_protocol.h"
#include "../tooling/history_settings.h"
#include "../tooling/async_log.h"
#include <memory>
#include <mutex>

namespace history { namespace {
struct Job {
    std::uint64_t id;
    ULONGLONG started=GetTickCount64();
    PlaylistExportAssembly assembly;
    PlaylistExportOptions options;
    bool running=false;
    explicit Job(std::uint64_t request):id(request),assembly(request){}
};
struct State {std::mutex mutex;std::uint64_t sequence=0;std::shared_ptr<Job> job;};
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
    return GetSettings().root==static_cast<Job*>(context)->options.root;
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
    if(state.job)return false;
    auto job=std::make_shared<Job>(++state.sequence);
    job->options.root=settings.root;job->options.layout=settings.music_layout;
    job->options.path_template=settings.music_path_template;
    job->options.missing_tracks=settings.playlist_missing_tracks;
    job->options.include_unavailable=settings.playlist_include_unavailable;
    job->options.music_folder=settings.music_folder;job->options.track_numbers=settings.track_number_in_filename;
    job->options.extension=settings.flac?L".flac":settings.ogg?L".ogg":settings.aac?L".m4a":L".mp3";
    state.job=std::move(job);return true;
}
bool BeginPlaylistRebuild(const Settings& settings) {
    if(settings.root.empty())return false;
    auto& state=Shared();std::lock_guard<std::mutex> guard(state.mutex);
    if(state.job)return false;
    auto job=std::make_shared<Job>(++state.sequence);
    job->options.root=settings.root;job->running=true;
    auto owner=std::make_unique<std::shared_ptr<Job>>(job);
    state.job=job;
    const auto thread=CreateThread(nullptr,0,RebuildWorker,owner.get(),0,nullptr);
    if(!thread){state.job.reset();return false;}
    owner.release();CloseHandle(thread);return true;
}
std::wstring PlaylistExportPollScript() {
    auto& state=Shared();std::shared_ptr<Job> expired;
    {
        std::lock_guard<std::mutex> guard(state.mutex);
        const auto& job=state.job;
        if(!job||job->running)return {};
        if(GetTickCount64()-job->started<=45000)
            return L"if(window.__floggfyExportPlayingPlaylist)window.__floggfyExportPlayingPlaylist("+std::to_wstring(job->id)+L");";
        expired=std::move(state.job);
    }
    Notify(L"The playlist export request timed out. Start a playlist and try exporting again.");
    return {};
}
void ConsumePlaylistExportMessage(std::wstring_view message) noexcept {
    std::shared_ptr<Job> job;
    try {
        auto& state=Shared();std::wstring error;
        {
            std::lock_guard<std::mutex> guard(state.mutex);
            if(!state.job||state.job->running)return;
            const auto status=state.job->assembly.Accept(message,error);
            if(status==PlaylistMessage::Accepted||status==PlaylistMessage::Unrelated)return;
            if(status==PlaylistMessage::Complete) {
                job=state.job;
                job->running=true;
            } else {
                state.job.reset();
                if(error.empty())error=L"The complete playlist could not be read. Try exporting again.";
            }
        }
        if(!error.empty()){Notify(error);return;}
        auto owner=std::make_unique<std::shared_ptr<Job>>(job);
        const auto thread=CreateThread(nullptr,0,ExportWorker,owner.get(),0,nullptr);
        if(thread){owner.release();CloseHandle(thread);}
        else {Finished(job);Notify(L"The playlist export worker could not be started.");}
    }catch(...) {
        if(job)Finished(job);
    }
}
} // namespace history
