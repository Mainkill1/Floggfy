/* Shared upstream C implementation for bounded header validation and block
   decoding. The C++ adapters supply their own bounded allocation arenas. */
#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_MAX_CHANNELS 8
#define STB_VORBIS_DIVIDES_IN_CODEBOOK
#include "../vendor/stb/stb_vorbis.c"
