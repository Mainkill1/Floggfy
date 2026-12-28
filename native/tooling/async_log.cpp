#define WIN32_LEAN_AND_MEAN
#include "log_file_lock.h"
#include "async_log.h"
#include "startup_failure.h"
#include "history_settings.h"
#include "runtime_paths.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdio>
#include <limits>
#include <string>
#include "networking_summary.h"
#include "hook_diagnostics.h"
#include <atomic>
namespace history {namespace {
constexpr size_t batch_size=16;
constexpr size_t line_capacity=1100;
constexpr size_t retained_limit=8*1024*1024;
enum class LogLane {Activity,Diagnostic,Networking,Hook};
enum class LogWrite {Written,Busy,Failed};
static LogWrite TryWriteCappedLog(const std::wstring& path,std::string_view line,size_t cap,DWORD wait_ms);
struct Record {
 char event[16]{};
 char detail[768]{};
 SYSTEMTIME utc{};
 ULONGLONG observed_ms=0,sequence=0;
};
using RecordBatch=std::array<Record,batch_size+1>;
struct LogQueue {
 std::array<Record,128> records{};
 size_t head=0,tail=0,count=0;
 ULONGLONG sequence=0,next_omission_report=0;
 // Retry the same serialized batch before taking another from the queue.
 std::array<char,(batch_size+1)*line_capacity> pending{};
 size_t pending_size=0;
 ULONGLONG retry_at=0;
 std::atomic<unsigned long> omitted{0};
 SRWLOCK lock=SRWLOCK_INIT;
};
static LogQueue activity_queue,diagnostic_queue,networking_queue,hook_queue;
static std::atomic<HANDLE> signal{nullptr};
static SRWLOCK logger_start_lock=SRWLOCK_INIT;
static ULONGLONG logger_retry_at=0;
static void Omit(LogQueue& queue) noexcept {
 auto value=queue.omitted.load(std::memory_order_relaxed);
 while(value!=std::numeric_limits<unsigned long>::max()&&
       !queue.omitted.compare_exchange_weak(value,value+1,std::memory_order_relaxed)){}
}
static void CopyText(char* target,size_t capacity,std::string_view source) noexcept {
 auto length=std::min(source.size(),capacity-1);
 // All native strings are UTF-8. Truncation must not split its final code point.
 if(length<source.size())while(length&&(static_cast<unsigned char>(source[length])&0xc0)==0x80)--length;
 if(length)std::memcpy(target,source.data(),length);
 target[length]=0;
 for(size_t i=0;i<length;++i)if(static_cast<unsigned char>(target[i])<32)target[i]=' ';
}
static void Stamp(Record& record) noexcept {
 record.observed_ms=GetTickCount64();GetSystemTime(&record.utc);
}
static void Push(LogQueue& queue,const char* event,std::string_view text) noexcept {
 const auto wake=signal.load(std::memory_order_acquire);
 if(!wake)return;
 if(!TryAcquireSRWLockExclusive(&queue.lock)){Omit(queue);return;}
 if(queue.count<queue.records.size()) {
  auto& record=queue.records[queue.tail];
  CopyText(record.event,sizeof(record.event),event?std::string_view(event):std::string_view{});
  CopyText(record.detail,sizeof(record.detail),text);
  // Stamp enqueue time, not eventual disk-write time, to correlate delayed work.
  Stamp(record);record.sequence=++queue.sequence;
  queue.tail=(queue.tail+1)%queue.records.size();++queue.count;
 }else Omit(queue);
 ReleaseSRWLockExclusive(&queue.lock);SetEvent(wake);
}
// Renderer input is claimed before filtering and strictly reconstructed before
// entering either queue. Disabling diagnostics cannot expose raw console text.
static void RouteRendererDiagnostic(std::string_view text) noexcept {
 if(!DebugLoggingEnabled())return;
 std::string summary;
 const auto kind=SanitizeRendererDiagnostic(text,summary);
 if(kind==RendererDiagnosticKind::Invalid)return;
 const bool networking=text.substr(0,19)=="FLOGGFY_NETWORK_V1:";
 if(networking&&!NetworkingLoggingEnabled())return;
 if((text.substr(0,23)=="FLOGGFY_STATUS:connect "||text.substr(0,23)=="FLOGGFY_STATUS:control ")&&!ConnectLoggingEnabled())return;
 Push(networking?networking_queue:diagnostic_queue,networking?"network":"debug",summary);
}
static size_t TakeBatch(LogQueue& queue,Record* records,size_t capacity) noexcept {
 AcquireSRWLockExclusive(&queue.lock);
 const auto count=std::min(queue.count,capacity);
 for(size_t i=0;i<count;++i) {
  records[i]=queue.records[queue.head];SecureZeroMemory(&queue.records[queue.head],sizeof(Record));
  queue.head=(queue.head+1)%queue.records.size();
 }
 queue.count-=count;ReleaseSRWLockExclusive(&queue.lock);return count;
}
struct LocalStamp {SYSTEMTIME time{};LONGLONG offset_minutes=0;};
static LocalStamp ToLocalStamp(const SYSTEMTIME& utc) noexcept {
 LocalStamp result;result.time=utc;
 if(!SystemTimeToTzSpecificLocalTime(nullptr,&utc,&result.time))return result;
 FILETIME utc_file{},local_file{};
 if(!SystemTimeToFileTime(&utc,&utc_file)||!SystemTimeToFileTime(&result.time,&local_file))return result;
 ULARGE_INTEGER utc_ticks{},local_ticks{};
 utc_ticks.LowPart=utc_file.dwLowDateTime;utc_ticks.HighPart=utc_file.dwHighDateTime;
 local_ticks.LowPart=local_file.dwLowDateTime;local_ticks.HighPart=local_file.dwHighDateTime;
 result.offset_minutes=(LONGLONG(local_ticks.QuadPart)-LONGLONG(utc_ticks.QuadPart))/600000000LL;
 return result;
}
static size_t FormatLogRecord(const Record& record,bool diagnostics,char* line) noexcept {
 const auto stamp=ToLocalStamp(record.utc);const auto& t=stamp.time;
 const auto offset=stamp.offset_minutes<0?-stamp.offset_minutes:stamp.offset_minutes;
 const int length=diagnostics?std::snprintf(line,line_capacity,
  "%04u-%02u-%02uT%02u:%02u:%02u.%03u%c%02lld:%02lld pid=%lu mono_ms=%llu seq=%llu %s %s\r\n",
  t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,
  stamp.offset_minutes<0?'-':'+',offset/60,offset%60,
  GetCurrentProcessId(),record.observed_ms,record.sequence,record.event,record.detail):std::snprintf(line,line_capacity,
  "%04u-%02u-%02uT%02u:%02u:%02u%c%02lld:%02lld %s %s\r\n",
  t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,
  stamp.offset_minutes<0?'-':'+',offset/60,offset%60,record.event,record.detail);
 if(length>0&&length<int(line_capacity))return size_t(length);
 SecureZeroMemory(line,line_capacity);
 return 0;
}
static bool LaneEnabled(LogLane lane) noexcept {
 if(lane==LogLane::Activity)return LoggingEnabled();
 if(lane==LogLane::Networking)return NetworkingLoggingEnabled();
 if(lane==LogLane::Hook)return HookDiagnosticsEnabled();
 return DebugLoggingEnabled();
}
static const wchar_t* LaneFile(LogLane lane) noexcept {
 if(lane==LogLane::Activity)return L"\\Floggfy.log";
 if(lane==LogLane::Networking)return L"\\Floggfy-networking.log";
 if(lane==LogLane::Hook)return L"\\Floggfy-hook-diagnostics.log";
 return L"\\Floggfy-diagnostics.log";
}
static const char* LaneName(LogLane lane) noexcept {
 if(lane==LogLane::Activity)return "activity";
 if(lane==LogLane::Networking)return "networking";
 if(lane==LogLane::Hook)return "hook";
 return "diagnostic";
}
static LogWrite WriteBatch(std::string_view batch,LogLane lane) noexcept {
 try {
  const auto settings=GetSettings();
  if(settings.data_root.empty()||!LaneEnabled(lane)||batch.empty())return LogWrite::Failed;
  const auto directory=LogDirectory(settings);
  const auto cap=LogMaxBytes();
  static bool storage_warning=false;
  if(EnsureDirectory(directory)) {
   const auto result=TryWriteCappedLog(directory+LaneFile(lane),batch,cap,0);
   if(result==LogWrite::Written)storage_warning=false;
   if(result!=LogWrite::Failed)return result;
  }
  if(directory!=settings.data_root&&EnsureDirectory(settings.data_root)) {
   if(!storage_warning) {
    Record warning;Stamp(warning);CopyText(warning.event,sizeof(warning.event),"warning");
    CopyText(warning.detail,sizeof(warning.detail),"configured Floggfy storage unavailable; writing logs locally");
    char line[line_capacity];
    const auto length=FormatLogRecord(warning,false,line);
    storage_warning=TryWriteCappedLog(settings.data_root+L"\\Floggfy.log",{line,length},cap,0)==LogWrite::Written;
   }
   return TryWriteCappedLog(settings.data_root+LaneFile(lane),batch,cap,0);
  }
 }catch(...) {/* Logging failures must not stop capture or either log queue. */}
 return LogWrite::Failed;
}
static bool Drain(LogQueue& queue,LogLane lane,RecordBatch& records) noexcept {
 const auto now=GetTickCount64();
 if(now<queue.retry_at)return false;
 if(!queue.pending_size) {
  auto count=TakeBatch(queue,records.data(),batch_size);
  if(now>=queue.next_omission_report) {
   const auto omitted=queue.omitted.exchange(0,std::memory_order_relaxed);
   if(omitted) {
    auto& record=records[count++];Stamp(record);
    CopyText(record.event,sizeof(record.event),lane==LogLane::Activity?"warning":
        lane==LogLane::Networking?"network":lane==LogLane::Hook?"hook":"debug");
    std::snprintf(record.detail,sizeof(record.detail),"logger %s records omitted=%lu; evidence incomplete",LaneName(lane),omitted);
    // Queue sequences describe producer records only; zero identifies this
    // worker-generated aggregate. Never requeue it into a saturated lane.
    queue.next_omission_report=now+5000;
   }
  }
  if(!count)return false;
  if(LaneEnabled(lane)){
   for(size_t i=0;i<count;++i)
    queue.pending_size+=FormatLogRecord(records[i],lane!=LogLane::Activity,queue.pending.data()+queue.pending_size);
  }
  SecureZeroMemory(records.data(),count*sizeof(Record));
 }
 if(queue.pending_size&&WriteBatch({queue.pending.data(),queue.pending_size},lane)==LogWrite::Busy) {
  queue.retry_at=GetTickCount64()+100;
  return false;
 }
 SecureZeroMemory(queue.pending.data(),queue.pending_size);
 queue.pending_size=0;queue.retry_at=0;
 return true;
}
static DWORD WINAPI Run(LPVOID wake) {
 RecordBatch records{};
 for(;;) {
  PollHookDiagnostics();
  // A bounded batch from each lane keeps disk work fair. Optional observations
  // never reserve normal activity slots, including basic debug messages.
  const bool activity=Drain(activity_queue,LogLane::Activity,records);
  const bool diagnostics=Drain(diagnostic_queue,LogLane::Diagnostic,records);
  const bool networking=Drain(networking_queue,LogLane::Networking,records);
  const bool hook=Drain(hook_queue,LogLane::Hook,records);
  if(!activity&&!diagnostics&&!networking&&!hook) {
   const bool retry=activity_queue.pending_size||diagnostic_queue.pending_size||networking_queue.pending_size||hook_queue.pending_size;
   WaitForSingleObject(wake,retry?100:HookDiagnosticsEnabled()?500:1000);
  }
 }
}
static bool CompactLog(HANDLE file,LONGLONG size,size_t budget){
 std::array<char,64*1024> buffer;
 LARGE_INTEGER source{},destination{};
 source.QuadPart=budget?size-static_cast<LONGLONG>(budget)-1:size;
 bool at_record_boundary=false;
 while(source.QuadPart<size){
  const auto request=DWORD(std::min<LONGLONG>(buffer.size(),size-source.QuadPart));
  DWORD read=0;
  if(!SetFilePointerEx(file,source,nullptr,FILE_BEGIN)||
     !ReadFile(file,buffer.data(),request,&read,nullptr)||read!=request)return false;
  source.QuadPart+=read;
  DWORD offset=0;
  if(!at_record_boundary){
   const auto newline=static_cast<const char*>(std::memchr(buffer.data(),'\n',read));
   if(!newline)continue;
   offset=DWORD(newline-buffer.data()+1);
   at_record_boundary=true;
  }
  const auto keep=read-offset;
  if(!keep)continue;
  // Copy forward within the file. The destination only overlaps bytes already read.
  DWORD written=0;
  if(!SetFilePointerEx(file,destination,nullptr,FILE_BEGIN)||
     !WriteFile(file,buffer.data()+offset,keep,&written,nullptr)||written!=keep)return false;
  destination.QuadPart+=written;
 }
 return SetFilePointerEx(file,destination,nullptr,FILE_BEGIN)&&SetEndOfFile(file);
}
static LogWrite TryWriteCappedLog(const std::wstring& path,std::string_view line,size_t cap,DWORD wait_ms){
 if(cap>MAXDWORD||line.empty()||line.size()>cap||line.back()!='\n')return LogWrite::Failed;
 const win32::LockedLogFile file{WindowsPath(path).c_str(),wait_ms};
 if(!file)return file.busy()?LogWrite::Busy:LogWrite::Failed;
 const auto h=file.get();
 LARGE_INTEGER size{},pos{};bool ok=GetFileSizeEx(h,&size)!=0;
 if(ok&&size.QuadPart<0)ok=false;
 if(ok&&size.QuadPart>static_cast<LONGLONG>(cap-line.size())) {
  // Keep recent complete lines and bound the copy when the configured cap is large.
  const auto budget=std::min({size_t(4ULL*cap/5),cap-line.size(),retained_limit});
  ok=CompactLog(h,size.QuadPart,budget);
 }else if(ok)ok=SetFilePointerEx(h,pos,nullptr,FILE_END)!=0;
 DWORD written=0;
 if(ok)ok=WriteFile(h,line.data(),DWORD(line.size()),&written,nullptr)&&written==line.size();
 return ok?LogWrite::Written:LogWrite::Failed;
}
}
bool WriteCappedLog(const std::wstring& path,const std::string& line){
 return WriteCappedLog(path,line,LogMaxBytes());
}
bool WriteCappedLog(const std::wstring& path,const std::string& line,std::size_t max_bytes){
 return TryWriteCappedLog(path,line,max_bytes,500)==LogWrite::Written;
}
void StartLogger(){
 if(!TryAcquireSRWLockExclusive(&logger_start_lock))return;
 const auto now=GetTickCount64();
 if(signal||now<logger_retry_at){ReleaseSRWLockExclusive(&logger_start_lock);return;}
 startup::Failure failure{"event-create","CreateEventW-failed"};
 const auto wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
 if(wake) {
  auto thread=CreateThread(nullptr,0,Run,wake,0,nullptr);
  if(thread) {
   signal.store(wake,std::memory_order_release);
   SetThreadPriority(thread,THREAD_PRIORITY_BELOW_NORMAL);CloseHandle(thread);
   logger_retry_at=0;ReleaseSRWLockExclusive(&logger_start_lock);
   QueueNetworkingDiagnostic("direction=local source=session coverage=decoded-connect,client-state,local-actions,own-enrichment unknown=other-traffic,command-execution mode=read-only raw-payloads=excluded credentials=excluded media=excluded");
   return;
  }
  failure={"thread-create","CreateThread-failed",GetLastError()};
  CloseHandle(wake);
 }else failure.win32_error=GetLastError();
 logger_retry_at=now+1000;ReleaseSRWLockExclusive(&logger_start_lock);
 HMODULE owner=nullptr;
 GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
     reinterpret_cast<LPCWSTR>(&StartLogger),&owner);
 startup::HandleFailure(owner,"logger",failure);
}
void LogEvent(LogKind kind,const char* event,const std::string& detail) {
 if(IsRendererDiagnostic(std::string_view(detail))) {RouteRendererDiagnostic(detail);return;}
 if(kind==LogKind::Diagnostic) {if(DebugLoggingEnabled())Push(diagnostic_queue,event,detail);return;}
 const auto required=kind==LogKind::Activity?2u:1u;
 if(LogLevel()<required)return;
 Push(activity_queue,kind==LogKind::Warning?"warning":kind==LogKind::Failure?"failed":event,detail);
}
void QueueNetworkingDiagnostic(const char* message) noexcept {
 if(!message)return;
 const std::string_view text(message,strnlen(message,768));
 if(IsRendererDiagnostic(text)){RouteRendererDiagnostic(text);return;}
 if(NetworkingLoggingEnabled())Push(networking_queue,"network",text);
}
void QueueHookDiagnostic(const char* message) noexcept {
 if(!message||!HookDiagnosticsEnabled())return;
 const std::string_view text(message,strnlen(message,768));Push(hook_queue,"hook",text);
}
bool QueueRendererDiagnostic(std::wstring_view message) noexcept {
 if(!IsRendererDiagnostic(message))return false;
 if(!DebugLoggingEnabled())return true;
 const bool request=message.substr(0,19)==L"FLOGGFY_NETWORK_V1:";
 if(message.size()>(request?159u:99u))return true;
 char ascii[160]{};
 for(size_t i=0;i<message.size();++i) {
  if(message[i]==0||message[i]>127){SecureZeroMemory(ascii,sizeof(ascii));return true;}
  ascii[i]=char(message[i]);
 }
 RouteRendererDiagnostic({ascii,message.size()});SecureZeroMemory(ascii,sizeof(ascii));return true;
}
void QueueDiagnostic(const char* message) {
 if(!message)return;
 const std::string_view text(message,strnlen(message,768));
 if(IsRendererDiagnostic(text)){RouteRendererDiagnostic(text);return;}
 if(DebugLoggingEnabled())Push(diagnostic_queue,"debug",text);
}
}

