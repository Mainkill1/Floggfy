#include "../native/tooling/async_log.h"
#include "../native/tooling/history_settings.h"
#include "../native/tooling/windows_handle.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_set>

namespace log_fixture {
using history::WriteCappedLog;
constexpr size_t cap=5*1024*1024,retained=4*1024*1024;
constexpr unsigned writer_count=4,records_per_writer=128;
const std::string utf8_line="α "+std::string(1019,'x')+"\r\n";

std::wstring TempDirectory(DWORD parent){
 wchar_t root[2048]{};
 const auto length=GetTempPathW(2048,root);
 assert(length&&length<2048);
 return std::wstring(root)+L"floggfy-log-test-"+std::to_wstring(parent);
}

std::wstring EventName(DWORD parent,unsigned writer){
 return L"Local\\Floggfy-log-test-"+std::to_wstring(parent)+L"-"+std::to_wstring(writer);
}

std::string Record(unsigned writer,unsigned index){
 return "writer="+std::to_string(writer)+" record="+std::to_string(index)+" α\r\n";
}

std::wstring ExecutablePath(){
 wchar_t exe[32768]{};
 const auto length=GetModuleFileNameW(nullptr,exe,32768);
 assert(length&&length<32768);
 return std::wstring(exe,length);
}

HANDLE StartProcess(const std::wstring& exe,const std::wstring& arguments){
 auto command=L"\""+exe+L"\" "+arguments;
 STARTUPINFOW startup{};
 startup.cb=sizeof(startup);
 PROCESS_INFORMATION process{};
 assert(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process));
 CloseHandle(process.hThread);
 return process.hProcess;
}

HANDLE StartChild(const wchar_t* mode,DWORD parent,unsigned writer){
 return StartProcess(ExecutablePath(),std::wstring(mode)+L" "+std::to_wstring(parent)+L" "+std::to_wstring(writer));
}

void StartLock(HANDLE file,OVERLAPPED& range){
 assert(file!=INVALID_HANDLE_VALUE);
 assert(LockFileEx(file,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,MAXDWORD,0,&range));
}

int RunChild(const std::string& mode,DWORD parent,unsigned writer){
 const auto path=TempDirectory(parent)+L"\\Floggfy-diagnostics.log";
 win32::Handle ready{OpenEventW(EVENT_MODIFY_STATE,FALSE,EventName(parent,writer).c_str())};
 assert(ready.value);
 win32::Handle start{OpenEventW(SYNCHRONIZE,FALSE,EventName(parent,0).c_str())};
 assert(start.value);
 if(mode=="--lock"){
  win32::Handle file{CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
      nullptr,OPEN_EXISTING,0,nullptr)};
  OVERLAPPED range{};
  StartLock(file.value,range);
  assert(SetEvent(ready.value));
  assert(WaitForSingleObject(start.value,10000)==WAIT_OBJECT_0);
  assert(UnlockFileEx(file.value,0,MAXDWORD,0,&range));
  return 0;
 }
 assert(mode=="--write");
 assert(SetEvent(ready.value));
 assert(WaitForSingleObject(start.value,10000)==WAIT_OBJECT_0);
 unsigned failures=0;
 for(unsigned index=0;index<records_per_writer;++index){
  if(!WriteCappedLog(path,Record(writer,index)))++failures;
 }
 return int(failures);
}

std::string ReadLog(const std::wstring& path,size_t max_bytes=cap){
 win32::Handle file{CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr)};
 LARGE_INTEGER size{};
 assert(GetFileSizeEx(file.value,&size));
 assert(size.QuadPart>=0&&size.QuadPart<=LONGLONG(max_bytes));
 std::string data(size_t(size.QuadPart),'\0');
 DWORD got=0;
 assert(ReadFile(file.value,data.data(),DWORD(data.size()),&got,nullptr)&&got==data.size());
 return data;
}

void SeedLog(const std::wstring& path,const std::string& data){
 win32::Handle file{CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,0,nullptr)};
 DWORD written=0;
 assert(WriteFile(file.value,data.data(),DWORD(data.size()),&written,nullptr)&&written==data.size());
}

