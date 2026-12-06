#include "../native/media/library_layout.h"
#include <cassert>
#include <cstdio>
using namespace history;
int main() {
    Catalog c;c.title=L"A/B: Song";c.artist=L"Album Artist";c.folder_artist=L"Album Artist";
    c.track_artist=L"Guest Artist";c.album=L"The Album";c.year=2024;c.track=3;c.disc=2;
    c.spotify_uri="spotify:track:AAAAAAAAAAAAAAAAAAAAAA";
    c.path_template=L"{AlbumArtist}/{Year} - {Album}/{TrackNumber} - {Title}";
    for(const auto preset:{MusicLayout::Organized,MusicLayout::ArtistAlbum,MusicLayout::Flat,MusicLayout::FlatArtist}) {
        c.music_layout=preset;
        assert(!HasMusicPathTemplate(c));
        auto without_template=c;without_template.path_template.clear();
        assert(RelativePath(c,L".ogg")==RelativePath(without_template,L".ogg"));
    }
    c.music_layout=static_cast<MusicLayout>(4);
    assert(RelativePath(c,L".flac")==L"Album Artist\\2024 - The Album\\03 - A-B- Song.flac");
    assert(OutputPath(L"D:\\Media",c,L".ogg",true,true)==L"D:\\Media\\Album Artist\\2024 - The Album\\03 - A-B- Song.ogg");
    assert(DuplicateOutputPath(L"D:\\Media",c,L".ogg",true,true)==L"D:\\Media\\Duplicates\\Album Artist\\2024 - The Album\\03 - A-B- Song [t-AAAAAAAAAA].ogg");
    c.path_template=L"{Artist}\\{DiscNumber}.{TrackNumber} - {Title}";
    assert(RelativePath(c,L".ogg",true)==L"Guest Artist\\02.03 - A-B- Song.ogg");
    c.path_template=L"{Title}";assert(UsesFlatMusicLayout(c));
    c.path_template=L"{Album}/{Title}";assert(!UsesFlatMusicLayout(c));
    c.path_template=L"{Year}/{AlbumArtist}/{Title}";c.year=0;c.folder_artist=L"";c.artist=L"";
    assert(RelativePath(c,L".ogg")==L"Unknown Year\\Unknown Artist\\A-B- Song.ogg");
    c.kind=MediaKind::Podcast;c.show=L"Show";
    assert(RelativePath(c,L".mp3")==L"Podcasts\\Show\\A-B- Song.mp3");
    c.kind=MediaKind::Music;c.artist=L"Artist";c.album=L"Album";c.title=L"CON";
    c.path_template=L"{Title}";assert(RelativePath(c,L".flac")==L"_CON.flac");
    c.title=L"../../escape";assert(RelativePath(c,L".ogg").find(L"..\\")==std::wstring::npos);
    for(const auto* invalid:{L"../{Title}",L"C:/{Title}",L"/{Title}",L"\\\\server\\{Title}",
                            L"{Album}//{Title}",L"{Unknown}",L"{Title",L"Title}",L"{Title}/",L"{Album}/../{Title}"}) {
        assert(!ValidMusicPathTemplate(invalid));c.path_template=invalid;
        assert(!HasMusicPathTemplate(c));
        assert(RelativePath(c,L".ogg").rfind(L"Music\\Artists\\",0)==0);
        assert(OutputPath(L"C:\\Music",c,L".ogg",true).rfind(L"C:\\Music\\Artists\\",0)==0);
    }
    std::puts("PASS: music path templates, explicit numbering, metadata fallbacks, duplicates, Windows sanitization and traversal rejection");
}
