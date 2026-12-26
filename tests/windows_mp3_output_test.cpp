#include "../native/media/mp3_output.h"
#include <cassert>
#include <cstdio>
int main() {
    history::Settings settings;settings.root=LR"(C:\Music\Library)";
    assert(history::ResolveMp3OutputRoot(settings)==settings.root);
    settings.mp3_separate_directory=true;
    assert(history::ResolveMp3OutputRoot(settings)==LR"(C:\Music\Library\MP3)");
    settings.mp3_directory=L"{SaveDir}/MP3/../Portable/音楽";
    assert(history::ResolveMp3OutputRoot(settings)==L"C:\\Music\\Library\\Portable\\音楽");
    assert(SetEnvironmentVariableW(L"FLOGGFY_MP3_OUTPUT_TEST",LR"(D:\Exports)"));
    settings.mp3_directory=L"%FLOGGFY_MP3_OUTPUT_TEST%/MP3";
    assert(history::ResolveMp3OutputRoot(settings)==LR"(D:\Exports\MP3)");
    settings.mp3_directory=LR"(\\server\share/Portable)";
    assert(history::ResolveMp3OutputRoot(settings)==LR"(\\server\share\Portable)");
    for(const auto* invalid:{L"",L"relative",L"C:relative",L"{Other}/MP3",L"{SpotDir}/MP3",L"C:/bad*name",L"C:/bad\tname"}) {
        settings.mp3_directory=invalid;
        assert(history::ResolveMp3OutputRoot(settings).empty());
    }
    settings.mp3_directory=L"{SaveDir}/MP3";settings.root.clear();
    assert(history::ResolveMp3OutputRoot(settings).empty());
    std::puts("PASS: MP3 output roots, quoted-directory expansion, Unicode, slash normalization and invalid paths");
}
