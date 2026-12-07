#include "update_folder_acl.h"
#include "legacy_update_acl.h"

#include <aclapi.h>
#include <shlobj.h>
#include <cstring>
#include <new>
#include <vector>

namespace updates {
namespace {
constexpr DWORD target_mask=FILE_READ_DATA|FILE_READ_EA|FILE_READ_ATTRIBUTES|
    FILE_WRITE_DATA|FILE_APPEND_DATA|FILE_WRITE_EA|FILE_WRITE_ATTRIBUTES|DELETE|FILE_DELETE_CHILD;
constexpr BYTE target_flags=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE;
constexpr DWORD sharing=FILE_SHARE_READ|FILE_SHARE_WRITE;
struct Handle {
    HANDLE value=INVALID_HANDLE_VALUE;
    ~Handle(){Close();}
    void Close() noexcept {if(value!=INVALID_HANDLE_VALUE&&value){CloseHandle(value);value=INVALID_HANDLE_VALUE;}}
};
struct Security {
    PSECURITY_DESCRIPTOR descriptor=nullptr;PACL acl=nullptr;
    SECURITY_DESCRIPTOR_CONTROL control=0;
    ~Security(){LocalFree(descriptor);}
    DWORD Read(HANDLE handle) noexcept {
        DWORD error=GetSecurityInfo(handle,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,
            nullptr,nullptr,&acl,nullptr,&descriptor);
        if(error)return error;
        // Turning a null DACL into a deny-only DACL would revoke unrelated access.
        if(!acl)return ERROR_INVALID_ACL;
        DWORD revision=0;
        if(!GetSecurityDescriptorControl(descriptor,&control,&revision))return GetLastError();
        return ERROR_SUCCESS;
    }
};
struct Ownership {
    char magic[8];DWORD volume,index_high,index_low,sid_size;
    BYTE sid[SECURITY_MAX_SID_SIZE];
};
void Result(DWORD* output,DWORD value) noexcept {if(output)*output=value;}
bool Missing(DWORD error) noexcept {return error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND;}
DWORD Pin(const std::wstring& path,DWORD access,Handle& handle,BY_HANDLE_FILE_INFORMATION* output=nullptr) noexcept {
    handle.value=CreateFileW(path.c_str(),access,sharing,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(handle.value==INVALID_HANDLE_VALUE)return GetLastError();
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(handle.value,&info))return GetLastError();
    if(!(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
       (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))return ERROR_REPARSE_TAG_INVALID;
    if(output)*output=info;
    return ERROR_SUCCESS;
}
bool Marker(const ACE_HEADER* header,PSID sid,DWORD mask,BYTE flags) noexcept {
    if(header->AceType!=ACCESS_DENIED_ACE_TYPE||header->AceFlags!=flags||
       header->AceSize<sizeof(ACCESS_DENIED_ACE))return false;
    const auto* ace=reinterpret_cast<const ACCESS_DENIED_ACE*>(header);
    return ace->Mask==mask&&EqualSid(const_cast<DWORD*>(&ace->SidStart),sid);
}
DWORD Contains(const Security& security,PSID sid,DWORD mask,BYTE flags,bool& found) noexcept {
    found=false;
    for(DWORD i=0;i<security.acl->AceCount;++i){
        void* raw=nullptr;if(!GetAce(security.acl,i,&raw))return GetLastError();
        if(Marker(static_cast<ACE_HEADER*>(raw),sid,mask,flags))found=true;
    }
    return ERROR_SUCCESS;
}
DWORD Change(HANDLE handle,PSID sid,DWORD mask,BYTE flags,bool enabled) {
    Security old;DWORD error=old.Read(handle);if(error)return error;
    bool found=false;error=Contains(old,sid,mask,flags,found);if(error||found==enabled)return error;
    const DWORD extra=enabled?DWORD(sizeof(ACCESS_DENIED_ACE)-sizeof(DWORD)+GetLengthSid(sid)):0;
    if(old.acl->AclSize>MAXWORD-extra)return ERROR_ALLOTTED_SPACE_EXCEEDED;
    std::vector<BYTE> bytes(old.acl->AclSize+extra);
    auto* replacement=reinterpret_cast<PACL>(bytes.data());
    if(!InitializeAcl(replacement,DWORD(bytes.size()),old.acl->AclRevision))return GetLastError();
    if(enabled&&!AddAccessDeniedAceEx(replacement,old.acl->AclRevision,flags,mask,sid))return GetLastError();
    for(DWORD i=0;i<old.acl->AceCount;++i){
        void* raw=nullptr;if(!GetAce(old.acl,i,&raw))return GetLastError();
        const auto* header=static_cast<ACE_HEADER*>(raw);
        if(!Marker(header,sid,mask,flags)&&
           !AddAce(replacement,old.acl->AclRevision,MAXDWORD,raw,header->AceSize))return GetLastError();
    }
    const DWORD protection=(old.control&SE_DACL_PROTECTED)?PROTECTED_DACL_SECURITY_INFORMATION:
        UNPROTECTED_DACL_SECURITY_INFORMATION;
    error=SetSecurityInfo(handle,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION|protection,
        nullptr,nullptr,replacement,nullptr);
    if(error)return error;
    Security checked;error=checked.Read(handle);if(error)return error;
    error=Contains(checked,sid,mask,flags,found);
    return error?error:(found==enabled?ERROR_SUCCESS:ERROR_ACCESS_DENIED);
}
DWORD UserSid(std::vector<BYTE>& bytes) {
    Handle token;token.value=nullptr;
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token.value))return GetLastError();
    DWORD size=0;GetTokenInformation(token.value,TokenUser,nullptr,0,&size);
    if(!size)return GetLastError();
    std::vector<BYTE> info(size);
    if(!GetTokenInformation(token.value,TokenUser,info.data(),size,&size))return GetLastError();
    const auto sid=reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid;
    bytes.resize(GetLengthSid(sid));
    return CopySid(DWORD(bytes.size()),bytes.data(),sid)?ERROR_SUCCESS:GetLastError();
}
Ownership Identity(const BY_HANDLE_FILE_INFORMATION& info,const std::vector<BYTE>& sid) noexcept {
    Ownership result{};std::memcpy(result.magic,"FUPACL1",8);
    result.volume=info.dwVolumeSerialNumber;result.index_high=info.nFileIndexHigh;
    result.index_low=info.nFileIndexLow;result.sid_size=DWORD(sid.size());
    std::memcpy(result.sid,sid.data(),sid.size());return result;
}
DWORD ReadOwnership(HANDLE file,const Ownership& expected) noexcept {
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(file,&info))return GetLastError();
    if(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))return ERROR_REPARSE_TAG_INVALID;
    LARGE_INTEGER size{};if(!GetFileSizeEx(file,&size))return GetLastError();
    if(size.QuadPart!=sizeof(Ownership))return ERROR_INVALID_DATA;
    Ownership value{};DWORD count=0;
    if(!ReadFile(file,&value,sizeof(value),&count,nullptr))return GetLastError();
    if(count!=sizeof(value)||std::memcmp(&value,&expected,sizeof(value)))return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}
