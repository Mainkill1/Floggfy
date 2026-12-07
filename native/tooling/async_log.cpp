#define WIN32_LEAN_AND_MEAN
#include "log_file_lock.h"
#include "async_log.h"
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
static HANDLE signal=nullptr;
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
 if(!signal)return;
 if(!TryAcquireSRWLockExclusive(&queue.lock)){Omit(queue);return;}
 if(queue.count<queue.records.size()) {
  auto& record=queue.records[queue.tail];
  CopyText(record.event,sizeof(record.event),event?std::string_view(event):std::string_view{});
  CopyText(record.detail,sizeof(record.detail),text);
  // Stamp enqueue time, not eventual disk-write time, to correlate delayed work.
  Stamp(record);record.sequence=++queue.sequence;
  queue.tail=(queue.tail+1)%queue.records.size();++queue.count;
 }else Omit(queue);
 ReleaseSRWLockExclusive(&queue.lock);SetEvent(signal);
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
static DWORD WINAPI Run(LPVOID) {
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
   WaitForSingleObject(signal,retry?100:HookDiagnosticsEnabled()?500:1000);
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
void StartLogger(){if(signal)return;signal=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!signal)return;auto thread=CreateThread(nullptr,0,Run,nullptr,0,nullptr);if(thread){SetThreadPriority(thread,THREAD_PRIORITY_BELOW_NORMAL);CloseHandle(thread);
 QueueNetworkingDiagnostic("direction=local source=session coverage=decoded-connect,client-state,local-actions,own-enrichment unknown=other-traffic,command-execution mode=read-only raw-payloads=excluded credentials=excluded media=excluded");
}else{CloseHandle(signal);signal=nullptr;}}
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
