dr_flac 0.13.3

Upstream: https://github.com/mackron/dr_libs
Pinned tag: flac-0.13.3
Commit: 69d777c482775858e8ea8a7b047c9bcd451febc8
Header: https://raw.githubusercontent.com/mackron/dr_libs/69d777c482775858e8ea8a7b047c9bcd451febc8/dr_flac.h
Header SHA-256: a35468f278f17cf9538ce189debf76a5854a77e139980f7b5185d67566a0c837
License SHA-256: dd1c647e6f767f8ff4b2dfae0fed314726600a01e0cf1ef556afddd5fa96ff15

Header and LICENSE are unmodified upstream files. Floggfy uses the MIT-0 option.
The isolated C implementation disables file I/O and Ogg FLAC. The C++ adapter
opens native FLAC from caller-owned memory with its budgeted allocator.