struct Mutex {
    Handle handle;bool locked=false;
    ~Mutex(){if(locked)ReleaseMutex(handle.value);}
    DWORD Acquire(const BY_HANDLE_FILE_INFORMATION& info) noexcept {
        wchar_t name[128]{};
        swprintf(name,128,L"Local\\FloggfyUpdateAcl-%08lx-%08lx-%08lx",info.dwVolumeSerialNumber,
            info.nFileIndexHigh,info.nFileIndexLow);
        handle.value=CreateMutexW(nullptr,FALSE,name);if(!handle.value)return GetLastError();
        const DWORD wait=WaitForSingleObject(handle.value,5000);
        locked=wait==WAIT_OBJECT_0||wait==WAIT_ABANDONED;
        return locked?ERROR_SUCCESS:(wait==WAIT_TIMEOUT?ERROR_BUSY:GetLastError());
    }
};
DWORD Configure(const std::wstring& parent_path,const std::wstring& state_path,bool enabled) {
    if(parent_path.empty()||state_path.empty())return ERROR_INVALID_PARAMETER;
    Handle parent;BY_HANDLE_FILE_INFORMATION parent_info{};
    // MAXIMUM_ALLOWED intentionally suppresses SetSecurityInfo inheritance propagation here:
    // this self-only guard must not walk or rewrite Spotify's cache tree.
    DWORD error=Pin(parent_path,MAXIMUM_ALLOWED,parent,&parent_info);
    if(enabled&&Missing(error)){
        parent.Close();
        if(!CreateDirectoryW(parent_path.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return GetLastError();
        error=Pin(parent_path,MAXIMUM_ALLOWED,parent,&parent_info);
    }
    if(error)return !enabled&&Missing(error)?ERROR_SUCCESS:error;
    Mutex mutex;error=mutex.Acquire(parent_info);if(error)return error;
    std::vector<BYTE> sid;error=UserSid(sid);if(error)return error;
    Security parent_acl;error=parent_acl.Read(parent.value);if(error)return error;
    bool parent_guard=false;error=Contains(parent_acl,sid.data(),FILE_DELETE_CHILD,0,parent_guard);if(error)return error;
    const std::wstring update_path=parent_path+L"\\Update";
    if(enabled&&!CreateDirectoryW(update_path.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return GetLastError();
    Handle target;error=Pin(update_path,READ_CONTROL|WRITE_DAC,target);
    const bool has_target=error==ERROR_SUCCESS;
    if(error&&!(Missing(error)&&!enabled))return error;
    if(has_target){Security acl;error=acl.Read(target.value);if(error)return error;}
    if(enabled&&!CreateDirectoryW(state_path.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return GetLastError();
    Handle state;error=Pin(state_path,FILE_READ_ATTRIBUTES,state);
    const bool has_state=error==ERROR_SUCCESS;
    if(error&&!(Missing(error)&&!enabled))return error;
    const std::wstring record_path=state_path+L"\\update-folder-acl.dat";
    const auto identity=Identity(parent_info,sid);
    Handle record;bool owns_parent=false;
    if(has_state){
        record.value=CreateFileW(record_path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(record.value!=INVALID_HANDLE_VALUE){
            error=ReadOwnership(record.value,identity);if(error)return error;
            owns_parent=true;
        } else if(!Missing(GetLastError()))return GetLastError();
    }
    if(enabled&&!parent_guard&&!owns_parent){
        record.value=CreateFileW(record_path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(record.value==INVALID_HANDLE_VALUE)return GetLastError();
        DWORD count=0;
        if(!WriteFile(record.value,&identity,sizeof(identity),&count,nullptr)||count!=sizeof(identity)||
           !FlushFileBuffers(record.value)){
            error=GetLastError();if(!error)error=ERROR_WRITE_FAULT;
            record.Close();DeleteFileW(record_path.c_str());return error;
        }
        // Durable intent precedes the parent ACL change. Retain it on any later failure.
        owns_parent=true;
    }
    if(enabled){
        if(!parent_guard){error=Change(parent.value,sid.data(),FILE_DELETE_CHILD,0,true);if(error)return error;}
        if(has_target){
            if(!RemoveLegacyUpdateAcl(parent_path.c_str(),&error))return error;
            error=Change(target.value,sid.data(),target_mask,target_flags,true);if(error)return error;
        }
    } else {
        if(has_target){
            error=Change(target.value,sid.data(),target_mask,target_flags,false);if(error)return error;
            if(!RemoveLegacyUpdateAcl(parent_path.c_str(),&error))return error;
        }
        if(owns_parent){
            error=Change(parent.value,sid.data(),FILE_DELETE_CHILD,0,false);if(error)return error;
            record.Close();
            if(!DeleteFileW(record_path.c_str())&&!Missing(GetLastError()))return GetLastError();
        }
    }
    return ERROR_SUCCESS;
}
}
bool SetUpdateFolderProtection(const std::wstring& spotify_directory,
    const std::wstring& state_directory,bool enabled,DWORD* output) noexcept {
    Result(output,ERROR_SUCCESS);
    try {const DWORD error=Configure(spotify_directory,state_directory,enabled);Result(output,error);return error==ERROR_SUCCESS;}
    catch(const std::bad_alloc&){Result(output,ERROR_NOT_ENOUGH_MEMORY);return false;}
    catch(...){Result(output,ERROR_UNHANDLED_EXCEPTION);return false;}
}
bool ConfigureUpdateFolderProtection(const std::wstring& state_directory,bool enabled,DWORD* output) noexcept {
    Result(output,ERROR_SUCCESS);PWSTR local=nullptr;
    const HRESULT result=SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local);
    if(FAILED(result)){CoTaskMemFree(local);Result(output,HRESULT_FACILITY(result)==FACILITY_WIN32?
        HRESULT_CODE(result):ERROR_PATH_NOT_FOUND);return false;}
    try {const std::wstring parent=std::wstring(local)+L"\\Spotify";CoTaskMemFree(local);
        return SetUpdateFolderProtection(parent,state_directory,enabled,output);}
    catch(...){CoTaskMemFree(local);Result(output,ERROR_NOT_ENOUGH_MEMORY);return false;}
}
}