namespace startup {
namespace {
constexpr DWORD alert_magic=0x46415331;
struct AlertPayload {DWORD magic,stopping;wchar_t text[34816];};
struct AlertHandle {
 HANDLE value=nullptr;
 ~AlertHandle(){if(value)CloseHandle(value);}
};
struct AlertView {
 void* value=nullptr;
 ~AlertView(){if(value)UnmapViewOfFile(value);}
};
std::wstring AlertModule(HMODULE owner) {
 wchar_t path[32768]{};const auto size=GetModuleFileNameW(owner,path,32768);
 return size&&size<32768?std::wstring(path,size):std::wstring{};
}
std::wstring AlertMutexName(const std::wstring& module) {
 unsigned long long hash=14695981039346656037ULL;
 for(auto c:module){if(c>=L'A'&&c<=L'Z')c+=L'a'-L'A';hash=(hash^unsigned(c))*1099511628211ULL;}
 wchar_t name[80];swprintf(name,80,L"Local\\FloggfyStartupAlertDialog-%016llx",hash);return name;
}
#ifndef FLOGGFY_TEST_KNOWN_FOLDER
std::atomic<unsigned> alert_attempt{0};
std::wstring AlertLabel(const char* text) {
 if(!text)return L"unknown";
 const auto size=int(strnlen(text,384));std::wstring result(size,L'\0');
 const auto used=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text,size,result.data(),size);
 if(used<=0)return L"unknown";
 result.resize(used);return result;
}
bool LaunchStartupAlert(HMODULE owner,const char* feature,const Failure& failure,bool stopping) {
 const auto module=AlertModule(owner);
 if(module.size()<4||_wcsicmp(module.c_str()+module.size()-4,L".dll")||
    !GetProcAddress(owner,"FloggfyStartupAlertW"))return false;
 const auto slash=module.find_last_of(L'\\');if(slash==module.npos)return false;
 auto text=std::wstring(stopping?L"Spotify startup was stopped.":L"Spotify is continuing with incomplete protection.")+
  L"\r\n\r\nFeature: "+AlertLabel(feature)+L"\r\nStage: "+AlertLabel(failure.stage)+
  L"\r\nReason: "+AlertLabel(failure.reason)+L"\r\nWindows error: "+std::to_wstring(failure.win32_error)+
  L"\r\nMinHook: "+AlertLabel(failure.minhook_status)+L"\r\n\r\nLocal log: "+
  module.substr(0,slash)+L"\\Floggfy\\Floggfy.log";
 if(stopping)text+=L"\r\n\r\nTo allow startup with incomplete protection, set StartupProtection=0 under [Misc] in SpotifyHistory.ini, then restart Spotify.";
 if(text.size()>=sizeof(AlertPayload::text)/sizeof(wchar_t))return false;
 wchar_t name[96];swprintf(name,96,L"Local\\FloggfyStartupAlert-%lu-%llu",GetCurrentProcessId(),GetTickCount64());
 AlertHandle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(AlertPayload),name)};
 AlertHandle ready{CreateEventW(nullptr,TRUE,FALSE,(std::wstring(name)+L"-ready").c_str())};
 if(!mapping.value||!ready.value)return false;
 AlertView view{MapViewOfFile(mapping.value,FILE_MAP_WRITE,0,0,sizeof(AlertPayload))};if(!view.value)return false;
 auto* payload=static_cast<AlertPayload*>(view.value);payload->magic=alert_magic;payload->stopping=stopping;
 std::memcpy(payload->text,text.c_str(),(text.size()+1)*sizeof(wchar_t));
 wchar_t system[MAX_PATH];const auto size=GetSystemDirectoryW(system,MAX_PATH);if(!size||size>=MAX_PATH)return false;
 const auto worker=std::wstring(system)+L"\\rundll32.exe";
 auto command=L"\""+worker+L"\" \""+module+L"\",FloggfyStartupAlert "+name;
 STARTUPINFOW info{};info.cb=sizeof(info);PROCESS_INFORMATION process{};
 if(!CreateProcessW(worker.c_str(),command.data(),nullptr,nullptr,FALSE,
      CREATE_BREAKAWAY_FROM_JOB|CREATE_NEW_PROCESS_GROUP,nullptr,nullptr,&info,&process))return false;
 AlertHandle child{process.hProcess},thread{process.hThread};
 HANDLE wait[]{ready.value,child.value}; // An acknowledged, quickly closed dialog still counts.
 return WaitForMultipleObjects(2,wait,FALSE,1000)==WAIT_OBJECT_0;
}
#endif
bool TryStartupAlert(HMODULE owner,const char* feature,const Failure& failure,bool stopping) noexcept {
#ifdef FLOGGFY_TEST_KNOWN_FOLDER
 (void)owner;(void)feature;(void)failure;(void)stopping;return false;
#else
 unsigned expected=0;
 if(!alert_attempt.compare_exchange_strong(expected,1)) {
  const auto deadline=GetTickCount64()+1500;
  while(alert_attempt.load(std::memory_order_acquire)==1&&GetTickCount64()<deadline)Sleep(1);
  return AlertLaunched();
 }
 bool sent=false;
 try{sent=LaunchStartupAlert(owner,feature,failure,stopping);}catch(...){/* Keep normal launcher error handling. */}
 if(sent)alert_launched.store(true,std::memory_order_release);
 alert_attempt.store(sent?2:3,std::memory_order_release);return sent;
#endif
}
void ShowStartupAlert(HINSTANCE owner,const wchar_t* argument) noexcept {
 try {
  constexpr std::wstring_view prefix=L"Local\\FloggfyStartupAlert-";
  if(!argument)return;
  const std::wstring_view name(argument);
  if(name.size()<=prefix.size()||name.size()>95||name.substr(0,prefix.size())!=prefix||
     name.find_first_not_of(L"0123456789-",prefix.size())!=name.npos)return;
  AlertHandle mapping{OpenFileMappingW(FILE_MAP_READ,FALSE,argument)};
  AlertHandle ready{OpenEventW(EVENT_MODIFY_STATE,FALSE,(std::wstring(name)+L"-ready").c_str())};
  if(!mapping.value||!ready.value)return;
  AlertView view{MapViewOfFile(mapping.value,FILE_MAP_READ,0,0,sizeof(AlertPayload))};if(!view.value)return;
  const auto* payload=static_cast<const AlertPayload*>(view.value);
  if(payload->magic!=alert_magic||payload->stopping>1||payload->text[34815])return;
  const std::wstring text(payload->text);const bool stopping=payload->stopping!=0;
  AlertHandle mutex{CreateMutexW(nullptr,FALSE,AlertMutexName(AlertModule(owner)).c_str())};if(!mutex.value)return;
  const auto locked=WaitForSingleObject(mutex.value,0);
  if(locked==WAIT_TIMEOUT){SetEvent(ready.value);return;} // Another helper's alert is already open.
  if(locked!=WAIT_OBJECT_0&&locked!=WAIT_ABANDONED)return;
  if(SetEvent(ready.value))MessageBoxW(nullptr,text.c_str(),L"Floggfy startup protection",
      MB_OK|MB_SETFOREGROUND|(stopping?MB_ICONERROR:MB_ICONWARNING));
  ReleaseMutex(mutex.value);
 }catch(...){/* A failed handoff retains the launcher's ordinary error path. */}
}
}
void ReportFailure(HMODULE owner,const char* feature,const Failure& failure,bool stopping) noexcept {
 SYSTEMTIME time{};GetSystemTime(&time);
 char line[768];std::snprintf(line,sizeof(line),
  "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ failed pid=%lu feature=%s stage=%s reason=%s win32_error=%lu minhook=%s action=%s\r\n",
  time.wYear,time.wMonth,time.wDay,time.wHour,time.wMinute,time.wSecond,time.wMilliseconds,
  GetCurrentProcessId(),feature,failure.stage,failure.reason,failure.win32_error,failure.minhook_status,
  stopping?"stop-startup":"continue-without-protection");
 try {
  wchar_t module[32768]{};const auto length=GetModuleFileNameW(owner,module,32768);
  if(length&&length<32768) {
   auto* slash=wcsrchr(module,L'\\');
   if(slash) {
    *slash=0;const auto ini=std::wstring(module)+L"\\SpotifyHistory.ini";
    const auto legacy=GetPrivateProfileIntW(L"To Disk",L"LogLevel",1,ini.c_str());
    if(GetPrivateProfileIntW(L"Debug",L"LogLevel",legacy,ini.c_str())==0)return;
    const auto directory=std::wstring(module)+L"\\Floggfy";
    if((CreateDirectoryW(directory.c_str(),nullptr)||GetLastError()==ERROR_ALREADY_EXISTS)&&
       history::WriteCappedLog(directory+L"\\Floggfy.log",line,history::ReadLogMaxBytesSetting(owner)))return;
   }
  }
 }catch(...) {/* Keep a debugger record if file reporting cannot complete. */}
 OutputDebugStringA(line);
}
bool HandleFailure(HMODULE owner,const char* feature,const Failure& failure) noexcept {
 const bool stopping=history::ReadStartupProtectionSetting(owner);
 if(stopping) {
  static std::atomic<unsigned> reporting{0};unsigned expected=0;
  if(reporting.compare_exchange_strong(expected,1)) {
   ReportFailure(owner,feature,failure,true);
   TryStartupAlert(owner,feature,failure,true);reporting.store(2,std::memory_order_release);
  } else {
   const auto deadline=GetTickCount64()+2500;
   while(reporting.load(std::memory_order_acquire)!=2&&GetTickCount64()<deadline)Sleep(1);
  }
  TerminateProcess(GetCurrentProcess(),AlertLaunched()?kStartupAlertExitCode:ERROR_DLL_INIT_FAILED);
  for(;;)Sleep(INFINITE);
 }
 ReportFailure(owner,feature,failure,false);return false;
}
}

extern "C" void CALLBACK FloggfyStartupAlertW(HWND,HINSTANCE owner,LPWSTR arguments,int) {
 startup::ShowStartupAlert(owner,arguments);
}
