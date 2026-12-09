#include "console.h"
#include "../../build/reorganizer/version_info.h"
#include <windows.h>
#include <shlobj.h>
#include <iostream>
#include <string>

int wmain(int argc,wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    reorganizer::Options options;
    bool interactive=argc==1;
    for(int i=1;i<argc;++i) {
        const std::wstring argument=argv[i];
        if(argument==L"--interactive")interactive=true;
        else if(argument==L"--preview")options.preview=true;
        else if(argument==L"--numbered")options.track_numbers=true;
        else if(argument==L"--layout"&&i+1<argc) {
            const std::wstring number=argv[++i];
            if(number.size()!=1||number[0]<L'0'||number[0]>L'4'){std::wcerr<<L"Layout must be 0 through 4.\n";return 2;}
            options.layout=history::MusicLayout(number[0]-L'0');
        } else if(argument==L"--template"&&i+1<argc)options.path_template=argv[++i];
        else if(argument==L"--help") {
            std::wcout<<L"Floggfy Reorganizer " FLOGGFY_REORGANIZER_VERSION_W
                L"\nUsage: Floggfy-Reorganizer.exe \"music folder\" [--preview] [--layout 0-4] [--template \"...\"] [--numbered]\n"
                L"Run without arguments for the arrow-key menu, or add --interactive to prefill a folder.\n"
                L"Layouts: 0 organized, 1 artist/album, 2 flat titles, 3 flat artist/title, 4 custom template.\n"
                L"Matching copies retain the better complete recording. Different identifiers go to Reorganizer Duplicates.\n";
            return 0;
        } else if(options.root.empty()&&argument.rfind(L"--",0)!=0)options.root=argument;
        else {std::wcerr<<L"Unknown or incomplete argument. Use --help.\n";return 2;}
    }
    const auto initialized=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(interactive) {
        const int status=reorganizer::RunInteractive(options);
        if(SUCCEEDED(initialized))CoUninitialize();
        if(status<0)std::wcerr<<L"Interactive mode needs a Windows console. Supply a folder and --preview for scripted use.\n";
        return status<0?2:status;
    }
    if(options.root.empty()){if(SUCCEEDED(initialized))CoUninitialize();std::wcerr<<L"Supply a music folder or use --interactive.\n";return 2;}
    reorganizer::SetMusicFolder(options);
    reorganizer::Result result;std::wstring error;
    const bool success=reorganizer::Run(options,result,error);
    std::wcout<<(options.preview?L"Preview":L"Finished")<<L": inspected="<<result.scanned<<L" moved="<<result.moved
        <<L" consolidated="<<result.consolidated<<L" identity_conflicts="<<result.conflicts
        <<L" incomparable_quality="<<result.preserved<<L" failed="<<result.failed<<L'\n';
    if(!error.empty())std::wcerr<<error<<L'\n';
    if(SUCCEEDED(initialized))CoUninitialize();
    return success?0:1;
}
