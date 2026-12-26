#include "../native/media/mp3_stream.h"
#include "../native/media/mp3_header.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
using namespace history;
static thread_local long allocation_allowance=-1;
void* operator new(std::size_t size) {
    if(allocation_allowance==0)throw std::bad_alloc();
    if(allocation_allowance>0)--allocation_allowance;
    if(void* value=std::malloc(size?size:1))return value;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size){return ::operator new(size);}
__attribute__((noinline)) void operator delete(void* value) noexcept {std::free(value);}
__attribute__((noinline)) void operator delete[](void* value) noexcept {::operator delete(value);}
__attribute__((noinline)) void operator delete(void* value,std::size_t) noexcept {::operator delete(value);}
__attribute__((noinline)) void operator delete[](void* value,std::size_t) noexcept {::operator delete(value);}
static void check(bool value,const char* message){if(!value){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
static void syncsafe(uint8_t* out,size_t value) {
    out[0]=uint8_t(value>>21)&0x7f;out[1]=uint8_t(value>>14)&0x7f;
    out[2]=uint8_t(value>>7)&0x7f;out[3]=uint8_t(value)&0x7f;
}
static std::vector<uint8_t> id3(unsigned version,size_t payload) {
    std::vector<uint8_t> out(10);memcpy(out.data(),"ID3",3);out[3]=uint8_t(version);
    syncsafe(out.data()+6,payload);
    out.resize(10+payload,uint8_t(version));return out;
}
static std::vector<uint8_t> frame(uint8_t version_layer,uint8_t rate,unsigned length,uint8_t mode=0) {
    std::vector<uint8_t> out(length,0);out[0]=0xff;out[1]=version_layer;
    out[2]=rate;out[3]=mode;return out;
}
static void append(std::vector<uint8_t>& out,const std::vector<uint8_t>& bytes) {out.insert(out.end(),bytes.begin(),bytes.end());}
static void big(std::vector<uint8_t>& bytes,size_t at,uint32_t value) {
    bytes[at]=uint8_t(value>>24);bytes[at+1]=uint8_t(value>>16);
    bytes[at+2]=uint8_t(value>>8);bytes[at+3]=uint8_t(value);
}
static void xing(std::vector<uint8_t>& bytes,size_t at,uint32_t flags,uint32_t count,uint32_t length) {
    memcpy(bytes.data()+at,"Xing",4);big(bytes,at+4,flags);
    size_t field=at+8;if(flags&1){big(bytes,field,count);field+=4;}
    if(flags&2)big(bytes,field,length);
}
static std::vector<uint8_t> source(unsigned id3_version=3) {
    auto out=id3(id3_version,43);
    append(out,frame(0xfb,0x90,417));      // MPEG-1 Layer III, 128 kbps, 44.1 kHz.
    append(out,frame(0xfa,0xa2,523));      // VBR 160 kbps, padded, CRC present.
    append(out,frame(0xfb,0x90,417));
    return out;
}
static std::string field(const Tags& tags,const char* name) {
    for(const auto& item:tags.fields)if(item.first==name)return item.second;
    return {};
}
static size_t frame_count(const std::vector<uint8_t>& bytes,size_t audio_offset,const char* id) {
    size_t count=0;
    for(size_t at=10;at<audio_offset;) {
        check(audio_offset-at>=10,"complete output ID3 frame header");
        const size_t size=(size_t(bytes[at+4])<<21)|(size_t(bytes[at+5])<<14)|
                          (size_t(bytes[at+6])<<7)|bytes[at+7];
        check(size<=audio_offset-at-10,"complete output ID3 frame payload");
        if(!memcmp(bytes.data()+at,id,4))++count;
        at+=10+size;
    }
    return count;
}
static std::vector<uint8_t> frame_payload(const std::vector<uint8_t>& bytes,size_t audio_offset,const char* id) {
    for(size_t at=10;at+10<=audio_offset;) {
        size_t size=0;check(ReadId3Syncsafe(bytes.data()+at+4,size)&&size<=audio_offset-at-10,"bounded raw ID3 payload");
        if(!memcmp(bytes.data()+at,id,4))return {bytes.begin()+at+10,bytes.begin()+at+10+size};
        at+=10+size;
    }
    return {};
}
static std::vector<uint8_t> described_payload(const std::string& text) {
    std::vector<uint8_t> payload{3,'X','X','X',0};payload.insert(payload.end(),text.begin(),text.end());return payload;
}
static std::vector<uint8_t> with_raw_frame(const char* id,const std::vector<uint8_t>& payload,uint8_t format_flags=0) {
    const auto audio=frame(0xfb,0x90,417);
    Tags tags;tags.fields={{"HISTORY_COMPLETE_LISTEN","1"},{"HISTORY_CAPTURE","native compressed MP3 input"},{"HISTORY_SAMPLES","1152"}};
    std::vector<uint8_t> bytes;std::string error;
    check(MakeOwnedMp3(audio.data(),audio.size(),tags,bytes,error),"raw frame owned fixture");
    std::vector<uint8_t> raw(10);memcpy(raw.data(),id,4);syncsafe(raw.data()+4,payload.size());raw[9]=format_flags;append(raw,payload);
    size_t size=0;check(ReadId3Syncsafe(bytes.data()+6,size),"raw frame initial tag size");
    bytes.insert(bytes.begin()+10,raw.begin(),raw.end());syncsafe(bytes.data()+6,size+raw.size());return bytes;
}
static void described_frame_validation() {
    for(const auto* id:{"USLT","COMM"})for(const auto& payload:std::vector<std::vector<uint8_t>>{
        {},{3,'e','n','g'},{3,'e','n','g','x'},{3,'e','0','g',0,'x'},
        {3,'e','n','g',0,0xc0,0x80},{3,'e','n','g',0xed,0xa0,0x80,0,'x'},
        {3,'e','n','g',0,'a',0,'b'},{4,'e','n','g',0,'x'}}) {
        const auto bytes=with_raw_frame(id,payload);Mp3Info info;Tags tags;std::string error;
        check(InspectOwnedMp3Result(bytes.data(),bytes.size(),info,tags,error)==Mp3InspectionResult::Invalid&&!error.empty(),
              "malformed UTF-8 language/descriptor/text framing is rejected");
    }
    for(const auto* key:{"LYRICS","COMMENT"})for(const auto& value:{std::string("a\0b",3),std::string("\xc0\x80")}) {
        const auto bytes=source();Tags tags;tags.fields={{key,value}};std::vector<uint8_t> owned;std::string error;
        check(!MakeOwnedMp3(bytes.data(),bytes.size(),tags,owned,error)&&owned.empty()&&!error.empty(),
              "new described frames never emit invalid UTF-8 or embedded NUL text");
    }
    // These encodings were previously opaque. New recognition must not disable
    // an older owned recording or make Saved-date insertion rewrite its bytes.
    for(const auto* id:{"USLT","COMM","TPOS","TSRC","TPUB","TCOM","TCOP","TLAN","TPE4","TPE3","TSSE"})
        for(unsigned encoding:{0u,1u,2u}) {
            const bool described=!strcmp(id,"USLT")||!strcmp(id,"COMM");
            std::vector<uint8_t> payload{uint8_t(encoding)};
            if(described)payload.insert(payload.end(),{'e','n','g'});
            if(encoding==1)payload.insert(payload.end(),{0xff,0xfe});
            if(described) {
                payload.push_back(0);if(encoding)payload.push_back(0);
                if(encoding==1)payload.insert(payload.end(),{0xff,0xfe});
            }
            if(encoding==2)payload.push_back(0);
            payload.push_back(!strcmp(id,"TPOS")?'2':'x');if(encoding==1)payload.push_back(0);
            const auto bytes=with_raw_frame(id,payload);Mp3Info before,after;Tags tags;std::string error;
            check(InspectOwnedMp3Result(bytes.data(),bytes.size(),before,tags,error)==Mp3InspectionResult::Valid,
                  "newly recognized Latin1/UTF16 frames retain prior opaque compatibility");
            std::vector<uint8_t> updated;
            check(AddMp3TextFrame(bytes,"HISTORY_SAVED_UTC","2026-12-25T12:00:00Z",updated)&&
                InspectOwnedMp3Result(updated.data(),updated.size(),after,tags,error)==Mp3InspectionResult::Valid&&
                field(tags,"HISTORY_SAVED_UTC")=="2026-12-25T12:00:00Z","Saved-date backfill accepts legacy opaque encodings");
            check(std::equal(bytes.begin()+10,bytes.end(),updated.begin()+10+updated.size()-bytes.size())&&
                before.audio_size==after.audio_size,"Saved-date insertion preserves every original frame and audio byte");
        }
    for(const auto* key:{"LYRICS","UNSYNCEDLYRICS","COMMENT","DISCNUMBER"}) {
        std::vector<uint8_t> payload{3};payload.insert(payload.end(),key,key+strlen(key));payload.push_back(0);
        payload.insert(payload.end(),{'l','e','g','a','c','y'});
        const auto bytes=with_raw_frame("TXXX",payload);Mp3Info info;Tags tags;std::string error;
        check(InspectOwnedMp3Result(bytes.data(),bytes.size(),info,tags,error)==Mp3InspectionResult::Valid&&field(tags,key)=="legacy",
              "legacy custom text field names retain their original reader semantics");
    }
    for(const auto* id:{"USLT","COMM","TPUB","TPOS"}) {
        std::vector<uint8_t> payload{7,3}; // Group ID precedes the encoded frame body.
        if(!strcmp(id,"USLT")||!strcmp(id,"COMM"))payload.insert(payload.end(),{'e','n','g',0});
        payload.push_back('x');
        const auto bytes=with_raw_frame(id,payload,0x40);Mp3Info info;Tags tags;std::string error;
        check(InspectOwnedMp3Result(bytes.data(),bytes.size(),info,tags,error)==Mp3InspectionResult::Valid,
              "newly recognized grouped frames retain prior opaque compatibility");
        std::vector<uint8_t> updated;
        check(AddMp3TextFrame(bytes,"HISTORY_SAVED_UTC","2026-12-25T12:00:00Z",updated)&&
            InspectOwnedMp3Result(updated.data(),updated.size(),info,tags,error)==Mp3InspectionResult::Valid&&
            std::equal(bytes.begin()+10,bytes.end(),updated.begin()+10+updated.size()-bytes.size()),
            "Saved-date insertion preserves grouped frame headers, group IDs and audio exactly");
    }
}
static void standard_metadata() {
    const auto bytes=source();
    const std::string words="Synthetic transcript\nUTF-8: \xe9\x9f\xb3\xe6\xa5\xbd";
    Tags tags;tags.fields={{"LYRICS",words},{"UNSYNCEDLYRICS",words},{"COMMENT","Synthetic comment\n\xc3\xa9"},
        {"TRACKNUMBER","4"},{"TRACKTOTAL","12"},{"DISCNUMBER","2"},{"DISCTOTAL","3"},
        {"ISRC","TEST00000001"},{"PUBLISHER","Fixture publisher"},{"COMPOSER","Fixture composer"},
        {"COPYRIGHT","2026 Fixture"},{"LANGUAGE","eng"},{"REMIXER","Fixture remixer"},
        {"CONDUCTOR","Fixture conductor"},{"ENCODER","Synthetic fixture encoder"},
        {"HISTORY_CAPTURE","native compressed MP3 input"},{"DATE","2026-12-25"},{"YEAR","2026"}};
    std::vector<uint8_t> owned;std::string error;Mp3Info info;Tags inspected;
    check(MakeOwnedMp3(bytes.data(),bytes.size(),tags,owned,error)&&
        InspectOwnedMp3Result(owned.data(),owned.size(),info,inspected,error)==Mp3InspectionResult::Valid,"standard metadata round trip");
    check(frame_count(owned,info.audio_offset,"USLT")==1&&
        frame_payload(owned,info.audio_offset,"USLT")==described_payload(words),"one UTF-8 USLT with language and empty terminated descriptor");
    check(frame_payload(owned,info.audio_offset,"COMM")==described_payload(field(tags,"COMMENT")),"COMM has language and empty terminated descriptor");
    for(const auto& mapping:std::vector<std::pair<const char*,const char*>>{
        {"DISCNUMBER","TPOS"},{"ISRC","TSRC"},{"PUBLISHER","TPUB"},{"COMPOSER","TCOM"},
        {"COPYRIGHT","TCOP"},{"LANGUAGE","TLAN"},{"REMIXER","TPE4"},{"CONDUCTOR","TPE3"},{"ENCODER","TSSE"}}) {
        auto expected=field(tags,mapping.first);if(!strcmp(mapping.first,"DISCNUMBER"))expected="2/3";
        std::vector<uint8_t> payload{3};payload.insert(payload.end(),expected.begin(),expected.end());
        check(frame_count(owned,info.audio_offset,mapping.second)==1&&frame_payload(owned,info.audio_offset,mapping.second)==payload,
              "standard field uses its assigned ID3 text frame");
        check(field(inspected,mapping.first)==field(tags,mapping.first),"standard field reader round trip");
    }
    check(frame_payload(owned,info.audio_offset,"TRCK")==std::vector<uint8_t>({3,'4','/','1','2'})&&
        field(inspected,"TRACKNUMBER")=="4"&&field(inspected,"TRACKTOTAL")=="12"&&field(inspected,"DISCTOTAL")=="3",
        "track and disc totals use standard number/total composites");
    check(frame_count(owned,info.audio_offset,"TXXX")==1&&frame_count(owned,info.audio_offset,"TDRC")==1&&
        field(inspected,"HISTORY_CAPTURE")==field(tags,"HISTORY_CAPTURE")&&field(inspected,"LYRICS")==words&&
        field(inspected,"COMMENT")==field(tags,"COMMENT"),"technical custom fields remain TXXX without duplicate lyrics or dates");
    check(info.audio_size==bytes.size()-53&&!memcmp(owned.data()+info.audio_offset,bytes.data()+53,info.audio_size),"standard metadata leaves every audio byte unchanged");
    tags.fields={{"LYRICS",words},{"UNSYNCEDLYRICS","Distinct original text"}};
    check(MakeOwnedMp3(bytes.data(),bytes.size(),tags,owned,error)&&
        InspectOwnedMp3Result(owned.data(),owned.size(),info,inspected,error)==Mp3InspectionResult::Valid&&
        frame_count(owned,info.audio_offset,"USLT")==1&&field(inspected,"LYRICS")==words&&
        field(inspected,"UNSYNCEDLYRICS")=="Distinct original text","different genuine lyric aliases retain both values without duplicate USLT identities");
    tags.fields={{"UNSYNCEDLYRICS",words}};
    check(MakeOwnedMp3(bytes.data(),bytes.size(),tags,owned,error)&&
        InspectOwnedMp3Result(owned.data(),owned.size(),info,inspected,error)==Mp3InspectionResult::Valid&&
        frame_count(owned,info.audio_offset,"USLT")==1&&field(inspected,"LYRICS")==words,"unsynced alias alone uses standard USLT");
}
int main() {
    standard_metadata();
    described_frame_validation();
    {
        const auto bytes=source();
        const std::vector<std::vector<std::pair<std::string,std::string>>> dates{
            {{"YEAR","1999"},{"DATE","2024-07-23"}},
            {{"DATE","2024-07-23"},{"YEAR","1999"}},
            {{"YEAR","2024"}},
            {{"DATE",""},{"YEAR","2024"}},
            {{"DATE","2024-07-23"},{"DATE","2024-07-23"},{"YEAR","2024"}}
        };
        for(size_t i=0;i<dates.size();++i) {
            Tags tags;tags.fields=dates[i];
            tags.fields.insert(tags.fields.end(),{{"TITLE","Episode"},{"CUSTOM","one"},{"CUSTOM","TDRC two"}});
            std::vector<uint8_t> owned;std::string error;Mp3Info info;Tags inspected;
            check(MakeOwnedMp3(bytes.data(),bytes.size(),tags,owned,error)&&
                  InspectOwnedMp3Result(owned.data(),owned.size(),info,inspected,error)==Mp3InspectionResult::Valid,"date fixture round trip");
            check(frame_count(owned,info.audio_offset,"TDRC")==1,"DATE and YEAR produce exactly one TDRC frame");
            check(field(inspected,"DATE")==((i==2||i==3)?"2024":"2024-07-23"),
                  "full DATE takes precedence regardless of order; absent or empty DATE falls back to YEAR");
            check(info.audio_size==bytes.size()-53&&!memcmp(owned.data()+info.audio_offset,bytes.data()+53,info.audio_size),
                  "date selection preserves every compressed audio byte");
            check(inspected.fields.size()==4&&field(inspected,"TITLE")=="Episode"&&
                  inspected.fields[2]==std::make_pair(std::string("CUSTOM"),std::string("one"))&&
                  inspected.fields[3]==std::make_pair(std::string("CUSTOM"),std::string("TDRC two")),
                  "date selection preserves duplicate custom tags and title");
            if(i==2) {
                for(auto& item:inspected.fields)if(item.first=="DATE")item.second="2024-07-23";
                inspected.fields.emplace_back("YEAR","2024");
                std::vector<uint8_t> upgraded;Tags reread;Mp3Info updated;
                check(MakeOwnedMp3(owned.data(),owned.size(),inspected,upgraded,error)&&
                      InspectOwnedMp3Result(upgraded.data(),upgraded.size(),updated,reread,error)==Mp3InspectionResult::Valid,"owned year-only MP3 date rewrite");
                check(frame_count(upgraded,updated.audio_offset,"TDRC")==1&&field(reread,"DATE")=="2024-07-23",
                      "rewriting an owned year-only MP3 retains one full-date frame");
                check(reread.fields.size()==4&&reread.fields[2]==inspected.fields[2]&&reread.fields[3]==inspected.fields[3]&&
                      updated.audio_size==info.audio_size&&!memcmp(upgraded.data()+updated.audio_offset,owned.data()+info.audio_offset,info.audio_size),
                      "date rewrite preserves custom tags and compressed audio");
            }
        }
    }
    // Literal encoder offsets: CRC protection does not move the Xing marker.
    for(const auto fixture: {std::array<unsigned,5>{0xfa,0x90,417,0,36},
                            {0xfb,0x90,417,0xc0,21},
                            {0xf2,0x80,208,0,21},
                            {0xf3,0x80,208,0xc0,13},
                            {0xe2,0x40,208,0xc0,13}}) {
        auto bytes=frame(uint8_t(fixture[0]),uint8_t(fixture[1]),fixture[2],uint8_t(fixture[3]));
        xing(bytes,fixture[4],3,1,fixture[2]*2);
        append(bytes,frame(uint8_t(fixture[0]),uint8_t(fixture[1]),fixture[2],uint8_t(fixture[3])));
        Mp3Info info;std::string error;
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error)&&info.DeclaredComplete()&&
              info.declared_frames==2&&info.declared_bytes==fixture[2]*2,
              "Xing count recognized at encoder offset for CRC, mono and MPEG versions");
    }
    {
        auto bytes=frame(0xfb,0x90,417);xing(bytes,36,2,0,834);
        Mp3Info info;std::string error;
        check(!InspectMp3Source(bytes.data(),bytes.size(),info,error),"byte-only Xing rejects an aligned partial source");
        append(bytes,frame(0xfb,0x90,417));
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error)&&info.DeclaredComplete()&&
              !info.declared_frames&&info.declared_bytes==834,"byte-only Xing completes at exact declared byte length");
    }
    {
        auto declared=frame(0xfb,0x90,417);
        std::memcpy(declared.data()+36,"Xing",4);declared[43]=1;declared[47]=3;
        append(declared,frame(0xfb,0x90,417));
        Mp3Info info;std::string error;
        check(!InspectMp3Source(declared.data(),declared.size(),info,error),
            "a frame-aligned prefix shorter than its declared Xing count is incomplete");
        append(declared,frame(0xfb,0x90,417));append(declared,frame(0xfb,0x90,417));
        check(InspectMp3Source(declared.data(),declared.size(),info,error)&&info.DeclaredComplete(),
            "the informational frame and all three declared audio frames complete the source");
    }
    for(unsigned version:{2u,3u,4u}) {
        auto bytes=source(version);Mp3Info info;std::string error;
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error),"ID3v2.2/v2.3/v2.4 source accepted");
        check(error.empty()&&info.rate==44100&&info.channels==2&&info.samples==3456&&
              info.frames==3&&info.audio_offset==53&&info.audio_size==1357,"literal MPEG-1 timing and audio range");
        Tags tags;tags.fields={{"TITLE","Legacy source"}};
        std::vector<uint8_t> owned;Mp3Info saved;Tags inspected;
        check(MakeOwnedMp3(bytes.data(),bytes.size(),tags,owned,error)&&
              InspectOwnedMp3Result(owned.data(),owned.size(),saved,inspected,error)==Mp3InspectionResult::Valid&&
              owned[3]==4&&saved.audio_size==info.audio_size&&
              !memcmp(owned.data()+saved.audio_offset,bytes.data()+info.audio_offset,info.audio_size),
              "source tag versions normalize to owned ID3v2.4 without changing compressed audio");
    }
    {
        auto bytes=frame(0xf3,0x80,208,0xc0); // MPEG-2 Layer III, 64 kbps, 22.05 kHz mono.
        append(bytes,frame(0xf3,0x82,209,0xc0));
        Mp3Info info;std::string error;
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error)&&info.rate==22050&&
              info.channels==1&&info.samples==1152&&info.frames==2,"MPEG-2 mono padding");
    }
    {
        auto bytes=frame(0xe3,0x40,208); // MPEG-2.5 Layer III, 32 kbps, 11.025 kHz.
        Mp3Info info;std::string error;
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error)&&info.rate==11025&&
              info.channels==2&&info.samples==576,"MPEG-2.5 timing");
    }
    {
        auto bytes=source();std::vector<uint8_t> audio(bytes.begin()+53,bytes.end());
        std::vector<uint8_t> id3v1(128,0);memcpy(id3v1.data(),"TAG",3);append(bytes,id3v1);
        Tags tags;tags.fields={{"TITLE","Episode"},{"ARTIST","Publisher"},{"ALBUM","Show"},
            {"SPOTIFY_URI","spotify:episode:0000000000000000000001"},
            {"HISTORY_COMPLETE_LISTEN","1"},{"HISTORY_CAPTURE","native compressed MP3 input"},
            {"HISTORY_MEDIA_DURATION","0.078367"},{"HISTORY_SAMPLES","3456"},
            {"CUSTOM","one"},{"CUSTOM","two"}};
        std::vector<uint8_t> owned;std::string error;
        check(MakeOwnedMp3(bytes.data(),bytes.size(),tags,owned,error),"owned MP3 construction");
        Mp3Info info;Tags inspected;
        check(InspectOwnedMp3Result(owned.data(),owned.size(),info,inspected,error)==Mp3InspectionResult::Valid,"owned MP3 inspection");
        check(field(inspected,"TITLE")=="Episode"&&field(inspected,"ARTIST")=="Publisher"&&
              field(inspected,"ALBUM")=="Show"&&field(inspected,"SPOTIFY_URI")=="spotify:episode:0000000000000000000001"&&
              field(inspected,"HISTORY_COMPLETE_LISTEN")=="1"&&field(inspected,"HISTORY_CAPTURE")=="native compressed MP3 input",
              "owned identity fields round trip");
        check(info.audio_size==audio.size()&&owned.size()>=audio.size()&&
              !memcmp(owned.data()+info.audio_offset,audio.data(),audio.size()),"every MP3 audio byte retained exactly");

        Tags rich=tags;for(unsigned i=0;i<24;++i)rich.fields.push_back({"FIELD_"+std::to_string(i),std::string(64,'a'+i%26)});
        rich.cover.assign(4096,0x5a);
        check(MakeOwnedMp3(bytes.data(),bytes.size(),rich,owned,error),"allocation fixture construction");
        bool rejected=false,completed=false;
        for(long fault=0;fault<128&&!completed;++fault) {
            Mp3Info fault_info;Tags partial;std::string fault_error;
            allocation_allowance=fault;const auto result=InspectOwnedMp3Result(owned.data(),owned.size(),fault_info,partial,fault_error);
            allocation_allowance=-1;
            const bool ok=result==Mp3InspectionResult::Valid;
            if(!ok) {
                rejected=true;
                check(result==Mp3InspectionResult::ResourceFailure,
                      "allocation failure remains distinguishable from corrupt MP3 input");
                check(partial.fields.empty()&&partial.cover.empty()&&!fault_info.frames,
                      "allocation failure never exposes partially trusted MP3 metadata");
            } else completed=true;
        }
        check(rejected&&completed,"every owned-MP3 parser allocation is contained before eventual success");

        auto changed=frame(0xfb,0x90,417);append(changed,frame(0xf3,0x80,208));
        Mp3Info failed_info;std::string failed_error;
        allocation_allowance=0;const bool failed=InspectMp3Source(changed.data(),changed.size(),failed_info,failed_error);
        allocation_allowance=-1;
        check(!failed&&!failed_info.frames,"error-message allocation failure is contained by the parser boundary");
    }
    const auto reject=[](std::vector<uint8_t> bytes,const char* message) {
        Mp3Info info;std::string error;check(!InspectMp3Source(bytes.data(),bytes.size(),info,error)&&!error.empty(),message);
    };
    {
        auto bytes=frame(0xfb,0x90,417);xing(bytes,36,15,1,834);
        append(bytes,frame(0xfb,0x90,417));Mp3Info info;std::string error;
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error)&&info.DeclaredComplete(),
              "Xing optional TOC and quality fields retain exact frame and byte declarations");
        bytes[36]='I';bytes[37]='n';bytes[38]='f';bytes[39]='o';
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error)&&info.DeclaredComplete(),"Info declaration uses Xing field layout");
        append(bytes,frame(0xfb,0x90,417));reject(std::move(bytes),"extra full frame exceeds Xing declaration");
    }
    for(unsigned flags:{1u,2u,16u}) {
        auto bytes=frame(0xfb,0x90,417);xing(bytes,36,flags,0,0);
        reject(std::move(bytes),"zero declared counts and reserved Xing flags rejected");
    }
    {
        auto bytes=frame(0xfb,0x90,417);xing(bytes,36,1,0xffffffffu,0);
        reject(std::move(bytes),"oversized Xing frame declaration rejected");
        bytes=frame(0xfb,0x90,417);xing(bytes,36,2,0,416);
        reject(std::move(bytes),"Xing bytes cannot be smaller than the informational frame");
        bytes=frame(0xfb,0x90,417);xing(bytes,36,2,0,0xffffffffu);
        reject(std::move(bytes),"Xing bytes cannot exceed the maximum supported source size");
        bytes=frame(0xf3,0x10,26);memcpy(bytes.data()+21,"Xing",4);
        reject(std::move(bytes),"Xing marker with truncated flags is rejected rather than treated as uncounted");
        bytes=frame(0xf3,0x14,24,0xc0);memcpy(bytes.data()+13,"Xing",4);big(bytes,17,1);
        reject(std::move(bytes),"Xing flagged frame count cannot cross the first frame boundary");
        bytes=frame(0xf3,0x10,26,0xc0);xing(bytes,13,1,1,0);big(bytes,17,3);
        reject(std::move(bytes),"Xing flagged byte count cannot cross the first frame boundary");
        bytes=frame(0xf3,0x20,52);xing(bytes,21,4,0,0);
        reject(std::move(bytes),"Xing optional TOC cannot extend past first frame");
    }
    {
        auto bytes=frame(0xfb,0x90,417);memcpy(bytes.data()+36,"VBRI",4);bytes[41]=1;
        big(bytes,46,834);big(bytes,50,2);append(bytes,frame(0xfb,0x90,417));
        Mp3Info info;std::string error;
        check(InspectMp3Source(bytes.data(),bytes.size(),info,error)&&info.DeclaredComplete()&&
              info.declared_frames==2&&info.declared_bytes==834,"VBRI version-one count includes first physical frame");
        auto partial=bytes;partial.resize(417);reject(std::move(partial),"VBRI aligned prefix is incomplete");
        auto bad=bytes;bad[41]=2;reject(std::move(bad),"unsupported VBRI version cannot authorize completion");
        bad=bytes;big(bad,50,0);reject(std::move(bad),"zero VBRI frame declaration rejected");
        bad=bytes;big(bad,46,833);reject(std::move(bad),"VBRI declared byte length checked independently of frame count");
        bad=bytes;big(bad,46,0xffffffffu);reject(std::move(bad),"oversized VBRI byte declaration rejected");
        bad=frame(0xf3,0x20,52);memcpy(bad.data()+36,"VBRI",4);bad[41]=1;
        reject(std::move(bad),"VBRI declaration truncated within a complete first frame rejected");
    }
    auto truncated=source();truncated.pop_back();reject(std::move(truncated),"truncated frame rejected");
    auto junk=source();junk.insert(junk.begin()+53+417,0);reject(std::move(junk),"junk between frames rejected");
    reject(frame(0xeb,0x90,417),"reserved MPEG version rejected");
    reject(frame(0xfd,0x90,417),"non-Layer-III frame rejected");
    reject(frame(0xfb,0x00,417),"free bitrate rejected");
    reject(frame(0xfb,0xf0,417),"reserved bitrate rejected");
    reject(frame(0xfb,0x9c,417),"reserved sample rate rejected");
    auto changed=frame(0xfb,0x90,417);append(changed,frame(0xf3,0x80,208));reject(std::move(changed),"format change rejected");
    auto bad_id3=id3(4,0);bad_id3[6]=0x80;append(bad_id3,frame(0xfb,0x90,417));reject(std::move(bad_id3),"invalid synchsafe ID3 size rejected");
    auto bad_legacy=source(2);bad_legacy[5]=0x20;reject(std::move(bad_legacy),"reserved ID3v2.2 flags rejected");
    reject(source(5),"unknown ID3 tag version rejected");
    std::puts("PASS: strict MP3 frame validation, ID3v2.2/v2.3/v2.4 source handling and exact owned audio retention");
}
