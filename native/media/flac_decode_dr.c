/* One implementation of the pinned native FLAC decoder, with no file I/O. */
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#include "../vendor/dr_flac/dr_flac.h"