void TestConcurrentWriters(const std::wstring& path,const std::string& seed,DWORD parent,HANDLE start){
 assert(ResetEvent(start));
 SeedLog(path,seed);
 std::array<HANDLE,writer_count> children{},ready{};
 for(unsigned writer=1;writer<=writer_count;++writer){
  ready[writer-1]=CreateEventW(nullptr,TRUE,FALSE,EventName(parent,writer).c_str());
  assert(ready[writer-1]);
 }
 for(unsigned writer=1;writer<=writer_count;++writer)children[writer-1]=StartChild(L"--write",parent,writer);
 assert(WaitForMultipleObjects(writer_count,ready.data(),TRUE,10000)==WAIT_OBJECT_0);
 assert(SetEvent(start));
 assert(WaitForMultipleObjects(writer_count,children.data(),TRUE,10000)==WAIT_OBJECT_0);
 unsigned failures=0;
 for(unsigned i=0;i<writer_count;++i){
  DWORD status=0;
  assert(GetExitCodeProcess(children[i],&status));
  failures+=status;
  CloseHandle(children[i]);
  CloseHandle(ready[i]);
 }
 std::unordered_set<std::string> expected;
 for(unsigned writer=1;writer<=writer_count;++writer){
  for(unsigned index=0;index<records_per_writer;++index)expected.insert(Record(writer,index));
 }
 const auto data=ReadLog(path);
 // A single trim leaves about 4 MiB of complete seed lines followed by all
 // concurrently appended records, which fit easily within the cap.
 size_t offset=0;
 while(data.compare(offset,utf8_line.size(),utf8_line)==0)offset+=utf8_line.size();
 assert(offset>=retained-utf8_line.size()&&offset<=retained);
 while(offset<data.size()){
  const auto end=data.find('\n',offset);
  assert(end!=std::string::npos);
  assert(expected.erase(data.substr(offset,end-offset+1))==1);
  offset=end+1;
 }
 if(failures||!expected.empty())std::fprintf(stderr,"Concurrent Windows log writes failed=%u missing=%zu\n",failures,expected.size());
 assert(failures==0&&expected.empty());
}

void TestWriterWaits(const std::wstring& path,DWORD parent,HANDLE start,bool legacy_reader){
 assert(ResetEvent(start));
 SeedLog(path,"");
 HANDLE blocker=CreateFileW(path.c_str(),legacy_reader?GENERIC_READ:GENERIC_WRITE,
     FILE_SHARE_READ|(legacy_reader?0:FILE_SHARE_WRITE),nullptr,OPEN_EXISTING,0,nullptr);
 assert(blocker!=INVALID_HANDLE_VALUE);
 OVERLAPPED range{};
 if(!legacy_reader)StartLock(blocker,range);
 win32::Handle ready{CreateEventW(nullptr,TRUE,FALSE,EventName(parent,1).c_str())};
 assert(ready.value);
 win32::Handle child{StartChild(L"--write",parent,1)};
 assert(WaitForSingleObject(ready.value,10000)==WAIT_OBJECT_0);
 assert(SetEvent(start));
 assert(WaitForSingleObject(child.value,50)==WAIT_TIMEOUT);
 if(!legacy_reader)assert(UnlockFileEx(blocker,0,MAXDWORD,0,&range));
 assert(CloseHandle(blocker));
 assert(WaitForSingleObject(child.value,10000)==WAIT_OBJECT_0);
 DWORD status=0;
 assert(GetExitCodeProcess(child.value,&status)&&status==0);
 std::string expected;
 for(unsigned index=0;index<records_per_writer;++index)expected+=Record(1,index);
 assert(ReadLog(path)==expected);
}

void TestAbandonedLock(const std::wstring& path,DWORD parent,HANDLE start){
 assert(ResetEvent(start));
 SeedLog(path,"");
 win32::Handle ready{CreateEventW(nullptr,TRUE,FALSE,EventName(parent,1).c_str())};
 assert(ready.value);
 win32::Handle child{StartChild(L"--lock",parent,1)};
 assert(WaitForSingleObject(ready.value,10000)==WAIT_OBJECT_0);
 const auto began=GetTickCount64();
 assert(!WriteCappedLog(path,"blocked\r\n"));
 assert(GetTickCount64()-began<2000);
 assert(TerminateProcess(child.value,77));
 assert(WaitForSingleObject(child.value,10000)==WAIT_OBJECT_0);
 assert(WriteCappedLog(path,"recovered\r\n"));
 assert(ReadLog(path)=="recovered\r\n");
}

