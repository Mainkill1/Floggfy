#pragma once
#include "../tooling/history_settings.h"
#include "../tooling/directory_template.h"

namespace history {
inline std::wstring ResolveMp3OutputRoot(const Settings& settings) {
    if(!settings.mp3_separate_directory)return settings.root;
    return ResolveDirectoryTemplate(settings.mp3_directory,settings.root).native();
}
}
