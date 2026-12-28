#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
cxx=${CXX:-x86_64-w64-mingw32-g++}
floggfy_temp_win=$(cmd.exe /c echo %TEMP% 2>/dev/null | tr -d '\r')
floggfy_test_dir=$(mktemp -d "$(wslpath -u "$floggfy_temp_win")/floggfy-update-test.XXXXXX")
trap 'rm -rf "$floggfy_test_dir"' EXIT
"$cxx" -shared -Wl,--export-all-symbols tests/fixtures/update_hook_fixture.S \
    -o "$floggfy_test_dir/update-hook-fixture.dll"
minhook_objects=()
for source in buffer hook trampoline hde/hde64; do
    object="$floggfy_test_dir/minhook-${source//\//-}.o"
    x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -c \
        "native/vendor/minhook/src/$source.c" -o "$object"
    minhook_objects+=("$object")
done
"$cxx" -std=c++17 -O2 -Wall -Wextra -Werror -municode -static -static-libgcc -static-libstdc++ \
    tests/windows_update_blocker_test.cpp native/tooling/update_blocker.cpp \
    native/tooling/spotify_update_discovery.cpp "${minhook_objects[@]}" -lpsapi \
    -o "$floggfy_test_dir/test.exe"
"$floggfy_test_dir/test.exe" "$(wslpath -w "$floggfy_test_dir/update-hook-fixture.dll")"
"$floggfy_test_dir/test.exe" "$(wslpath -w "$floggfy_test_dir/update-hook-fixture.dll")" --missing-url
"$floggfy_test_dir/test.exe" "$(wslpath -w "$floggfy_test_dir/update-hook-fixture.dll")" --loader-return
"$floggfy_test_dir/test.exe" "$(wslpath -w "$floggfy_test_dir/update-hook-fixture.dll")" --spotx-url
"$floggfy_test_dir/test.exe" "$(wslpath -w "$floggfy_test_dir/update-hook-fixture.dll")" --hook-conflict
"$cxx" -std=c++17 -O2 -Wall -Wextra -Werror -municode -static-libgcc -static-libstdc++ \
    tests/windows_update_url_patch_test.cpp -lpsapi -o "$floggfy_test_dir/url-test.exe"
"$floggfy_test_dir/url-test.exe" "$(wslpath -w "$floggfy_test_dir/update-hook-fixture.dll")"
for scenario in spotx unknown-url; do
    "$floggfy_test_dir/url-test.exe" "$(wslpath -w "$floggfy_test_dir/update-hook-fixture.dll")" "--$scenario"
done
