#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>

#include "../native/tooling/legacy_update_acl.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr DWORD marker_mask=FILE_READ_DATA|FILE_READ_EA|FILE_READ_ATTRIBUTES|
    FILE_WRITE_DATA|FILE_APPEND_DATA|FILE_WRITE_EA|FILE_WRITE_ATTRIBUTES;
constexpr BYTE marker_flags=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE;

std::vector<BYTE> UserSid() {
    HANDLE token=nullptr;assert(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token));
    DWORD size=0;GetTokenInformation(token,TokenUser,nullptr,0,&size);
    std::vector<BYTE> buffer(size);assert(GetTokenInformation(token,TokenUser,buffer.data(),size,&size));
    const auto sid=reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid;
    std::vector<BYTE> result(GetLengthSid(sid));assert(CopySid(DWORD(result.size()),result.data(),sid));
    CloseHandle(token);return result;
}
bool Open(const std::wstring& path,DWORD access) {
    HANDLE value=CreateFileW(path.c_str(),access,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(value==INVALID_HANDLE_VALUE)return false;
    CloseHandle(value);return true;
}
void InstallLegacyMarker(const std::wstring& path,const std::vector<BYTE>& sid) {
    const auto user=const_cast<BYTE*>(sid.data());
    PACL current=nullptr;PSECURITY_DESCRIPTOR descriptor=nullptr;
    assert(GetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()),SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION,nullptr,nullptr,&current,nullptr,&descriptor)==ERROR_SUCCESS);
    const DWORD marker_size=sizeof(ACCESS_DENIED_ACE)-sizeof(DWORD)+GetLengthSid(user);
    const DWORD unrelated_size=sizeof(ACCESS_DENIED_ACE)-sizeof(DWORD)+GetLengthSid(user);
    std::vector<BYTE> storage((current?current->AclSize:sizeof(ACL))+marker_size+unrelated_size);
    auto* acl=reinterpret_cast<PACL>(storage.data());assert(InitializeAcl(acl,DWORD(storage.size()),ACL_REVISION));
    assert(AddAccessDeniedAceEx(acl,ACL_REVISION,marker_flags,marker_mask,user));
    assert(AddAccessDeniedAceEx(acl,ACL_REVISION,0,FILE_EXECUTE,user));
    if(current)for(DWORD i=0;i<current->AceCount;++i) {
        void* ace=nullptr;assert(GetAce(current,i,&ace));
        assert(AddAce(acl,ACL_REVISION,MAXDWORD,ace,static_cast<ACE_HEADER*>(ace)->AceSize));
    }
    assert(SetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()),SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION,nullptr,nullptr,acl,nullptr)==ERROR_SUCCESS);
    LocalFree(descriptor);
}
bool HasDeny(const std::wstring& path,const std::vector<BYTE>& sid,DWORD mask,BYTE flags) {
    const auto user=const_cast<BYTE*>(sid.data());
    PACL acl=nullptr;PSECURITY_DESCRIPTOR descriptor=nullptr;
    assert(GetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()),SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION,nullptr,nullptr,&acl,nullptr,&descriptor)==ERROR_SUCCESS);
    bool found=false;
    if(acl)for(DWORD i=0;i<acl->AceCount;++i) {
        void* raw=nullptr;assert(GetAce(acl,i,&raw));const auto* header=static_cast<ACE_HEADER*>(raw);
        if(header->AceType!=ACCESS_DENIED_ACE_TYPE)continue;
        const auto* ace=reinterpret_cast<const ACCESS_DENIED_ACE*>(raw);
        if(ace->Mask==mask&&header->AceFlags==flags&&
           EqualSid(const_cast<DWORD*>(&ace->SidStart),user))found=true;
    }
    LocalFree(descriptor);return found;
}
}

int wmain() {
    wchar_t temp[MAX_PATH]{},unique[MAX_PATH]{};
    assert(GetTempPathW(MAX_PATH,temp)&&GetTempFileNameW(temp,L"fla",0,unique));
    assert(DeleteFileW(unique)&&CreateDirectoryW(unique,nullptr));
    const std::wstring spotify=std::wstring(unique)+L"\\Spotify";
    const auto update=spotify+L"\\Update",child=update+L"\\payload.bin";
    assert(CreateDirectoryW(spotify.c_str(),nullptr)&&CreateDirectoryW(update.c_str(),nullptr));
    HANDLE file=CreateFileW(child.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(file!=INVALID_HANDLE_VALUE);CloseHandle(file);
    const auto sid=UserSid();InstallLegacyMarker(update,sid);
    assert(!Open(child,GENERIC_READ|GENERIC_WRITE));
    DWORD error=ERROR_SUCCESS;
    assert(updates::RemoveLegacyUpdateAcl(spotify.c_str(),&error)&&error==ERROR_SUCCESS);
    assert(!HasDeny(update,sid,marker_mask,marker_flags));
    assert(HasDeny(update,sid,FILE_EXECUTE,0));
    assert(Open(child,GENERIC_READ|GENERIC_WRITE));
    assert(updates::RemoveLegacyUpdateAcl(spotify.c_str(),&error));
    assert(DeleteFileW(child.c_str())&&RemoveDirectoryW(update.c_str())&&
           RemoveDirectoryW(spotify.c_str())&&RemoveDirectoryW(unique));
    std::puts("PASS: legacy Update deny is removed once without disturbing unrelated ACL entries");
    return 0;
}
