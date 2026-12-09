#include "metadata_update_core.h"
#include "aac_stream.h"
#include "flac_history_core.h"
#include "marked_recording.h"
#include "mp3_stream.h"
#include "vorbis_comments.h"
#include <algorithm>
#include <set>
namespace history {
namespace {
bool Words(const std::string& value) {return value.find_first_not_of(" \r\n\t")!=std::string::npos;}
std::string Value(const Tags& tags,const std::string& key) {
    for(const auto& field:tags.fields)if(CommentKey(field.first)==key && Words(field.second))return field.second;
    return {};
}
bool TextKey(const std::string& key) {
    if(key.empty())return false;
    for(unsigned char c:key)if(c<32 || c>125 || c=='=')return false;
    return true;
}
std::string Year(const std::string& date) {
    if(date.size()<4)return {};
    for(unsigned i=0;i<4;++i)if(date[i]<'0' || date[i]>'9')return {};
    return date.substr(0,4)=="0000" ? std::string{} : date.substr(0,4);
}
void ReleaseDateDelta(const Tags& existing,const Tags& incoming,Tags& delta) {
    auto date=Value(existing,"DATE");
    const auto old_year=Value(existing,"YEAR");
    if(date.empty()) {
        const auto candidate=Value(incoming,"DATE");
        const auto candidate_year=Year(candidate);
        if(!candidate.empty() && (old_year.empty() || (!candidate_year.empty() && candidate_year==Year(old_year)))) {
            date=candidate;delta.fields.emplace_back("DATE",candidate);
        }
    }
    if(old_year.empty()) {
        auto year=Year(date);
        if(year.empty())year=Year(Value(incoming,"YEAR"));
        if(!year.empty())delta.fields.emplace_back("YEAR",year);
    }
}
void LyricsDelta(const Tags& existing,const Tags& incoming,Tags& delta) {
    bool old_words=false;
    for(const auto& field:existing.fields) {
        const auto key=CommentKey(field.first);
        if(key!="LYRICS" && key!="UNSYNCEDLYRICS")continue;
        if(Words(field.second))old_words=true;
        if(IsSyncedLyrics(field.second))return;
    }
    std::string lyrics;
    for(const char* key:{"LYRICS","UNSYNCEDLYRICS"})for(const auto& field:incoming.fields) {
        if(CommentKey(field.first)!=key || !Words(field.second) || field.second.size()>65536)continue;
        if(lyrics.empty() || IsSyncedLyrics(field.second))lyrics=field.second;
        if(IsSyncedLyrics(lyrics))break;
    }
    if(!lyrics.empty() && (!old_words || IsSyncedLyrics(lyrics)))delta.fields.emplace_back("LYRICS",std::move(lyrics));
}
constexpr const char* artwork_source="FLOGGFY_ARTWORK_SOURCE";
bool BetterArtwork(const RecordingFile& existing,const Tags& incoming) {
    if(!existing.artwork_edit_safe)return false;
    RecordingArtwork candidate;
    if(!ReadRecordingArtwork(incoming.cover,candidate) || candidate.mime!=incoming.mime)return false;
    auto identical=[&](const RecordingArtwork& old){return old.valid && old.bytes==candidate.bytes && old.digest==candidate.digest;};
    if(identical(existing.artwork))return false;
    for(const auto& old:existing.artworks)if(identical(old))return false;
    if(!existing.artwork.valid)return true;
    if(Value(incoming,artwork_source)!="spotify-client")return false;
    auto smaller=[&](const RecordingArtwork& old){return old.valid && (candidate.width<old.width || candidate.height<old.height);};
    if(smaller(existing.artwork))return false;
    for(const auto& old:existing.artworks)if(smaller(old))return false;
    return candidate.width>existing.artwork.width || candidate.height>existing.artwork.height ||
        Value(existing.tags,artwork_source)!="spotify-client";
}
struct MetadataPlan {
    Tags delta;
    bool picture=false;
    bool Needed() const {return picture || !delta.fields.empty();}
};

constexpr const char* saved_key="HISTORY_SAVED_UTC";
bool MissingSavedDate(const RecordingFile& existing) {
    return existing.complete && existing.owned &&
           std::none_of(existing.tags.fields.begin(),existing.tags.fields.end(),
                        [](const auto& field){return CommentKey(field.first)==saved_key;});
}
MetadataPlan PlanMetadata(const RecordingFile& existing,const Tags& incoming,bool fill_saved_date,
                          bool allow_picture_upgrade=true) {
    MetadataPlan plan;
    if(!existing.complete || !existing.owned)return plan;
    auto& delta=plan.delta;
    if(fill_saved_date && MissingSavedDate(existing)) {
        const auto candidate=Value(incoming,saved_key);
        if(ValidMarkedDate(candidate))delta.fields.emplace_back(saved_key,candidate);
    }
    if(existing.quality.codec==Codec::Mp3)return plan;
    std::set<std::string> populated;
    for(const auto& field:existing.tags.fields)if(Words(field.second))populated.insert(CommentKey(field.first));
    for(const auto& field:incoming.fields) {
        const auto key=CommentKey(field.first);
        if(!TextKey(key) || !Words(field.second) || key.rfind("HISTORY_",0)==0 || key=="METADATA_BLOCK_PICTURE" ||
           key==artwork_source || key=="LYRICS" || key=="UNSYNCEDLYRICS" || key=="YEAR" || key=="DATE" || populated.count(key))continue;
        delta.fields.emplace_back(key,field.second);
    }
    ReleaseDateDelta(existing.tags,incoming,delta);LyricsDelta(existing.tags,incoming,delta);
    plan.picture=allow_picture_upgrade&&BetterArtwork(existing,incoming);
    if(plan.picture) {
        const auto source=Value(incoming,artwork_source);
        if(source=="spotify-client")delta.fields.emplace_back(artwork_source,source);
        else if(Words(Value(existing.tags,artwork_source)))delta.fields.emplace_back(artwork_source,"");
    }
    return plan;
}
bool FillFlac(const std::vector<uint8_t>& source,const Tags& delta,const std::vector<uint8_t>& picture,
              const std::vector<std::vector<uint8_t>>& additional_pictures,std::vector<uint8_t>& output,
              std::string& error) {
    FlacInfo info;size_t audio=0;
    if(ParseFlacMetadata(source,info,audio)!=FlacParse::Valid){error="invalid FLAC metadata";return false;}
    if(picture.size()>0xffffff){error="FLAC metadata block too large";return false;}
    bool found=false;size_t last=0;
    output.assign(source.begin(),source.begin()+4);
    for(size_t p=4;p<audio;) {
        const auto type=source[p]&127;const size_t size=(size_t(source[p+1])<<16)|(size_t(source[p+2])<<8)|source[p+3];
        // Only accepted front-cover upgrades remove old PICTURE blocks. If
        // the old last block is a picture, its replacement keeps the last bit;
        // otherwise insert before the original last block, preserving padding.
        if((source[p]&128) && !picture.empty())AppendFlacBlock(output,uint8_t(6|(type==6?128:0)),picture);
        last=output.size();
        if(type==4) {
            if(found){error="duplicate FLAC comment blocks";return false;}
            found=true;
            VorbisComments comments;
            if(!comments.Read(source.data()+p+4,size,delta,!picture.empty(),true)){error="invalid FLAC comments";return false;}
            if(comments.kept.size()+delta.fields.size()>100000){error="too many FLAC comments";return false;}
            std::vector<uint8_t> body;
            if(!comments.Write(body,delta,0xffffff)){error="FLAC comments too large";return false;}
            AppendFlacBlock(output,source[p],body);
        }
        else if(type!=6 || picture.empty())output.insert(output.end(),source.begin()+p,source.begin()+p+4+size);
        p+=4+size;
    }
    if(!found){error="owned recording has no comments";return false;}
    if(!additional_pictures.empty()) {
        output[last]&=127;
        for(const auto& block:additional_pictures)
            AppendFlacBlock(output,&block==&additional_pictures.back()?128|6:6,block);
    }
    output.insert(output.end(),source.begin()+audio,source.end());return true;
}
// Visit opaque FLAC PICTURE payloads, including booklets or images beyond our
// inspection budget. Failure to assess an old image never authorizes its loss.
template<class Visit>
bool FlacPictures(const std::vector<uint8_t>& source,const Visit& visit) {
    FlacInfo info;
    size_t audio=0;
    if(ParseFlacMetadata(source,info,audio)!=FlacParse::Valid)return false;
    for(size_t at=4;at<audio;) {
        const unsigned type=source[at]&127;
        const size_t length=(size_t(source[at+1])<<16)|(size_t(source[at+2])<<8)|source[at+3];
        at+=4;
        if(type==6)visit(std::string_view(reinterpret_cast<const char*>(source.data()+at),length));
        at+=length;
    }
    return true;
}
bool OwnedMatch(const RecordingFile& recording,const Catalog& catalog) {
    return recording.complete && recording.owned && MatchesRecording(recording,catalog);
}
bool ReadMetadataSource(const std::vector<uint8_t>& source,const Catalog& catalog,RecordingFile& existing,std::string& error) {
    if(InspectRecording(source.data(),source.size(),existing)&&OwnedMatch(existing,catalog))return true;
    error="recording is not complete, owned and identity matched";
    return false;
}
MetadataUpdate WriteMetadata(const std::vector<uint8_t>& source,const RecordingFile& existing,const Tags& incoming,
    MetadataPlan plan,const Catalog& catalog,std::vector<uint8_t>& output,std::string& error,
    const std::vector<std::vector<uint8_t>>& additional_pictures={}) {
    if(!plan.Needed()&&additional_pictures.empty())return MetadataUpdate::Unchanged;
    auto& delta=plan.delta;
    const auto saved_date=Value(delta,saved_key);
    const auto codec=existing.quality.codec;
    bool updated;
    if(codec==Codec::Flac) {
        std::vector<uint8_t> picture;
        if(plan.picture && !BuildPicture(incoming,picture)){error="invalid artwork candidate";return MetadataUpdate::Invalid;}
        updated=FillFlac(source,delta,picture,additional_pictures,output,error);
    } else if(codec==Codec::Mp3) {
        updated=AddMp3TextFrame(source,saved_key,saved_date,output);
    } else {
        if(plan.picture) {delta.cover=incoming.cover;delta.mime=incoming.mime;}
        updated=codec==Codec::Aac ? TagAacM4a(source,delta,output,error) : TagOgg(source,delta,output,error);
    }
    RecordingFile result;
    if(!updated || !InspectRecording(output.data(),output.size(),result) || !OwnedMatch(result,catalog) ||
       !SameQuality(existing.quality,result.quality) || (!saved_date.empty() && saved_date!=Value(result.tags,saved_key))) {
        if(error.empty())error="updated recording validation failed";
        output.clear();return MetadataUpdate::Invalid;
    }
    return MetadataUpdate::Updated;
}
}
bool NeedsRecordingMetadata(const RecordingFile& existing,const Tags& incoming,bool backfill_saved_date) {
    return (backfill_saved_date && MissingSavedDate(existing)) || PlanMetadata(existing,incoming,false).Needed();
}
MetadataUpdate FillRecordingMetadata(const std::vector<uint8_t>& source,const Tags& incoming,
    const Catalog& catalog,std::vector<uint8_t>& output,std::string& error) {
    output.clear();error.clear();RecordingFile existing;
    if(!ReadMetadataSource(source,catalog,existing,error))return MetadataUpdate::Invalid;
    return WriteMetadata(source,existing,incoming,PlanMetadata(existing,incoming,true),catalog,output,error);
}
MetadataUpdate FillRecordingMetadata(const std::vector<uint8_t>& source,const std::vector<uint8_t>& candidate_bytes,
    const Catalog& catalog,std::vector<uint8_t>& output,std::string& error) {
    output.clear();error.clear();RecordingFile existing,candidate;
    if(!ReadMetadataSource(source,catalog,existing,error))return MetadataUpdate::Invalid;
    if(!InspectRecording(candidate_bytes.data(),candidate_bytes.size(),candidate)) {
        error="candidate recording is incomplete or invalid";return MetadataUpdate::Invalid;
    }
    return FillRecordingMetadata(source,existing,candidate_bytes,candidate,catalog,output,error);
}
MetadataUpdate FillRecordingMetadata(const std::vector<uint8_t>& source,const RecordingFile& existing,
    const std::vector<uint8_t>& candidate_bytes,const RecordingFile& candidate,
    const Catalog& catalog,std::vector<uint8_t>& output,std::string& error) {
    output.clear();error.clear();
    if(!OwnedMatch(existing,catalog)) {
        error="recording is not complete, owned and identity matched";return MetadataUpdate::Invalid;
    }
    if(!candidate.complete) {
        error="candidate recording is incomplete or invalid";return MetadataUpdate::Invalid;
    }
    if(SameQuality(existing.quality,candidate.quality)&&source==candidate_bytes)return MetadataUpdate::Unchanged;
    const auto codec=existing.quality.codec;
    // MP3 text fills only support Saved dates, and inspection omits opaque ID3
    // frames and ID3v1. Only exact copies may retire the candidate safely.
    if(codec==Codec::Mp3 || candidate.quality.codec==Codec::Mp3) {
        error="MP3 metadata cannot be merged losslessly; both copies must be retained";
        return MetadataUpdate::Invalid;
    }
    const auto unsupported=[&] {
        error="candidate artwork cannot be preserved in the retained recording";
        return MetadataUpdate::Invalid;
    };
    auto plan=PlanMetadata(existing,candidate.tags,true,false);
    std::vector<std::vector<uint8_t>> pictures;
    if(candidate.quality.codec==Codec::Flac&&candidate.has_artwork) {
        std::set<std::string_view> known;
        if(codec==Codec::Flac&&!FlacPictures(source,[&](std::string_view picture){known.insert(picture);}))return unsupported();
        if(!FlacPictures(candidate_bytes,[&](std::string_view picture){
            if(known.insert(picture).second)pictures.emplace_back(picture.begin(),picture.end());
        })||(!pictures.empty()&&codec!=Codec::Flac))return unsupported();
    } else if(candidate.quality.codec!=Codec::Vorbis&&(candidate.has_artwork||!candidate.tags.cover.empty())) {
        return unsupported();
    }
    std::set<std::string_view> comments(existing.picture_comments.begin(),existing.picture_comments.end());
    bool changed=false;
    for(const auto& comment:candidate.picture_comments)if(comments.insert(comment).second) {
        if(codec!=Codec::Flac&&codec!=Codec::Vorbis)return unsupported();
        // Supplying this key replaces its old values. Carry them all forward.
        if(!changed)for(const auto& old:existing.picture_comments)plan.delta.fields.emplace_back("METADATA_BLOCK_PICTURE",old);
        changed=true;
        plan.delta.fields.emplace_back("METADATA_BLOCK_PICTURE",comment);
    }
    return WriteMetadata(source,existing,candidate.tags,std::move(plan),catalog,output,error,pictures);
}
bool PreserveUpgradeMetadata(const std::vector<uint8_t>& source,const RecordingFile& old,
    const std::vector<uint8_t>& incoming,const RecordingFile& next,
    const Catalog& catalog,std::vector<uint8_t>& output,std::string& error) {
    output.clear();error.clear();
    const bool representable=old.quality.codec==next.quality.codec ||
        (old.quality.codec==Codec::Vorbis && next.quality.codec==Codec::Flac);
    if(!OwnedMatch(old,catalog) || !OwnedMatch(next,catalog) || !representable) {
        error="upgrade metadata requires complete owned matching recordings";
        return false;
    }
    const auto plan=PlanMetadata(old,next.tags,false);
    if(next.quality.codec==Codec::Aac) {
        error="AAC renditions do not have a verified audio quality upgrade order";
        return false;
    }
    Tags merged;
    merged.replace_fields=true;
    // Preserve populated user fields (including repeats). The shared delta
    // fills blanks, keeps synchronized lyrics and resolves DATE/YEAR conflicts.
    std::set<std::string> changed;
    for(const auto& field:plan.delta.fields)changed.insert(CommentKey(field.first));
    for(const auto& field:old.tags.fields) {
        const auto key=CommentKey(field.first);
        if(key.rfind("HISTORY_",0)!=0 && key!="METADATA_BLOCK_PICTURE" && !changed.count(key))
            merged.fields.push_back(field);
    }
    merged.fields.insert(merged.fields.end(),plan.delta.fields.begin(),plan.delta.fields.end());
    for(const auto& field:next.tags.fields)
        if(CommentKey(field.first).rfind("HISTORY_",0)==0)merged.fields.push_back(field);

    // Legacy picture comments are retained too; they can be opaque or use a
    // format we cannot compare. A valid new front cover only replaces them
    // when the shared artwork policy explicitly authorizes that replacement.
    if(!plan.picture && old.quality.codec==next.quality.codec)for(const auto& picture:old.picture_comments)
        merged.fields.emplace_back("METADATA_BLOCK_PICTURE",picture);

    // Already-approved incoming metadata needs no second retagging pass. Keep
    // vendor text/packet layout intact as well when neither file has artwork.
    if(!old.has_artwork && !next.has_artwork && merged.fields==next.tags.fields) {
        output=incoming;
        return true;
    }

    bool tagged=false;
    if(next.quality.codec==Codec::Flac) {
        std::vector<std::vector<uint8_t>> pictures;
        if(!plan.picture && old.quality.codec==Codec::Flac) {
            if(!FlacPictures(source,[&](std::string_view picture){pictures.emplace_back(picture.begin(),picture.end());}))return false;
        } else if(plan.picture || old.has_artwork) {
            pictures.emplace_back();
            if(!BuildPicture(plan.picture ? next.tags : old.tags,pictures.back()))return false;
        }
        tagged=TagFlacWithPictures(incoming,merged,output,error,&pictures);
    } else {
        if(plan.picture) {
            merged.cover=next.tags.cover;
            merged.mime=next.tags.mime;
        }
        // replace_fields drops unapproved incoming art even when the old song
        // had none. Optional artwork must not prevent a valid audio upgrade.
        tagged=TagOgg(incoming,merged,output,error);
    }
    RecordingFile result;
    if(!tagged || !InspectRecording(output.data(),output.size(),result) || !OwnedMatch(result,catalog) ||
       !SameQuality(result.quality,next.quality)) {
        if(error.empty())error="preserved upgrade validation failed";
        output.clear();return false;
    }
    return true;
}
}
