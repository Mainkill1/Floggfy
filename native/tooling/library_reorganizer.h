#pragma once
#include "../media/library_layout.h"
#include <filesystem>
#include <functional>

namespace reorganizer {
struct Result {
    size_t scanned=0,moved=0,consolidated=0,conflicts=0,preserved=0,failed=0;
    bool cancelled=false;
    std::filesystem::path last_failed;
};
enum class Phase {Scanning,Processing,Repairing,Complete};
struct Progress {
    Phase phase;
    Result result;
    size_t completed=0,total=0;
    std::filesystem::path source,destination;
    std::wstring action;
};
struct Options {
    std::filesystem::path root;
    history::MusicLayout layout=history::MusicLayout::Organized;
    std::wstring path_template;
    bool music_folder=false,track_numbers=false,preview=false;
    std::function<bool(const Progress&)> progress;
};
bool Run(const Options&,Result&,std::wstring& error);
}
