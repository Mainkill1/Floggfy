#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <winioctl.h>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
#include "../native/tooling/update_folder_acl.h"

namespace {
constexpr DWORD legacy_mask=FILE_READ_DATA|FILE_READ_EA|FILE_READ_ATTRIBUTES|FILE_WRITE_DATA|
    FILE_APPEND_DATA|FILE_WRITE_EA|FILE_WRITE_ATTRIBUTES;
constexpr BYTE inheritance=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE;
constexpr DWORD share=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE;
std::vector<BYTE> UserSid() {
    HANDLE token=nullptr;assert(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token));
    DWORD n=0;GetTokenInformation(token,TokenUser,nullptr,0,&n);std::vector<BYTE> b(n);
    assert(GetTokenInformation(token,TokenUser,b.data(),n,&n));
    const auto sid=reinterpret_cast<TOKEN_USER*>(b.data())->User.Sid;
    std::vector<BYTE> result(GetLengthSid(sid));assert(CopySid(DWORD(result.size()),result.data(),sid));
    CloseHandle(token);return result;
}
struct Acl {
    PSECURITY_DESCRIPTOR descriptor=nullptr;PACL acl=nullptr;SECURITY_DESCRIPTOR_CONTROL control=0;
    explicit Acl(const std::wstring& path) {
        assert(GetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()),SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION,nullptr,nullptr,&acl,nullptr,&descriptor)==ERROR_SUCCESS);
        DWORD revision=0;assert(GetSecurityDescriptorControl(descriptor,&control,&revision));
    }
    ~Acl(){LocalFree(descriptor);}
};
void Set(const std::wstring& path,PACL acl,DWORD protection=0) {
    assert(SetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()),SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION|protection,nullptr,nullptr,acl,nullptr)==ERROR_SUCCESS);
}
void Restore(const std::wstring& path,const Acl& acl) {
    Set(path,acl.acl,(acl.control&SE_DACL_PROTECTED)?PROTECTED_DACL_SECURITY_INFORMATION:
        UNPROTECTED_DACL_SECURITY_INFORMATION);
}
void AddDeny(const std::wstring& path,DWORD mask,BYTE flags=0) {
    Acl old(path);const auto sid=UserSid();std::vector<BYTE> b(old.acl->AclSize+64+sid.size());
    const auto acl=reinterpret_cast<PACL>(b.data());assert(InitializeAcl(acl,DWORD(b.size()),ACL_REVISION));
    assert(AddAccessDeniedAceEx(acl,ACL_REVISION,flags,mask,const_cast<BYTE*>(sid.data())));
    for(DWORD i=0;i<old.acl->AceCount;++i){void* p=nullptr;assert(GetAce(old.acl,i,&p));
        assert(AddAce(acl,ACL_REVISION,MAXDWORD,p,static_cast<ACE_HEADER*>(p)->AceSize));}
    Set(path,acl,(old.control&SE_DACL_PROTECTED)?PROTECTED_DACL_SECURITY_INFORMATION:
        UNPROTECTED_DACL_SECURITY_INFORMATION);
}
bool HasDeny(const std::wstring& path,DWORD mask,BYTE flags=0) {
    Acl acl(path);const auto sid=UserSid();
    for(DWORD i=0;i<acl.acl->AceCount;++i){void* p=nullptr;assert(GetAce(acl.acl,i,&p));
        const auto h=static_cast<ACE_HEADER*>(p);if(h->AceType!=ACCESS_DENIED_ACE_TYPE)continue;
        const auto a=reinterpret_cast<ACCESS_DENIED_ACE*>(p);
        if(a->Mask==mask&&h->AceFlags==flags&&EqualSid(&a->SidStart,const_cast<BYTE*>(sid.data())))return true;}
    return false;
}
void File(const std::wstring& path) {
    HANDLE h=CreateFileW(path.c_str(),GENERIC_WRITE,share,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(h!=INVALID_HANDLE_VALUE);CloseHandle(h);
}
bool Open(const std::wstring& path,DWORD access) {
    HANDLE h=CreateFileW(path.c_str(),access,share,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    CloseHandle(h);return true;
}
void Junction(const std::wstring& path,const std::wstring& destination) {
    struct Reparse {
        DWORD tag;WORD length,reserved,substitute_offset,substitute_length,print_offset,print_length;
        wchar_t paths[1];
    };
    const std::wstring substitute=L"\\??\\"+destination;
    const auto path_bytes=(substitute.size()+destination.size()+2)*sizeof(wchar_t);
    std::vector<BYTE> bytes(offsetof(Reparse,paths)+path_bytes);
    auto* data=reinterpret_cast<Reparse*>(bytes.data());
    data->tag=IO_REPARSE_TAG_MOUNT_POINT;data->length=WORD(bytes.size()-8);
    data->substitute_length=WORD(substitute.size()*sizeof(wchar_t));
    data->print_offset=WORD((substitute.size()+1)*sizeof(wchar_t));
    data->print_length=WORD(destination.size()*sizeof(wchar_t));
    std::memcpy(data->paths,substitute.c_str(),(substitute.size()+1)*sizeof(wchar_t));
    std::memcpy(reinterpret_cast<BYTE*>(data->paths)+data->print_offset,destination.c_str(),
        (destination.size()+1)*sizeof(wchar_t));
    assert(CreateDirectoryW(path.c_str(),nullptr));
    HANDLE h=CreateFileW(path.c_str(),GENERIC_WRITE,share,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    assert(h!=INVALID_HANDLE_VALUE);DWORD returned=0;
    assert(DeviceIoControl(h,FSCTL_SET_REPARSE_POINT,data,DWORD(bytes.size()),nullptr,0,&returned,nullptr));
    CloseHandle(h);
}
bool Configure(const std::wstring& parent,const std::wstring& state,bool enabled) {
    DWORD error=0;const bool result=updates::SetUpdateFolderProtection(parent,state,enabled,&error);
    if(!result)std::printf("Configure(%d) error=%lu\n",enabled,error);
    return result;
}
}
int wmain(int argc,wchar_t** argv) {
    if(argc==4&&std::wcscmp(argv[1],L"--restore")==0){
        DWORD error=0;
        if(!updates::SetUpdateFolderProtection(argv[2],argv[3],false,&error)){
            std::fprintf(stderr,"Update ACL restore failed: %lu\n",error);return 1;
        }
        return 0;
    }
    assert(argc==1);
    wchar_t temp[MAX_PATH]{},unique[MAX_PATH]{};
    assert(GetTempPathW(MAX_PATH,temp)&&GetTempFileNameW(temp,L"fup",0,unique));
    assert(DeleteFileW(unique)&&CreateDirectoryW(unique,nullptr));
    const std::wstring root=unique,parent=root+L"\\Spotify",state=root+L"\\State";
    const auto update=parent+L"\\Update",payload=update+L"\\payload",sibling=parent+L"\\sibling";
    const auto moved=parent+L"\\Moved",record=state+L"\\update-folder-acl.dat";
    assert(CreateDirectoryW(parent.c_str(),nullptr)&&CreateDirectoryW(update.c_str(),nullptr));
    Acl original_parent(parent);const auto sid=UserSid();std::vector<BYTE> base(256+sid.size());
    auto* full=reinterpret_cast<PACL>(base.data());assert(InitializeAcl(full,DWORD(base.size()),ACL_REVISION));
    assert(AddAccessAllowedAceEx(full,ACL_REVISION,OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE,
        FILE_ALL_ACCESS,const_cast<BYTE*>(sid.data())));
    Set(parent,full,PROTECTED_DACL_SECURITY_INFORMATION);
    Acl clean_parent(parent),clean_update(update);
    File(payload);AddDeny(update,FILE_EXECUTE);AddDeny(parent,WRITE_OWNER);
    AddDeny(update,legacy_mask,inheritance);
    assert(Configure(parent,state,true));
    assert(!HasDeny(update,legacy_mask,inheritance));
    assert(!Open(payload,FILE_READ_DATA)&&!Open(payload,FILE_WRITE_DATA));
    assert(!DeleteFileW(payload.c_str())&&GetLastError()==ERROR_ACCESS_DENIED);
    assert(!MoveFileW(update.c_str(),moved.c_str())&&GetLastError()==ERROR_ACCESS_DENIED);
    File(sibling);assert(Open(sibling,DELETE)&&DeleteFileW(sibling.c_str()));
    assert(Configure(parent,state,true));
    assert(Configure(parent,state,false));
    assert(Open(payload,GENERIC_READ|GENERIC_WRITE|DELETE));
    assert(HasDeny(update,FILE_EXECUTE)&&HasDeny(parent,WRITE_OWNER));
    assert(!HasDeny(parent,FILE_DELETE_CHILD));
    assert(Configure(parent,state,false));
    assert(DeleteFileW(payload.c_str()));
    assert(Configure(parent,state,true));
    // An ownership record from a different directory must never authorize removing its guard.
    const auto alternative=root+L"\\Alternative",alternative_update=alternative+L"\\Update";
    assert(CreateDirectoryW(alternative.c_str(),nullptr)&&CreateDirectoryW(alternative_update.c_str(),nullptr));
    AddDeny(alternative,FILE_DELETE_CHILD);
    assert(!Configure(alternative,state,false)&&HasDeny(alternative,FILE_DELETE_CHILD));
    Set(alternative,full,PROTECTED_DACL_SECURITY_INFORMATION);
    assert(RemoveDirectoryW(alternative_update.c_str())&&RemoveDirectoryW(alternative.c_str()));
    assert(!RemoveDirectoryW(update.c_str())&&GetLastError()==ERROR_ACCESS_DENIED);
    assert(!MoveFileW(update.c_str(),moved.c_str())&&GetLastError()==ERROR_ACCESS_DENIED);
    // A locked state file must fail without losing the ownership intent needed by the next call.
    HANDLE locked=CreateFileW(record.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE);assert(!Configure(parent,state,false));
    assert(HasDeny(parent,FILE_DELETE_CHILD)&&!Open(update,FILE_ADD_FILE));CloseHandle(locked);
    assert(Configure(parent,state,false)&&!HasDeny(parent,FILE_DELETE_CHILD));
    AddDeny(parent,FILE_DELETE_CHILD);
    assert(Configure(parent,state,true)&&Configure(parent,state,false));
    assert(HasDeny(parent,FILE_DELETE_CHILD)); // Preexisting manual deny remains.
    Restore(parent,clean_parent);Restore(update,clean_update);
    // State creation failure must occur before either ACL is changed.
    const auto bad_state=root+L"\\not-a-directory";File(bad_state);
    assert(!Configure(parent,bad_state,true));
    assert(!HasDeny(parent,FILE_DELETE_CHILD));assert(Open(update,FILE_ADD_FILE));
    assert(DeleteFileW(bad_state.c_str()));
    // A reparse Update must never redirect ACL changes outside the intended directory.
    assert(RemoveDirectoryW(update.c_str()));const auto other=root+L"\\Other";
    assert(CreateDirectoryW(other.c_str(),nullptr));
    Junction(update,other);
    assert(!Configure(parent,state,true)&&!HasDeny(parent,FILE_DELETE_CHILD));
    assert(RemoveDirectoryW(update.c_str()));
    const auto linked_parent=root+L"\\LinkedSpotify";
    Junction(linked_parent,other);
    assert(!Configure(linked_parent,state,true));
    assert(RemoveDirectoryW(linked_parent.c_str()));
    assert(RemoveDirectoryW(other.c_str()));
    if(!DeleteFileW(record.c_str()))assert(GetLastError()==ERROR_FILE_NOT_FOUND);
    assert(RemoveDirectoryW(state.c_str()));
    const auto fresh=root+L"\\FreshSpotify",fresh_state=root+L"\\FreshState";
    const auto fresh_update=fresh+L"\\Update";
    assert(Configure(fresh,fresh_state,true));
    assert(!RemoveDirectoryW(fresh_update.c_str())&&GetLastError()==ERROR_ACCESS_DENIED);
    assert(Configure(fresh,fresh_state,false)&&!HasDeny(fresh,FILE_DELETE_CHILD));
    assert(RemoveDirectoryW(fresh_update.c_str())&&RemoveDirectoryW(fresh.c_str()));
    assert(RemoveDirectoryW(fresh_state.c_str()));
    Restore(parent,original_parent);assert(RemoveDirectoryW(parent.c_str())&&RemoveDirectoryW(root.c_str()));
    std::puts("PASS: persistent Update ACL protects deletion, restores owned rights, and preserves unrelated policy");
    return 0;
}