int RunHelperCap(){
 constexpr size_t one_mib=1024*1024,eight_mib=8*one_mib;
 const auto executable=ExecutablePath();
 const auto directory=executable.substr(0,executable.find_last_of(L'\\'));
 const auto ini=directory+L"\\SpotifyHistory.ini";
 const auto log=directory+L"\\Floggfy.log";
 const auto module=GetModuleHandleW(nullptr);
 assert(history::LogMaxBytes()==cap&&history::GetSettings().data_root.empty());
 assert(history::ReadLogMaxBytesSetting(module)==cap);
 assert(GetFileAttributesW(ini.c_str())==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND);
 SeedLog(ini,"[Debug]\r\nLogMaxMiB=8\r\n");
 const auto larger_cap=history::ReadLogMaxBytesSetting(module);
 assert(larger_cap==eight_mib);
 std::string data;
 data.reserve(6*one_mib);
 for(size_t i=0;i<6*one_mib/utf8_line.size();++i)data+=utf8_line;
 SeedLog(log,data);
 assert(WriteCappedLog(log,"helper wrote within 8 MiB\r\n",larger_cap));
 assert(ReadLog(log,larger_cap)==data+"helper wrote within 8 MiB\r\n");
 SeedLog(ini,"[Debug]\r\nLogMaxMiB=1\r\n");
 const auto smaller_cap=history::ReadLogMaxBytesSetting(module);
 assert(smaller_cap==one_mib);
 assert(WriteCappedLog(log,"helper compacted to 1 MiB\r\n",smaller_cap));
 const auto compacted=ReadLog(log,smaller_cap);
 assert(compacted.size()>utf8_line.size());
 assert(compacted.compare(0,utf8_line.size(),utf8_line)==0);
 assert(compacted.find("helper compacted to 1 MiB\r\n")!=compacted.npos);
 assert(history::LogMaxBytes()==cap&&history::GetSettings().data_root.empty());
 assert(DeleteFileW(log.c_str())&&DeleteFileW(ini.c_str()));
 puts("PASS: independent helper honors 8 MiB and 1 MiB INI caps without initializing settings");
 return 0;
}

void TestLargeCapCompaction(const std::wstring& path) {
 constexpr size_t large_cap=16*1024*1024,retained_limit=8*1024*1024;
 std::string seed;
 seed.reserve(large_cap);
 for(size_t i=0;i<large_cap/utf8_line.size();++i)seed+=utf8_line;
 SeedLog(path,seed);
 const std::string append="after compaction α\r\n";
 assert(WriteCappedLog(path,append,large_cap));
 const auto compacted=ReadLog(path,large_cap);
 assert(compacted.size()==retained_limit+append.size());
 assert(std::string_view(compacted).substr(0,retained_limit)==std::string_view(seed).substr(large_cap-retained_limit));
 assert(compacted.compare(retained_limit,append.size(),append)==0);
}

void TestHelperCap(const std::wstring& directory){
 const auto executable=directory+L"\\log-helper-test.exe";
 assert(CopyFileW(ExecutablePath().c_str(),executable.c_str(),TRUE));
 win32::Handle child{StartProcess(executable,L"--helper-cap")};
 assert(WaitForSingleObject(child.value,10000)==WAIT_OBJECT_0);
 DWORD status=0;
 assert(GetExitCodeProcess(child.value,&status)&&status==0);
 assert(DeleteFileW(executable.c_str()));
}

void Run(bool cross_process){
 const auto parent=GetCurrentProcessId();
 const auto directory=TempDirectory(parent);
 assert(CreateDirectoryW(directory.c_str(),nullptr));
 const auto path=directory+L"\\Floggfy-diagnostics.log";
 assert(utf8_line.size()==1024);
 std::string data;
 data.reserve(cap);
 for(size_t i=0;i<cap/utf8_line.size();++i)data+=utf8_line;
 SeedLog(path,data);
 assert(WriteCappedLog(path,"new\r\n"));
 assert(ReadLog(path)==data.substr(cap-retained)+"new\r\n");
 // Compaction must leave headroom rather than rewrite almost 5 MiB per line.
 assert(WriteCappedLog(path,"again\r\n"));
 assert(ReadLog(path)==data.substr(cap-retained)+"new\r\nagain\r\n");
 assert(!WriteCappedLog(path,std::string(cap+1,'x')));
 assert(!WriteCappedLog(path+L"\\missing","failed test\r\n"));
 if(cross_process){
  win32::Handle start{CreateEventW(nullptr,TRUE,FALSE,EventName(parent,0).c_str())};
  assert(start.value);
  TestConcurrentWriters(path,data,parent,start.value);
  TestWriterWaits(path,parent,start.value,false);
  TestWriterWaits(path,parent,start.value,true);
  TestAbandonedLock(path,parent,start.value);
  TestHelperCap(directory);
  TestLargeCapCompaction(path);
 }
 assert(DeleteFileW(path.c_str()));
 assert(RemoveDirectoryW(directory.c_str()));
 puts(cross_process?"PASS: Windows log cap, concurrent processes, contended and abandoned locks":
     "PASS: Windows log cap and complete UTF-8 line eviction");
}
}

// The networking fixture includes these cap assertions under a renamed entry
// point. Only the standalone executable can be launched as a writer child.
#ifdef main
int main(){
 log_fixture::Run(false);
 return 0;
}
#else
int main(int argc,char** argv){
 if(argc==2&&std::string_view(argv[1])=="--helper-cap")return log_fixture::RunHelperCap();
 if(argc==4)return log_fixture::RunChild(argv[1],std::strtoul(argv[2],nullptr,10),std::strtoul(argv[3],nullptr,10));
 assert(argc==1);
 log_fixture::Run(true);
 return 0;
}
#endif
