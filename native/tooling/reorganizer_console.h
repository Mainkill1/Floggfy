#pragma once
#include "library_reorganizer.h"

namespace reorganizer {
// Returns -1 when stdin/stdout are redirected and a console cannot be used.
int RunInteractive(Options options);
void SetMusicFolder(Options& options);
}
