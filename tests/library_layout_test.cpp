#include "../native/media/library_layout.h"
#include <cstdio>
#include <cstdlib>
using namespace history;
static void check(bool b,const char* n) { if(!b) { std::fprintf(stderr,"FAIL: %s\n",n); std::exit(1); } }
static bool ends(const std::wstring& value,const std::wstring& suffix) {
    return value.size()>=suffix.size()&&value.compare(value.size()-suffix.size(),suffix.size(),suffix)==0;
}
#ifdef FLOGGFY_SONG_SHORTCUT_TEST
int RunLibraryLayoutTests() {
#else
int main() {
#endif
    Catalog c; c.artist=L"Test/Artist"; c.album=L"Test Album"; c.title=L"Test Track"; c.track=1;
    check(RelativePath(c,L".ogg")==L"Music\\Artists\\Test-Artist\\Test Album\\Test Track.ogg",
          "artist album layout without year or filename timestamp");
    check(OutputPath(L"C:\\Users\\TestUser\\Music",c,L".ogg",true)==L"C:\\Users\\TestUser\\Music\\Artists\\Test-Artist\\Test Album\\Test Track.ogg","default Music folder avoids duplicate Music directory");
    check(OutputPath(L"D:\\Media\\",c,L".ogg")==L"D:\\Media\\Music\\Artists\\Test-Artist\\Test Album\\Test Track.ogg","custom Media root retains hierarchy");
    const std::wstring long_prefix(99,L'A');
    auto legacy=c;
    legacy.album=long_prefix+L". Album";
    legacy.title=long_prefix+L" Track";
    check(OutputPath(L"D:\\Media",legacy,L".ogg")==L"D:\\Media\\Music\\Artists\\Test-Artist\\"+
          long_prefix+L".\\"+long_prefix+L" .ogg",
          "organized layout finds 1.4.2 names with punctuation at the truncation boundary");
    legacy.music_layout=MusicLayout::Custom;
    legacy.path_template=L"{Album}/{Title}";
    check(RelativePath(legacy,L".ogg")==long_prefix+L"\\"+long_prefix+L".ogg",
          "custom templates trim punctuation exposed by truncation");
    legacy.kind=MediaKind::Podcast;
    legacy.show=c.album;
    check(RelativePath(legacy,L".mp3")==L"Podcasts\\Test Album\\"+long_prefix+L" .mp3",
          "podcasts keep 1.4.2 truncated filenames when custom music templates are enabled");
    c.spotify_uri="spotify:track:0000000000000000000001";
    check(DuplicateOutputPath(L"C:\\Users\\TestUser\\Music",c,L".ogg",true)==
          L"C:\\Users\\TestUser\\Music\\Duplicates\\Artists\\Test-Artist\\Test Album\\Test Track [t-0000000001].ogg",
          "same-name UID conflict uses duplicate root and compact track identifier");
    check(DuplicateOutputPath(L"D:\\Media\\",c,L".flac")==
          L"D:\\Media\\Duplicates\\Music\\Artists\\Test-Artist\\Test Album\\Test Track [t-0000000001].flac",
          "custom hierarchy remains beneath duplicate root");
    const auto duplicate=DuplicateOutputPath(L"D:\\Media",c,L".ogg");
    const auto component=duplicate.substr(duplicate.find_last_of(L'\\')+1);
    check(component.size()<=104 && ends(component,L" [t-0000000001].ogg"),
          "duplicate filename preserves compact identifier within title and extension budget");
    auto invalid=c;invalid.spotify_uri="spotify:track:short";
    const auto unresolved=DuplicateOutputPath(L"D:\\Media",invalid,L".ogg");
    check(unresolved.find(L"\\Duplicates\\Music\\Artists\\")!=std::wstring::npos&&
          unresolved.find(L"Test Track [no-id-")!=std::wstring::npos,
          "invalid track identity gets an explicit missing-ID duplicate name");
    invalid.spotify_uri.clear();
    check(DuplicateOutputPath(L"D:\\Media",invalid,L".ogg")==
          L"D:\\Media\\Duplicates\\Music\\Artists\\Test-Artist\\Test Album\\Test Track [no-id-4fd7d61a57324c22].ogg",
          "missing ID has a stable catalog hash independent of platform wchar size");
    check(DuplicateOutputPath(L"D:\\Media",invalid,L".ogg")==unresolved,
          "missing and malformed IDs use the same stable catalog fallback");
    const auto lookup_paths=DuplicateLookupPaths(L"D:\\Media",c,L".ogg");
    check(lookup_paths.size()==4&&lookup_paths.back()==unresolved&&DuplicateOutputPaths(L"D:\\Media",c,L".ogg").size()==3,
          "ID enrichment discovers the no-ID home without adding a no-ID write target");
    auto changed=invalid;changed.disc=2;
    check(DuplicateOutputPath(L"D:\\Media",changed,L".ogg")!=unresolved,
          "disc identity distinguishes unresolved collision names");
    invalid.title=std::wstring(120,L'\u97f3');
    const auto no_id=DuplicateOutputPath(L"D:\\Media",invalid,L".flac",false,true);
    const auto no_id_component=no_id.substr(no_id.find_last_of(L'\\')+1);
    check(no_id_component.size()==105&&no_id_component.rfind(L"01 - ",0)==0&&
          no_id_component.find(L" [no-id-")!=std::wstring::npos&&ends(no_id_component,L"].flac"),
          "long unresolved title retains numbering and marker inside the stem budget");
    auto long_name=c;long_name.title=std::wstring(120,L'\u97f3');
    const auto long_paths=DuplicateOutputPaths(L"D:\\Media",long_name,L".m4a");
    check(long_paths.size()==3,"duplicate namespace exposes compact, expanded and full identifiers");
    const auto& long_duplicate=long_paths.front();
    const auto long_component=long_duplicate.substr(long_duplicate.find_last_of(L'\\')+1);
    check(long_component.size()<=104 && ends(long_component,L" [t-0000000001].m4a"),
          "long Unicode title is shortened without dropping stable identity");
    const auto expanded_component=long_paths[1].substr(long_paths[1].find_last_of(L'\\')+1);
    const auto full_component=long_paths[2].substr(long_paths[2].find_last_of(L'\\')+1);
    check(expanded_component.size()<=104&&ends(expanded_component,L" [t-00000000000001].m4a"),
          "expanded identifier remains inside the filename stem budget");
    check(full_component.size()<=104&&ends(full_component,L" [t-0000000000000000000001].m4a"),
          "full identifier remains inside the filename stem budget");
    c.spotify_uri.clear();
    auto first_disc=RelativePath(c,L".flac"); c.disc=2;
    check(RelativePath(c,L".flac")==first_disc,"disc stays in metadata; identity collision handling disambiguates files"); c.disc=0;
    c.kind=MediaKind::Compilation;
    check(RelativePath(c,L".ogg")==L"Music\\Compilations\\Test Album\\Test Track.ogg","compilation routing");
    c.kind=MediaKind::Soundtrack;
    check(RelativePath(c,L".ogg").find(L"Music\\Soundtracks\\")==0,"soundtrack routing");
    c.kind=MediaKind::VariousArtists;
    check(RelativePath(c,L".ogg").find(L"Music\\Various Artists\\")==0,"various artist routing");
    c.kind=MediaKind::Audiobook; c.author=L"Author"; c.series=L"Series"; c.book=L"Book";
    check(RelativePath(c,L".flac")==L"Audiobooks\\Author\\Series\\Book\\Test Track.flac","book series routing");
    c.kind=MediaKind::Podcast; c.show=L"Podcast Name"; c.episode_year=0; c.track=0;
    check(RelativePath(c,L".mp3")==L"Podcasts\\Podcast Name\\Test Track.mp3","podcasts use a dedicated show folder");
    c.kind=MediaKind::MusicVideo;
    check(RelativePath(c,L".ogg")==L"Music Videos\\Test Track.ogg","music video routing");
    c.kind=MediaKind::Concert;
    check(RelativePath(c,L".ogg")==L"Concerts\\Test Track.ogg","concert routing");
    c.kind=MediaKind::Music; c.artist=L".."; c.album=L"CON"; c.title=L"../bad:name";
    auto path=RelativePath(c,L".ogg");
    check(path.find(L"..\\")==std::wstring::npos && path.find(L":")==std::wstring::npos && path.find(L"\\CON\\")==std::wstring::npos,
          "path traversal and reserved Windows names prevented");
    Quality high{Codec::Vorbis,44100,2,0,320000},low{Codec::Vorbis,44100,2,0,160000};
    check(HigherQuality(high,low),"higher Vorbis bitrate upgrades");
    check(!HigherQuality(low,high) && !HigherQuality(high,high),"equal or better existing Vorbis skipped");
    Quality flac{Codec::Flac,44100,2,16,0},hires{Codec::Flac,48000,2,24,0};
    check(HigherQuality(flac,high) && !HigherQuality(high,flac),"lossless existing file prevents Vorbis downgrade");
    check(HigherQuality(hires,flac) && !HigherQuality(flac,hires),"FLAC resolution upgrades");
    check(!HigherQuality(Quality{Codec::Vorbis,44100,2,0,0},high),"unknown encoding quality cannot replace file");
    std::puts("PASS: requested media hierarchy, stable names and conservative quality comparison");
    return 0;
}
