#define WIN32_LEAN_AND_MEAN
#include "history_settings.h"
#include "windows_known_folder.h"
#include <shobjidl.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include "async_log.h"
#include "runtime_paths.h"
#include "directory_template.h"
#include "srw_guard.h"
#include "settings_file.h"
#include "../telemetry/telemetry_options.h"
#include "network_kill_switch_settings.h"
#include "../media/capture_speed.h"
namespace history {
static SRWLOCK lock=SRWLOCK_INIT;
static Settings settings;
static std::wstring ini,music_path;
static bool IsMusic(std::wstring root) {
    while(!root.empty() && (root.back()==L'\\' || root.back()==L'/')) root.pop_back();
    return !music_path.empty() && (_wcsicmp(root.c_str(),music_path.c_str())==0 ||
        _wcsicmp(root.c_str(),(music_path+L"\\Spotify").c_str())==0);
}
static volatile LONG downloads_enabled=1,ogg_enabled=1,flac_enabled=1,aac_enabled=0,capture_epoch=0,capture_speed_value=-1,capture_acceleration_available=0,log_level_value=1,networking_enabled=0,connect_logging_enabled=0,hook_diagnostics_enabled=0;
static volatile LONG log_max_mib_value=5;
static volatile LONG mp3_conversion_value=LONG(Mp3Conversion::Off);
static volatile LONG mp3_timing_value=1;
static HANDLE settings_signal=nullptr,persist_done=nullptr;
// A failed attempt is observable without acknowledging bytes never committed.
static volatile LONG persisted_generation=-1,failed_generation=-1;
#include "../../build/default_ini.h"
static bool CreateDefaultIni(const std::wstring& path) {
    std::wstring text;for(const char* p=default_ini;*p;++p)text+=wchar_t(*p);
    return settings_file::Write(path,text,true);
}
struct SectionOption {
    const wchar_t* key;
    const wchar_t* section;
    const wchar_t* legacy_key=nullptr;
    const wchar_t* duplicate_value=L"0";
};
static constexpr std::array<SectionOption,15> section_options{{
    {L"NetworkKillSwitchTelemetryLock",L"[Misc]",nullptr,L"1"},
    {L"MarkedWhenDownloaded",L"[Misc]"},
    {L"SaveUnmatched",L"[Matcher]"},
    {L"WindowsPlaybackFallback",L"[Fallbacks]",L"Windows Playback Fallback"},
    {L"LogLevel",L"[Debug]",nullptr,L"1"},
    {L"DebugConnect",L"[Debug]"},
    {L"DebugNetworking",L"[Debug]"},
    {L"DebugHookDiagnostics",L"[Debug]"},
    {L"DumpStreams",L"[Debug]"},
    {L"MetadataCacheReadMiB",L"[History]",nullptr,L"256"},
    {L"NetworkPatch",L"[Misc]"},
    {L"HookAllSubProcesses",L"[Misc]",nullptr,L"1"},
    {L"UpdateExistingMetadata",L"[Misc]"},
    {L"TrackNumberInFilename",L"[Misc]"},
    {L"ConvertNumberedFilenames",L"[Misc]"}
}};
static const SectionOption* SectionFor(const wchar_t* key) {
    for(const auto& option:section_options)if(settings_file::EqualKey(key,option.key))return &option;
    return nullptr;
}
static settings_file::IniValue CategorizedValue(std::wstring_view text,const wchar_t* key) {
    const auto* option=SectionFor(key);if(!option)return settings_file::Find(text,key);
    auto value=settings_file::Find(text,key,option->section);
    if(!value.present)value=settings_file::Find(text,key);
    if(!value.present && option->legacy_key)value=settings_file::Find(text,option->legacy_key);
    return value;
}
// Keep Win32 integer semantics for existing boolean preferences. Presence in
// the canonical section wins even when its value is blank.
static UINT ReadCategorizedInt(const settings_file::Snapshot& file,const wchar_t* key,UINT initial,bool* missing=nullptr) {
    const auto* option=SectionFor(key);
    const auto section=option&&settings_file::Find(file.text,key,option->section).present?
        std::wstring(option->section).substr(1,std::wcslen(option->section)-2):L"To Disk";
    if(missing) {
        wchar_t value[2]{};
        *missing=!GetPrivateProfileStringW(section.c_str(),key,L"",value,2,file.path.c_str());
    }
    return GetPrivateProfileIntW(section.c_str(),key,initial,file.path.c_str());
}
// Missing/blank options and conflicting enabled flags need an atomic rewrite.
// Reading does not change capture epochs or acknowledge persistence.
static bool ReadFilenameOptions(Settings& target,const settings_file::Snapshot& file) {
    bool needs_persist=false;
    auto option=[&](const wchar_t* key) {
        bool missing=false;
        const bool enabled=ReadCategorizedInt(file,key,0,&missing)!=0;
        needs_persist=needs_persist||missing;
        return enabled;
    };
    target.track_number_in_filename=option(L"TrackNumberInFilename");
    target.convert_numbered_filenames=option(L"ConvertNumberedFilenames");
    if(target.track_number_in_filename && target.convert_numbered_filenames) {
        target.convert_numbered_filenames=false;
        needs_persist=true;
    }
    return needs_persist;
}
static bool ReadCaptureSpeed(Settings& target,const settings_file::Snapshot& file) {
    return file.ReadChoice(settings_file::Find(file.text,L"CaptureSpeed"),target.capture_speed,-1,{-1,0,1,2,4,8,10});
}
static bool ValidMp3Directory(const std::wstring& directory) {
    return directory.size()<=2047&&!ResolveDirectoryTemplate(directory,L"C:\\Music").empty();
}
static bool ParseUnsignedSetting(const settings_file::IniValue&,unsigned,unsigned,unsigned&);
struct MediaEncoderOption {
    const wchar_t* key;
    unsigned Mp3EncodingSettings::*member;
    unsigned initial,maximum,minimum=0;
};
static constexpr MediaEncoderOption media_encoder_options[]={
    {L"Bitrate",&Mp3EncodingSettings::bitrate,192,320,32},
    {L"VBRQuality",&Mp3EncodingSettings::vbr_quality,0,9},
    {L"EncoderQuality",&Mp3EncodingSettings::encoder_quality,2,9},
    {L"MinBitrate",&Mp3EncodingSettings::min_bitrate,0,320},
    {L"MaxBitrate",&Mp3EncodingSettings::max_bitrate,0,320},
    {L"LowpassHz",&Mp3EncodingSettings::lowpass_hz,0,22050},
    {L"HighpassHz",&Mp3EncodingSettings::highpass_hz,0,22050},
};
static bool ReadMediaEncoderOptionsText(Mp3EncodingSettings& target,std::wstring_view text) {
    target={};
    auto read=[](const settings_file::IniValue& value,unsigned minimum,unsigned maximum,unsigned& parsed) {
        return ParseUnsignedSetting(value,minimum,maximum,parsed)&&value.raw_value==std::to_wstring(parsed);
    };
    unsigned mode=0;
    bool pending=!read(settings_file::Find(text,L"Mode",L"[Media-Encoder]"),0,2,mode);
    target.mode=pending?Mp3RateControl::Vbr:static_cast<Mp3RateControl>(mode);
    for(const auto& option:media_encoder_options) {
        auto value=settings_file::Find(text,option.key,L"[Media-Encoder]");
        if(!value.present&&option.member==&Mp3EncodingSettings::encoder_quality) {
            value=settings_file::Find(text,L"EncoderQuality",L"[MP3]");
            pending=true;
        }
        unsigned parsed=0;
        const bool valid=read(value,option.minimum,option.maximum,parsed);
        target.*(option.member)=valid?parsed:option.initial;
        pending|=!valid;
    }
    if(target.mode==Mp3RateControl::Cbr&&(target.bitrate<96||!IsMp3Bitrate(target.bitrate))) {
        target.bitrate=192;pending=true;
    }
    for(auto* bound:{&target.min_bitrate,&target.max_bitrate})
        if(*bound&&!IsMp3Bitrate(*bound)){*bound=0;pending=true;}
    if(target.min_bitrate&&target.max_bitrate&&target.min_bitrate>target.max_bitrate) {
        target.min_bitrate=target.max_bitrate=0;pending=true;
    }
    if(target.highpass_hz&&target.lowpass_hz&&target.highpass_hz>=target.lowpass_hz) {
        target.highpass_hz=target.lowpass_hz=0;pending=true;
    }
    return pending||settings_file::Find(text,L"EncoderQuality",L"[MP3]").present;
}
static void NormalizeMediaEncoderOptions(std::wstring& text) {
    // Parse the current file so valid INI edits made after startup survive menu writes.
    Mp3EncodingSettings encoder;ReadMediaEncoderOptionsText(encoder,text);
    settings_file::Set(text,L"Mode",std::to_wstring(unsigned(encoder.mode)),L"[Media-Encoder]");
    for(const auto& option:media_encoder_options)
        settings_file::Set(text,option.key,std::to_wstring(encoder.*(option.member)),L"[Media-Encoder]");
    settings_file::Erase(text,L"EncoderQuality",L"[MP3]");
}
static bool ReadMp3Options(Settings& target,const settings_file::Snapshot& file) {
    const auto enabled=settings_file::Find(file.text,L"Enabled",L"[MP3]");
    const auto quality=settings_file::Find(file.text,L"Quality",L"[MP3]");
    bool pending=false;
    bool legacy_enabled=false;
    if(!quality.present) {
        // Release-candidate INIs combined enablement and ABR/CBR selection.
        unsigned legacy=0;
        pending|=file.ReadChoice(settings_file::Find(file.text,L"Conversion",L"[MP3]"),legacy,0,{0,1,2,3,4});
        legacy_enabled=legacy!=0;
        target.mp3_conversion=legacy==3?Mp3Conversion::Cbr256:legacy==4?Mp3Conversion::Cbr320:Mp3Conversion::V0;
        pending|=file.readable;
    } else {
        unsigned selected=0;
        pending|=file.ReadChoice(quality,selected,0,{0,1,2,3,4,5,6});
        const auto* profile=FindMp3Profile(selected);
        target.mp3_conversion=profile?profile->mode:Mp3Conversion::V0;
    }
    if(!enabled.present&&!quality.present)target.mp3_enabled=legacy_enabled;
    else pending|=file.ReadChoice(enabled,target.mp3_enabled,0,{0,1});
    pending|=file.readable&&settings_file::Find(file.text,L"Conversion",L"[MP3]").present;
    const bool encoder_pending=ReadMediaEncoderOptionsText(target.mp3_encoder,file.text);
    pending|=file.readable&&encoder_pending;
    pending|=file.ReadChoice(settings_file::Find(file.text,L"Timing",L"[Media-Encoder]"),target.mp3_timing,1,{0,1});
    pending|=file.ReadChoice(settings_file::Find(file.text,L"KeepOriginal",L"[MP3]"),target.mp3_keep_original,0,{0,1});
    pending|=file.ReadChoice(settings_file::Find(file.text,L"SeparateDirectory",L"[MP3]"),target.mp3_separate_directory,0,{0,1});
    const auto directory=settings_file::Find(file.text,L"OutputDirectory",L"[MP3]");
    const auto raw=directory.raw_value;
    const bool quoted=directory.present&&!directory.duplicate&&raw.size()>=2&&raw.front()==L'"'&&raw.back()==L'"';
    const auto parsed=quoted?std::wstring(raw.substr(1,raw.size()-2)):std::wstring{};
    const bool valid=quoted&&ValidMp3Directory(parsed);
    target.mp3_directory=valid?parsed:L"{SaveDir}\\MP3";
    pending|=file.readable&&!valid;
    return pending;
}
static bool CategoriesNeedMigration(std::wstring_view text) {
    for(const auto& option:section_options)
        if(!settings_file::Find(text,option.key,option.section).present||settings_file::Find(text,option.key).present||
           (option.legacy_key && settings_file::Find(text,option.legacy_key).present))return true;
    return settings_file::Find(text,L"CaptureSpeedLimit").present;
}
static void MigrateCategories(std::wstring& text) {
    for(const auto& option:section_options) {
        const auto value=CategorizedValue(text,option.key);
        if(!settings_file::Find(text,option.key,option.section).present&&value.present) {
            // Duplicate opt-ins remain disabled after migration; scalar options
            // use their defaults rather than accepting one conflicting value.
            const std::wstring_view migrated=value.duplicate?option.duplicate_value:value.raw_value;
            settings_file::Set(text,option.key,std::wstring(migrated),option.section);
        }
        settings_file::Erase(text,option.key);
        if(option.legacy_key)settings_file::Erase(text,option.legacy_key);
    }
    settings_file::Erase(text,L"CaptureSpeedLimit");
    // These exact old generated comments describe the removed setting.
    for(const wchar_t* comment:{L"; 0 disables acceleration and removes the speed menu; 1 enables it.",L"; -1 No shown in menu, 0 is disabled, 1 enables it."}) {
        const auto pos=text.find(comment);if(pos!=text.npos){const auto end=text.find(L'\n',pos);text.erase(pos,end==text.npos?text.size()-pos:end+1-pos);}
    }
}
struct FallbackOption {const wchar_t* key;bool Settings::*member;};
static constexpr FallbackOption fallback_options[]={
    {L"ReadSpotifyDiskCache",&Settings::read_spotify_disk_cache},
    {L"FetchMissingMetadata",&Settings::fetch_missing_metadata},
    {L"FetchMissingArtwork",&Settings::fetch_missing_artwork},
    {L"FetchMissingLyrics",&Settings::fetch_missing_lyrics},
};
static bool ReadEnrichmentFallbacks(Settings& target,const settings_file::Snapshot& file) {
    if(!file.readable)return false;
    bool pending=false;
    for(const auto& option:fallback_options) {
        const auto value=settings_file::Find(file.text,option.key,L"[Fallbacks]");
        pending|=file.ReadChoice(value,target.*(option.member),1,{0,1});
    }
    return pending;
}
static bool ReadWindowsPlaybackFallback(Settings& target,const settings_file::Snapshot& file) {
    return file.ReadChoice(CategorizedValue(file.text,L"WindowsPlaybackFallback"),target.windows_playback_fallback,0,{0,1});
}
static bool ReadBlockUpdates(Settings& target,const settings_file::Snapshot& file) {
    return file.ReadChoice(settings_file::Find(file.text,L"BlockUpdates",L"[Misc]"),target.block_updates,1,{0,1});
}
static constexpr wchar_t crash_dump_key[]=L"DirectCrashDumpsToNull";
static constexpr wchar_t legacy_crash_dump_key[]=L"BlockCrashDumps";
static settings_file::IniValue LegacyCrashDumpSetting(std::wstring_view text) {
    const auto telemetry=settings_file::Find(text,legacy_crash_dump_key,L"[Telemetry]");
    return telemetry.present?telemetry:settings_file::Find(text,legacy_crash_dump_key,L"[Misc]");
}
static bool ReadDirectCrashDumpsToNull(Settings& target,const settings_file::Snapshot& file) {
    const auto current=settings_file::Find(file.text,crash_dump_key,L"[Debug]");
    const auto legacy=LegacyCrashDumpSetting(file.text);
    file.ReadChoice(current.present?current:legacy,target.direct_crash_dumps_to_null,1,{0,1});
    return file.readable&&(!current.present||legacy.present);
}
static bool ReadNetworkKillSwitch(Settings& target,const settings_file::Snapshot& file) {
    return network::ReadConfiguredMode(file,target.network_kill_switch);
}
// INI-only preferences are read once. Persistence inserts missing defaults,
// but never writes a stale startup snapshot over values edited before restart.
struct RestartFlag {
    const wchar_t* key;
    bool Settings::* member;
    bool default_value;
};
static constexpr std::array<RestartFlag,7> restart_flags{{
    {L"NetworkKillSwitchTelemetryLock",&Settings::network_kill_switch_telemetry_lock,true},
    {L"SaveUnmatched",&Settings::save_unmatched,true},
    {L"NetworkPatch",&Settings::network_patch,false},
    {L"DumpStreams",&Settings::dump_streams,false},
    {L"DebugConnect",&Settings::debug_connect,false},
    {L"DebugNetworking",&Settings::debug_networking,false},
    {L"DebugHookDiagnostics",&Settings::debug_hook_diagnostics,false}
}};
struct BlockingOptionValue {
    bool enabled,current_present,previous_present,disk_present;
};
static BlockingOptionValue ReadBlockingOption(std::wstring_view text,const privacy::TelemetryOption& flag) {
    const auto current=settings_file::Find(text,flag.key,L"[Telemetry]");
    const auto previous=settings_file::Find(text,flag.key,L"[Blocking]");
    const auto disk=flag.IsCategory()?settings_file::IniValue{}:settings_file::Find(text,flag.key);
    const auto& value=current.present?current:previous.present?previous:disk;
    // Duplicate and malformed entries in the winning section disable the option.
    return {value.present?!value.duplicate&&value.raw_value==L"1":flag.default_value,
            current.present,previous.present,disk.present};
}
static bool ReadBlockingOptionsText(Settings& target,std::wstring_view text) {
    bool migration=false;
    for(const auto& flag:privacy::kTelemetryOptions) {
        const auto value=ReadBlockingOption(text,flag);
        target.*(flag.member)=value.enabled;
        migration|=!value.current_present||value.previous_present||value.disk_present;
    }
    return migration;
}
static void MigrateBlockingOptions(std::wstring& text) {
    std::array<BlockingOptionValue,privacy::kTelemetryOptions.size()> values;
    std::transform(privacy::kTelemetryOptions.begin(),privacy::kTelemetryOptions.end(),values.begin(),
        [&](const auto& flag){return ReadBlockingOption(text,flag);});
    for(size_t i=0;i<privacy::kTelemetryOptions.size();++i) {
        const auto& flag=privacy::kTelemetryOptions[i];
        const auto& value=values[i];
        if(!value.current_present)settings_file::Set(text,flag.key,value.enabled?L"1":L"0",L"[Telemetry]");
        if(value.previous_present)settings_file::Erase(text,flag.key,L"[Blocking]");
        if(value.disk_present)settings_file::Erase(text,flag.key);
    }
    // Remove empty legacy headers while retaining comments and unknown keys.
    for(size_t position=0;position<text.size();) {
        const auto header=settings_file::LineAt(text,position);
        if(settings_file::EqualKey(header.trimmed,L"[Blocking]")) {
            bool empty=true;
            for(size_t scan=header.next;scan<text.size();) {
                const auto line=settings_file::LineAt(text,scan);
                if(line.IsSection())break;
                if(line.HasContent()){empty=false;break;}
                scan=line.next;
            }
            if(empty){text.erase(position,header.next-position);continue;}
        }
        position=header.next;
    }
}
static bool ParseUnsignedSetting(const settings_file::IniValue& value,unsigned minimum,unsigned maximum,unsigned& parsed) {
    parsed=0;
    if(!value.present||value.duplicate||value.value.empty())return false;
    for(const auto digit:value.value) {
        if(digit<L'0'||digit>L'9'||parsed>maximum/10)return false;
        parsed=parsed*10+unsigned(digit-L'0');
        if(parsed>maximum)return false;
    }
    return parsed>=minimum;
}
static bool ReadLogMaxMiB(Settings& target,std::wstring_view text) {
    unsigned value=0;
    const bool valid=ParseUnsignedSetting(settings_file::Find(text,L"LogMaxMiB",L"[Debug]"),1,1024,value);
    target.log_max_mib=valid?value:5;
    return !valid;
}
static MusicLayout ReadMusicLayout(const settings_file::IniValue& layout) {
    if(!layout.present || layout.duplicate)return MusicLayout::Organized;
    if(layout.value==L"1" || settings_file::EqualKey(layout.value,L"artist-album"))return MusicLayout::ArtistAlbum;
    if(layout.value==L"2" || settings_file::EqualKey(layout.value,L"flat"))return MusicLayout::Flat;
    if(layout.value==L"3" || settings_file::EqualKey(layout.value,L"flat-artist"))return MusicLayout::FlatArtist;
    if(layout.value==L"4")return MusicLayout::Custom;
    return MusicLayout::Organized;
}
static bool ReadMusicPathTemplate(const settings_file::IniValue& setting,std::wstring& result) {
    result.clear();
    if(setting.duplicate)return false;
    auto value=setting.present?setting.value:std::wstring_view(kDefaultMusicPathTemplate);
    if(value.size()>=2&&value.front()==L'"'&&value.back()==L'"')value=value.substr(1,value.size()-2);
    if(!ValidMusicPathTemplate(value))return false;
    result=value;return true;
}
static bool ReadStartupProtectionText(Settings& target,std::wstring_view text) {
    const auto value=settings_file::Find(text,L"StartupProtection",L"[Misc]");
    const bool valid=value.present&&!value.duplicate&&(value.raw_value==L"0"||value.raw_value==L"1");
    target.startup_protection=!valid||value.raw_value==L"1";
    return !valid;
}
static bool ReadRestartOptionsText(Settings& target,std::wstring_view text) {
    const bool startup_protection_pending=ReadStartupProtectionText(target,text);
    bool missing=false;
    for(const auto& flag:restart_flags) {
        const auto value=CategorizedValue(text,flag.key);
        missing=missing||!value.present;
        target.*(flag.member)=!value.present?flag.default_value:
            !value.duplicate&&value.value==L"1";
    }
    const auto child_hook=CategorizedValue(text,L"HookAllSubProcesses");
    bool child_hook_pending=!child_hook.present||child_hook.duplicate;
    target.hook_all_sub_processes=1;
    if(child_hook.present&&!child_hook.duplicate)
        for(int mode:{0,1,2})if(child_hook.raw_value==std::to_wstring(mode)) {
            target.hook_all_sub_processes=mode;child_hook_pending=false;break;
        }
    const auto budget=CategorizedValue(text,L"MetadataCacheReadMiB");
    unsigned parsed=0;
    target.metadata_cache_read_mib=ParseUnsignedSetting(budget,1,4096,parsed)?parsed:256;
    const auto layout=settings_file::Find(text,L"MusicLayout");
    target.music_layout=ReadMusicLayout(layout);
    const auto path_template=settings_file::Find(text,L"MusicPathTemplate");
    target.music_path_template.clear();
    if(target.music_layout==MusicLayout::Custom)ReadMusicPathTemplate(path_template,target.music_path_template);
    const bool normalize_layout=layout.duplicate||layout.raw_value!=std::to_wstring(unsigned(target.music_layout));
    return ReadBlockingOptionsText(target,text)||startup_protection_pending||child_hook_pending||missing||!budget.present||normalize_layout||!path_template.present||CategoriesNeedMigration(text);
}
static bool ReadRestartOptions(Settings& target,const settings_file::Snapshot& file) {
    if(!file.readable) {
        target.startup_protection=true;
        for(const auto& flag:restart_flags)target.*(flag.member)=false;
        for(const auto& flag:privacy::kTelemetryOptions)target.*(flag.member)=false;
        return false;
    }
    return ReadRestartOptionsText(target,file.text);
}
struct MatcherOption {const wchar_t* key;unsigned Settings::*member;unsigned initial,minimum,maximum;};
static constexpr std::array<MatcherOption,3> matcher_options{{
    {L"MaxMatchQueue",&Settings::matcher_max_queue,5,1,100},
    {L"TimeOffsetToleranceMs",&Settings::matcher_time_offset_ms,10000,0,120000},
    {L"DurationToleranceMs",&Settings::matcher_duration_ms,kDefaultMatcherDurationMs,0,2000}
}};
static bool ReadMatcherOptionsText(Settings& target,std::wstring_view text) {
    const auto legacy=settings_file::Find(text,L"TimingToleranceSeconds",L"[Matcher]");
    unsigned legacy_seconds=0;
    const bool valid_legacy=ParseUnsignedSetting(legacy,0,120,legacy_seconds);
    bool needs_persist=legacy.present;
    for(const auto& option:matcher_options) {
        const auto value=settings_file::Find(text,option.key,L"[Matcher]");
        unsigned parsed=0;
        const bool valid=ParseUnsignedSetting(value,option.minimum,option.maximum,parsed);
        const bool migrate=!value.present&&valid_legacy&&option.member==&Settings::matcher_time_offset_ms;
        target.*(option.member)=valid?parsed:migrate?legacy_seconds*1000:option.initial;
        needs_persist=needs_persist||!valid;
    }
    return needs_persist;
}
static bool ReadMatcherOptions(Settings& target,const settings_file::Snapshot& file) {
    return file.readable&&ReadMatcherOptionsText(target,file.text);
}
static void InsertMissingRestartDefaults(std::wstring& text) {
    MigrateCategories(text);MigrateBlockingOptions(text);
    if(!settings_file::Find(text,crash_dump_key,L"[Debug]").present) {
        const auto legacy=LegacyCrashDumpSetting(text);
        const bool opted_out=legacy.present&&!legacy.duplicate&&legacy.raw_value==L"0";
        settings_file::Set(text,crash_dump_key,opted_out?L"0":L"1",L"[Debug]");
    }
    settings_file::Erase(text,legacy_crash_dump_key,L"[Telemetry]");
    settings_file::Erase(text,legacy_crash_dump_key,L"[Misc]");
    const auto layout=settings_file::Find(text,L"MusicLayout");
    const auto layout_number=std::to_wstring(unsigned(ReadMusicLayout(layout)));
    if(layout.duplicate||layout.raw_value!=layout_number)
        settings_file::Set(text,L"MusicLayout",layout_number);
    if(!settings_file::Find(text,L"MusicPathTemplate").present)
        settings_file::Set(text,L"MusicPathTemplate",L"\""+std::wstring(kDefaultMusicPathTemplate)+L"\"");
    if(!settings_file::Find(text,L"MarkedWhenDownloaded",L"[Misc]").present)
        settings_file::Set(text,L"MarkedWhenDownloaded",L"1",L"[Misc]");
    if(!settings_file::Find(text,L"MetadataCacheReadMiB",L"[History]").present)
        settings_file::Set(text,L"MetadataCacheReadMiB",L"256",L"[History]");
    if(!settings_file::Find(text,L"HookAllSubProcesses",L"[Misc]").present)
        settings_file::Set(text,L"HookAllSubProcesses",L"1",L"[Misc]");
    if(!settings_file::Find(text,L"StartupProtection",L"[Misc]").present)
        settings_file::Set(text,L"StartupProtection",L"1",L"[Misc]");
    // Storage is INI-only. Keep edits made after the process read its settings.
    if(!settings_file::Find(text,L"FloggfyDataLocation",L"[Storage]").present)
        settings_file::Set(text,L"FloggfyDataLocation",L"0",L"[Storage]");
    if(!settings_file::Find(text,L"FloggfyLogDir",L"[Storage]").present)
        settings_file::Set(text,L"FloggfyLogDir",L"\"{SpotDir}/Floggfy\"",L"[Storage]");
    const auto log=settings_file::Find(text,L"LogLevel",L"[Debug]");
    if(!log.present||log.duplicate||(log.raw_value!=L"0"&&log.raw_value!=L"1"&&log.raw_value!=L"2"&&log.raw_value!=L"4"))
        settings_file::Set(text,L"LogLevel",L"1",L"[Debug]");
    unsigned log_mib=0;
    if(!ParseUnsignedSetting(settings_file::Find(text,L"LogMaxMiB",L"[Debug]"),1,1024,log_mib))
        settings_file::Set(text,L"LogMaxMiB",L"5",L"[Debug]");
    NormalizeMediaEncoderOptions(text);
    for(const auto& flag:restart_flags) {
        const auto* option=SectionFor(flag.key);const auto* section=option?option->section:L"[To Disk]";
        if(!settings_file::Find(text,flag.key,section).present)
            settings_file::Set(text,flag.key,flag.default_value?L"1":L"0",section);
    }
    Settings migrated;ReadMatcherOptionsText(migrated,text);
    for(const auto& option:matcher_options)
        if(!settings_file::Find(text,option.key,L"[Matcher]").present)
            settings_file::Set(text,option.key,std::to_wstring(migrated.*(option.member)),L"[Matcher]");
    settings_file::Erase(text,L"TimingToleranceSeconds",L"[Matcher]");
}
static bool ReachedGeneration(volatile LONG& progress,unsigned expected) {
    return static_cast<LONG>(unsigned(InterlockedCompareExchange(&progress,0,0))-expected)>=0;
}
static DWORD WINAPI PersistSettings(LPVOID) {
    constexpr DWORD retry_delay_ms=1000;
    bool retry_pending=false;
    for(;;) {
        // Coalesce edits during the retry delay and take a fresh snapshot below.
        if(retry_pending)Sleep(retry_delay_ms);
        else WaitForSingleObject(settings_signal,INFINITE);
        unsigned generation=0;bool ok=false,snapshot_captured=false;
        try {
            const auto snapshot=GetSettings();generation=snapshot.generation;snapshot_captured=true;
            // A notification can remain signaled while the previous write already
            // includes its change. Do not open another staging file after Flush
            // has acknowledged this generation. Failed generations still retry.
            if(ReachedGeneration(persisted_generation,generation))continue;
            std::wstring text;bool unicode=false;
            ok=settings_file::Read(ini,text,unicode);
            if(ok) {
                auto flag=[&](const wchar_t* key,bool value){
                    const auto* option=SectionFor(key);
                    settings_file::Set(text,key,value?L"1":L"0",option?option->section:L"[To Disk]");
                };
                flag(L"Downloads",snapshot.downloads);flag(L"Ogg",snapshot.ogg);flag(L"FLAC",snapshot.flac);flag(L"AAC",snapshot.aac);flag(L"Podcasts",snapshot.podcasts);flag(L"Lyrics",snapshot.lyrics);
                InsertMissingRestartDefaults(text);
                for(const auto& option:fallback_options)
                    settings_file::Set(text,option.key,snapshot.*(option.member)?L"1":L"0",L"[Fallbacks]");
                settings_file::Set(text,L"WindowsPlaybackFallback",snapshot.windows_playback_fallback?L"1":L"0",L"[Fallbacks]");
                settings_file::Set(text,L"CaptureSpeed",std::to_wstring(snapshot.capture_speed));
                const auto* mp3_profile=FindMp3Profile(snapshot.mp3_conversion);
                settings_file::Set(text,L"Quality",std::to_wstring(mp3_profile?mp3_profile->ini:0),L"[MP3]");
                settings_file::Erase(text,L"Conversion",L"[MP3]");
                settings_file::Set(text,L"Enabled",snapshot.mp3_enabled?L"1":L"0",L"[MP3]");
                settings_file::Set(text,L"KeepOriginal",snapshot.mp3_keep_original?L"1":L"0",L"[MP3]");
                settings_file::Set(text,L"SeparateDirectory",snapshot.mp3_separate_directory?L"1":L"0",L"[MP3]");
                settings_file::Set(text,L"OutputDirectory",L"\""+snapshot.mp3_directory+L"\"",L"[MP3]");
                settings_file::Set(text,L"Timing",std::to_wstring(snapshot.mp3_timing),L"[Media-Encoder]");
                flag(L"UpdateExistingMetadata",snapshot.update_existing_metadata);
                flag(L"AutoSkipDownloaded",snapshot.auto_skip_downloaded);
                settings_file::Set(text,L"NeverPause",std::to_wstring(snapshot.never_pause));
                settings_file::Set(text,L"NetworkKillSwitch",std::to_wstring(snapshot.network_kill_switch),L"[Misc]");
                settings_file::Set(text,L"BlockUpdates",snapshot.block_updates?L"1":L"0",L"[Misc]");
                flag(L"MarkedWhenDownloaded",snapshot.marked_when_downloaded);
                settings_file::Set(text,L"MissingTracks",std::to_wstring(unsigned(snapshot.playlist_missing_tracks)),L"[Playlist]");
                settings_file::Set(text,L"IncludeUnavailable",snapshot.playlist_include_unavailable?L"1":L"0",L"[Playlist]");
                settings_file::Erase(text,L"Log");settings_file::Erase(text,L"DebugLog");
                flag(L"TrackNumberInFilename",snapshot.track_number_in_filename);
                flag(L"ConvertNumberedFilenames",snapshot.convert_numbered_filenames && !snapshot.track_number_in_filename);
                settings_file::Set(text,L"Save Location",snapshot.save_location);
                ok=settings_file::Write(ini,text);
            }
        } catch(...) {
            ok=false;
            if(!snapshot_captured){SharedSrw guard(lock);generation=settings.generation;}
        }
        const bool report_failure=!ok&&!retry_pending;
        retry_pending=!ok;
        // Publish the outcome before waking waiters.
        if(ok)InterlockedExchange(&persisted_generation,LONG(generation));
        else InterlockedExchange(&failed_generation,LONG(generation));
        SetEvent(persist_done);
        if(report_failure)try{LogEvent(LogKind::Failure,"failed","settings persistence. Retrying pending settings changes.");}catch(...) {/* A logging allocation must not kill persistence retries. */}
    }
}
bool FlushSettings(unsigned timeout_ms) {
    const auto expected=GetSettings().generation;const auto end=GetTickCount64()+timeout_ms;
    for(;;) {
        if(ReachedGeneration(persisted_generation,expected))return true;
        if(ReachedGeneration(failed_generation,expected))
            return ReachedGeneration(persisted_generation,expected); // A concurrent retry may just have succeeded.
        if(!persist_done||GetTickCount64()>=end)return false;
        WaitForSingleObject(persist_done,10);
    }
}
static std::wstring StartupSettingsPath(HMODULE proxy) {
    wchar_t path[2048]; DWORD n=GetModuleFileNameW(proxy,path,2048);
    if(!n || n>=2048)return {};
    wchar_t* slash=wcsrchr(path,L'\\'); if(!slash)return {}; *slash=0;
    return std::wstring(path)+L"\\SpotifyHistory.ini";
}
static bool ReadDownloads(const std::wstring& path) {
    const auto legacy=GetPrivateProfileIntW(L"History",L"Enabled",1,path.c_str());
    return GetPrivateProfileIntW(L"To Disk",L"Downloads",legacy,path.c_str())!=0;
}
// Keep templates raw for persistence; resolving them performs no filesystem I/O.
static bool ReadStorageOptions(Settings& target,std::wstring_view text) {
    const auto location=settings_file::Find(text,L"FloggfyDataLocation",L"[Storage]");
    unsigned parsed=0;
    const bool valid=ParseUnsignedSetting(location,0,2,parsed);
    target.floggfy_data_location=valid?parsed:0;
    target.floggfy_data_location_invalid=location.present&&!valid;
    const auto directory=settings_file::Find(text,L"FloggfyLogDir",L"[Storage]");
    if(directory.present) {
        target.floggfy_log_dir=std::wstring(directory.value);
        const auto& raw=target.floggfy_log_dir;
        target.floggfy_log_dir_invalid=directory.duplicate||raw.size()<2||raw.front()!=L'"'||raw.back()!=L'"';
        if(!target.floggfy_log_dir_invalid)target.floggfy_log_dir=raw.substr(1,raw.size()-2);
    }
    return !location.present||!directory.present;
}
void InitSettings(HMODULE proxy) {
    ini=StartupSettingsPath(proxy);
    if(ini.empty())return;
    settings.data_root=RuntimeDataRoot(ini);
    DWORD attributes=GetFileAttributesW(ini.c_str());
    const bool default_ini_failed=attributes==INVALID_FILE_ATTRIBUTES &&
       win32::PathMissing(GetLastError()) &&
       !CreateDefaultIni(ini);
    const settings_file::Snapshot file(ini);
    const bool migration_failed=!default_ini_failed&&(!file.readable||(!file.unicode&&!settings_file::Write(ini,file.text)));
    settings.downloads=ReadDownloads(ini);
    settings.menu=GetPrivateProfileIntW(L"To Disk",L"Menu",1,ini.c_str())!=0;
    settings.ogg=GetPrivateProfileIntW(L"To Disk",L"Ogg",1,ini.c_str())!=0;
    settings.flac=GetPrivateProfileIntW(L"To Disk",L"FLAC",1,ini.c_str())!=0;
    bool startup_options_pending=false;
    settings.marked_when_downloaded=ReadCategorizedInt(file,L"MarkedWhenDownloaded",1,&startup_options_pending)!=0;
    startup_options_pending|=ReadStorageOptions(settings,file.text);
    startup_options_pending|=ReadFilenameOptions(settings,file);
    startup_options_pending|=ReadCaptureSpeed(settings,file);
    startup_options_pending|=ReadMp3Options(settings,file);
    startup_options_pending|=ReadEnrichmentFallbacks(settings,file);
    startup_options_pending|=file.ReadChoice(settings_file::Find(file.text,L"MissingTracks",L"[Playlist]"),settings.playlist_missing_tracks,0,{0,1,2});
    startup_options_pending|=file.ReadChoice(settings_file::Find(file.text,L"IncludeUnavailable",L"[Playlist]"),settings.playlist_include_unavailable,0,{0,1});
    startup_options_pending|=ReadWindowsPlaybackFallback(settings,file);
    startup_options_pending|=file.ReadChoice(settings_file::Find(file.text,L"AutoSkipDownloaded"),settings.auto_skip_downloaded,0,{0,1});
    startup_options_pending|=file.ReadChoice(settings_file::Find(file.text,L"NeverPause"),settings.never_pause,-1,{-1,0,1});
    startup_options_pending|=ReadNetworkKillSwitch(settings,file);
    startup_options_pending|=ReadBlockUpdates(settings,file);
    startup_options_pending|=ReadDirectCrashDumpsToNull(settings,file);
    startup_options_pending|=file.ReadChoice(CategorizedValue(file.text,L"LogLevel"),settings.log_level,1,{0,1,2,4});
    startup_options_pending|=ReadLogMaxMiB(settings,file.text);
    startup_options_pending|=file.readable&&(settings_file::Find(file.text,L"Log").present||settings_file::Find(file.text,L"DebugLog").present);
    startup_options_pending|=ReadRestartOptions(settings,file);
    startup_options_pending|=ReadMatcherOptions(settings,file);
    settings.aac=GetPrivateProfileIntW(L"To Disk",L"AAC",0,ini.c_str())!=0;
    settings.podcasts=GetPrivateProfileIntW(L"To Disk",L"Podcasts",1,ini.c_str())!=0;
    settings.metadata=GetPrivateProfileIntW(L"To Disk",L"Metadata",1,ini.c_str())!=0;
    settings.lyrics=GetPrivateProfileIntW(L"To Disk",L"Lyrics",1,ini.c_str())!=0;
    settings.update_existing_metadata=ReadCategorizedInt(file,L"UpdateExistingMetadata",1)!=0;
    settings.max_buffered_mib=std::max(8u,std::min(kMaximumBufferedMiB,GetPrivateProfileIntW(L"History",L"MaxBufferedMiB",kDefaultBufferedMiB,ini.c_str())));
    wchar_t raw[2048],expanded[4096];
    GetPrivateProfileStringW(L"To Disk",L"Save Location",L"",raw,2048,ini.c_str());
    ReadKnownFolder(FOLDERID_Music,music_path,KF_FLAG_DONT_VERIFY);
    if(!raw[0] && !music_path.empty()) settings.root=music_path+L"\\Spotify";
    DWORD length=ExpandEnvironmentStringsW(raw,expanded,4096);
    if(raw[0] && length && length<=4096) {settings.root=expanded;settings.save_location=raw;}
    settings.music_folder=IsMusic(settings.root);
    downloads_enabled=settings.downloads; ogg_enabled=settings.ogg; flac_enabled=settings.flac; aac_enabled=settings.aac;
    capture_speed_value=LONG(settings.capture_speed);
    InterlockedExchange(&mp3_conversion_value,LONG(settings.mp3_enabled?settings.mp3_conversion:Mp3Conversion::Off));
    InterlockedExchange(&mp3_timing_value,LONG(settings.mp3_timing));
    log_level_value=LONG(settings.log_level);networking_enabled=settings.debug_networking;connect_logging_enabled=settings.debug_connect;hook_diagnostics_enabled=settings.debug_hook_diagnostics;
    InterlockedExchange(&log_max_mib_value,LONG(settings.log_max_mib));
    StartLogger();
    if(FloggfyDataRoot(settings,settings.root).empty())
        LogEvent(LogKind::Warning,"warning","Floggfy storage setting is invalid; catalog persistence unavailable and logs remain local until corrected");
    settings_signal=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    persist_done=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    HANDLE thread=settings_signal&&persist_done ? CreateThread(nullptr,0,PersistSettings,nullptr,0,nullptr) : nullptr;
    if(thread) CloseHandle(thread);
    else {
        if(settings_signal) CloseHandle(settings_signal);
        if(persist_done) CloseHandle(persist_done);
        settings_signal=nullptr;persist_done=nullptr;
    }
    // Missing options/conflict normalization are pending until Write succeeds.
    InterlockedExchange(&persisted_generation,startup_options_pending?-1:LONG(settings.generation));
    if(startup_options_pending && settings_signal)SetEvent(settings_signal);
    if(default_ini_failed)LogEvent(LogKind::Warning,"warning","default SpotifyHistory.ini could not be created; using built-in settings");
    if(migration_failed)LogEvent(LogKind::Warning,"warning","settings Unicode migration could not be completed; original file retained");
    const auto configured_template=settings_file::Find(file.text,L"MusicPathTemplate");
    std::wstring parsed_template;
    if(ReadMusicLayout(settings_file::Find(file.text,L"MusicLayout"))==MusicLayout::Custom&&
       (!ReadMusicPathTemplate(configured_template,parsed_template)||parsed_template.empty()))
        LogEvent(LogKind::Warning,"warning","MusicPathTemplate is empty, invalid or repeated; using the organized layout. The INI entry was retained for correction.");
    if(!thread)LogEvent(LogKind::Failure,"failed","settings persistence worker unavailable; changes cannot be saved");
}
bool ReadStartupProtectionSetting(HMODULE proxy) noexcept {
    try {
        const auto path=StartupSettingsPath(proxy);
        if(path.empty())return true;
        const settings_file::Snapshot file(path);
        if(!file.readable)return true;
        Settings parsed;
        ReadStartupProtectionText(parsed,file.text);
        return parsed.startup_protection;
    }catch(...){return true;}
}
bool ReadBlockUpdatesSetting(HMODULE proxy) noexcept {
    try {
        const auto path=StartupSettingsPath(proxy);
        if(path.empty())return true;
        const settings_file::Snapshot file(path);
        Settings parsed;
        ReadBlockUpdates(parsed,file);
        return parsed.block_updates;
    }catch(...){return true;}
}
bool ReadDirectCrashDumpsToNullSetting(HMODULE proxy) noexcept {
    try {
        const auto path=StartupSettingsPath(proxy);
        if(path.empty())return true;
        if(!ReadDownloads(path))return false;
        Settings parsed;
        ReadDirectCrashDumpsToNull(parsed,settings_file::Snapshot(path));
        return parsed.direct_crash_dumps_to_null;
    }catch(...){return true;}
}
bool DirectCrashDumpsToNull() {
    SharedSrw guard(lock);return settings.downloads&&settings.direct_crash_dumps_to_null;
}
std::size_t ReadLogMaxBytesSetting(HMODULE proxy) noexcept {
    try {
        const auto path=StartupSettingsPath(proxy);
        if(path.empty())return 5u*1024*1024;
        const settings_file::Snapshot file(path);
        Settings parsed;ReadLogMaxMiB(parsed,file.text);
        return std::size_t(parsed.log_max_mib)*1024*1024;
    }catch(...){return 5u*1024*1024;}
}
Settings GetSettings() {
    SharedSrw guard(lock);return settings;
}
bool LoggingEnabled() { return LogLevel()!=0; }
unsigned LogLevel() {return unsigned(InterlockedCompareExchange(&log_level_value,0,0));}
std::size_t LogMaxBytes() noexcept {return std::size_t(InterlockedCompareExchange(&log_max_mib_value,0,0))*1024*1024;}
bool DebugLoggingEnabled() { return LogLevel()>=4; }
bool ConnectLoggingEnabled() { return connect_logging_enabled!=0 && DebugLoggingEnabled(); }
bool NetworkingLoggingEnabled() { return networking_enabled!=0 && DebugLoggingEnabled(); }
bool HookDiagnosticsEnabled() { return hook_diagnostics_enabled!=0 && DebugLoggingEnabled(); }
bool OggEnabled() { return downloads_enabled && ogg_enabled; }
bool FlacEnabled() { return downloads_enabled && flac_enabled; }
bool AACEnabled() { return downloads_enabled && aac_enabled; }
Mp3Conversion Mp3ConversionMode() noexcept {
    return Mp3EncoderAvailable()?Mp3Conversion(InterlockedCompareExchange(&mp3_conversion_value,0,0)):Mp3Conversion::Off;
}
bool Mp3RealtimeEnabled() noexcept {
    return Mp3ConversionMode()!=Mp3Conversion::Off&&InterlockedCompareExchange(&mp3_timing_value,0,0)==1;
}
bool DownloadsEnabled() { return downloads_enabled!=0; }
unsigned CaptureEpoch() { return unsigned(InterlockedCompareExchange(&capture_epoch,0,0)); }
unsigned CaptureSpeed() { return unsigned(std::max<LONG>(1,InterlockedCompareExchange(&capture_speed_value,0,0))); }
bool CaptureAccelerationAvailable() {return InterlockedCompareExchange(&capture_acceleration_available,0,0)!=0;}
void SetCaptureAccelerationAvailable(bool available) {InterlockedExchange(&capture_acceleration_available,available?1:0);}
bool CaptureSpeedAvailable(unsigned speed) {
    return InterlockedCompareExchange(&capture_speed_value,0,0)>=0&&capture_speed::Supported(speed)&&
        (speed==1||CaptureAccelerationAvailable());
}
static unsigned enrichment_enable_revision=0;
unsigned EnrichmentEnableRevision() {
    SharedSrw guard(lock);return enrichment_enable_revision;
}
template<class Update>
static bool ChangeSettings(Update update) {
    {
        ExclusiveSrw guard(lock);
        if(!settings_signal||!update())return false;
        ++settings.generation;
    }
    SetEvent(settings_signal);
    return true;
}
static bool Set(bool value,bool& field,volatile LONG* fast,bool affects_capture=true,bool enrichment_fallback=false) {
    return ChangeSettings([&] {
        if(affects_capture && field!=value) { ++settings.capture_epoch; InterlockedExchange(&capture_epoch,LONG(settings.capture_epoch)); }
        if(&field==&settings.lyrics&&field!=value)++settings.artifact_revision;
        if(enrichment_fallback&&value&&!field)++enrichment_enable_revision;
        field=value;
        if(fast)InterlockedExchange(fast,value);
        return true;
    });
}
bool SetDownloads(bool v) { return Set(v,settings.downloads,&downloads_enabled); }
bool SetOgg(bool v) { return Set(v,settings.ogg,&ogg_enabled); }
bool SetAAC(bool v) { return Set(v,settings.aac,&aac_enabled); }
bool SetFlac(bool v) { return Set(v,settings.flac,&flac_enabled); }
static void Mp3SettingsChanged() {
    ++settings.artifact_revision;
    ++settings.capture_epoch;
    InterlockedExchange(&capture_epoch,LONG(settings.capture_epoch));
    InterlockedExchange(&mp3_conversion_value,LONG(settings.mp3_enabled?settings.mp3_conversion:Mp3Conversion::Off));
    InterlockedExchange(&mp3_timing_value,LONG(settings.mp3_timing));
}
bool SetMp3Enabled(bool enabled) {
    return ChangeSettings([&] {
        if(settings.mp3_enabled!=enabled){settings.mp3_enabled=enabled;Mp3SettingsChanged();}
        return true;
    });
}
bool SetMp3Timing(unsigned timing) {
    if(timing>1)return false;
    return ChangeSettings([&] {
        if(settings.mp3_timing!=timing){settings.mp3_timing=timing;Mp3SettingsChanged();}
        return true;
    });
}
bool SetMp3Conversion(Mp3Conversion mode) {
    if(mode!=Mp3Conversion::Off&&!FindMp3Profile(mode))return false;
    if(mode==Mp3Conversion::Off)return SetMp3Enabled(false);
    return ChangeSettings([&] {
        if(settings.mp3_conversion!=mode) {
            settings.mp3_conversion=mode;
            Mp3SettingsChanged();
        }
        return true;
    });
}
bool SetMp3KeepOriginal(bool enabled) {
    return ChangeSettings([&] {
        if(settings.mp3_keep_original!=enabled){settings.mp3_keep_original=enabled;Mp3SettingsChanged();}
        return true;
    });
}
bool SetMp3SeparateDirectory(bool enabled) {
    return ChangeSettings([&] {
        if(settings.mp3_separate_directory!=enabled){settings.mp3_separate_directory=enabled;Mp3SettingsChanged();}
        return true;
    });
}
bool SetMp3Directory(const std::wstring& directory) {
    if(!ValidMp3Directory(directory))return false;
    auto next_directory=directory;
    return ChangeSettings([&] {
        if(settings.mp3_directory!=next_directory){settings.mp3_directory.swap(next_directory);Mp3SettingsChanged();}
        return true;
    });
}
bool SetPodcasts(bool v) { return Set(v,settings.podcasts,nullptr,false); }
bool SetReadSpotifyDiskCache(bool v) { return Set(v,settings.read_spotify_disk_cache,nullptr,false,true); }
bool SetFetchMissingMetadata(bool v) { return Set(v,settings.fetch_missing_metadata,nullptr,false,true); }
bool SetFetchMissingArtwork(bool v) { return Set(v,settings.fetch_missing_artwork,nullptr,false,true); }
bool SetFetchMissingLyrics(bool v) { return Set(v,settings.fetch_missing_lyrics,nullptr,false,true); }
bool SetWindowsPlaybackFallback(bool v) { return Set(v,settings.windows_playback_fallback,nullptr,false); }
bool SetLyrics(bool v) { return Set(v,settings.lyrics,nullptr,false); }
bool SetAutoSkipDownloaded(bool v) { return Set(v,settings.auto_skip_downloaded,nullptr,false); }
static bool SetVisibleToggle(int& setting,bool enabled) {
    return ChangeSettings([&] {
        if(setting<0)return false;
        setting=enabled?1:0;
        return true;
    });
}
bool SetBlockUpdates(bool enabled) { return Set(enabled,settings.block_updates,nullptr,false); }
bool SetMarkedWhenDownloaded(bool enabled) { return Set(enabled,settings.marked_when_downloaded,nullptr,false); }
bool SetPlaylistMissingTracks(PlaylistMissingTracks mode) {
    if(unsigned(mode)>2)return false;
    return ChangeSettings([&]{settings.playlist_missing_tracks=mode;return true;});
}
bool SetPlaylistIncludeUnavailable(bool enabled) {return Set(enabled,settings.playlist_include_unavailable,nullptr,false);}
bool SetNeverPause(bool enabled) { return SetVisibleToggle(settings.never_pause,enabled); }
bool SetNetworkKillSwitch(bool enabled) { return SetVisibleToggle(settings.network_kill_switch,enabled); }
bool SetUpdateExistingMetadata(bool v) { return Set(v,settings.update_existing_metadata,nullptr,false); }
bool SetCaptureSpeed(unsigned speed) {
    if(!CaptureSpeedAvailable(speed))return false;
    return ChangeSettings([&] {
        if(settings.capture_speed!=int(speed)) {
            // Decoded-output pacing does not alter the compressed Ogg/FLAC/AAC
            // bytes already being retained. Keep their capture lifecycle alive.
            settings.capture_speed=int(speed);
            InterlockedExchange(&capture_speed_value,LONG(speed));
        }
        return true;
    });
}
bool SetSaveLocation(const std::wstring& root) {
    if(root.empty() || root.size()>2047 || !(root.size()>2 && (root[1]==L':' || root.rfind(L"\\\\",0)==0))) return false;
    const auto attributes=win32::DirectoryAttributes(WindowsPath(root));
    if(attributes!=INVALID_FILE_ATTRIBUTES && !(attributes&FILE_ATTRIBUTE_DIRECTORY)) return false;
    if(attributes==INVALID_FILE_ATTRIBUTES && !win32::PathMissing(GetLastError())) return false;
    auto next_root=root,next_location=root;const bool music=IsMusic(root);
    return ChangeSettings([&] {
        if(settings.root!=next_root||settings.music_folder!=music)++settings.destination_revision;
        settings.root.swap(next_root);
        settings.save_location.swap(next_location);
        settings.music_folder=music;
        return true;
    });
}
static void PickDirectory(HWND owner,bool mp3) {
    HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(hr))return;
    IFileOpenDialog* dialog=nullptr;
    hr=CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_IFileOpenDialog,reinterpret_cast<void**>(&dialog));
    if(SUCCEEDED(hr)) {
        DWORD flags=0; dialog->GetOptions(&flags); dialog->SetOptions(flags|FOS_PICKFOLDERS|FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST);
        dialog->SetTitle(mp3?L"To Disk — MP3 Output Folder":L"To Disk — Save Location");
        auto current=GetSettings(); IShellItem* initial=nullptr;
        const auto initial_path=mp3?ResolveDirectoryTemplate(current.mp3_directory,current.root).native():current.root;
        if(SUCCEEDED(SHCreateItemFromParsingName(initial_path.c_str(),nullptr,IID_IShellItem,reinterpret_cast<void**>(&initial)))) {
            dialog->SetFolder(initial); initial->Release();
        }
        if(SUCCEEDED(dialog->Show(owner))) {
            IShellItem* item=nullptr; PWSTR path=nullptr;
            if(SUCCEEDED(dialog->GetResult(&item))) {
                if(SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&path))) {
                    const bool ok=mp3?SetMp3Directory(path):SetSaveLocation(path);
                    if(!ok)MessageBoxW(owner,mp3?L"The MP3 output folder could not be saved.":L"The save location could not be saved.",L"To Disk",MB_OK|MB_ICONERROR);
                    CoTaskMemFree(path);
                } item->Release();
            }
        } dialog->Release();
    }
    CoUninitialize();
}
static DWORD WINAPI Picker(LPVOID owner) {PickDirectory(static_cast<HWND>(owner),false);return 0;}
static DWORD WINAPI Mp3Picker(LPVOID owner) {PickDirectory(static_cast<HWND>(owner),true);return 0;}
void PickSaveLocation(HWND owner) {
    HANDLE thread=CreateThread(nullptr,0,Picker,owner,0,nullptr); if(thread) CloseHandle(thread);
}
void PickMp3Directory(HWND owner) {
    HANDLE thread=CreateThread(nullptr,0,Mp3Picker,owner,0,nullptr);if(thread)CloseHandle(thread);
}
}
