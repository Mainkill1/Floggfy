#include "legacy_update_acl.h"

#include <aclapi.h>
#include <shlobj.h>

#include <new>
#include <string>
#include <vector>

namespace updates {
namespace {
constexpr DWORD marker_mask=FILE_READ_DATA|FILE_READ_EA|FILE_READ_ATTRIBUTES|
    FILE_WRITE_DATA|FILE_APPEND_DATA|FILE_WRITE_EA|FILE_WRITE_ATTRIBUTES;
constexpr BYTE marker_flags=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE;

struct Handle {
    HANDLE value=INVALID_HANDLE_VALUE;
    ~Handle(){if(value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
};
struct Local {
    void* value=nullptr;
    ~Local(){LocalFree(value);}
};
void Result(DWORD* output,DWORD value) noexcept {if(output)*output=value;}
bool Marker(const ACE_HEADER* header,PSID sid) noexcept {
    if(!header||header->AceType!=ACCESS_DENIED_ACE_TYPE||
       header->AceFlags!=marker_flags||header->AceSize<sizeof(ACCESS_DENIED_ACE))return false;
    const auto* ace=reinterpret_cast<const ACCESS_DENIED_ACE*>(header);
    return ace->Mask==marker_mask&&EqualSid(const_cast<DWORD*>(&ace->SidStart),sid);
}
}

bool RemoveLegacyUpdateAcl(const wchar_t* spotify_directory,DWORD* output) noexcept {
    Result(output,ERROR_SUCCESS);
    try {
        if(!spotify_directory||!*spotify_directory){Result(output,ERROR_INVALID_PARAMETER);return false;}
        const std::wstring path=std::wstring(spotify_directory)+L"\\Update";
        Handle directory;
        directory.value=CreateFileW(path.c_str(),READ_CONTROL|WRITE_DAC,
            FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(directory.value==INVALID_HANDLE_VALUE) {
            const auto error=GetLastError();
            if(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND)return true;
            Result(output,error);return false;
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(directory.value,&info)){
            Result(output,GetLastError());return false;
        }
        if(!(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
           (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)){
            Result(output,ERROR_REPARSE_TAG_INVALID);return false;
        }
        Handle token;token.value=nullptr;
        if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token.value)){
            Result(output,GetLastError());return false;
        }
        DWORD token_size=0;GetTokenInformation(token.value,TokenUser,nullptr,0,&token_size);
        if(!token_size){Result(output,GetLastError());return false;}
        std::vector<BYTE> token_bytes(token_size);
        if(!GetTokenInformation(token.value,TokenUser,token_bytes.data(),token_size,&token_size)){
            Result(output,GetLastError());return false;
        }
        const auto sid=reinterpret_cast<TOKEN_USER*>(token_bytes.data())->User.Sid;
        PACL current=nullptr;PSECURITY_DESCRIPTOR descriptor=nullptr;
        const auto get_error=GetSecurityInfo(directory.value,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,
            nullptr,nullptr,&current,nullptr,&descriptor);
        Local security{descriptor};
        if(get_error!=ERROR_SUCCESS){Result(output,get_error);return false;}
        bool found=false;
        if(current)for(DWORD index=0;index<current->AceCount;++index){
            void* raw=nullptr;
            if(!GetAce(current,index,&raw)){Result(output,GetLastError());return false;}
            found=found||Marker(static_cast<ACE_HEADER*>(raw),sid);
        }
        if(!found)return true;
        std::vector<BYTE> storage(current->AclSize);
        auto* replacement=reinterpret_cast<PACL>(storage.data());
        if(!InitializeAcl(replacement,DWORD(storage.size()),ACL_REVISION)){
            Result(output,GetLastError());return false;
        }
        for(DWORD index=0;index<current->AceCount;++index){
            void* raw=nullptr;
            if(!GetAce(current,index,&raw)){Result(output,GetLastError());return false;}
            const auto* header=static_cast<ACE_HEADER*>(raw);
            if(!Marker(header,sid)&&!AddAce(replacement,ACL_REVISION,MAXDWORD,raw,header->AceSize)){
                Result(output,GetLastError());return false;
            }
        }
        SECURITY_DESCRIPTOR_CONTROL control=0;DWORD revision=0;
        if(!GetSecurityDescriptorControl(descriptor,&control,&revision)){
            Result(output,GetLastError());return false;
        }
        const auto protection=(control&SE_DACL_PROTECTED)?PROTECTED_DACL_SECURITY_INFORMATION:
            UNPROTECTED_DACL_SECURITY_INFORMATION;
        const auto set_error=SetSecurityInfo(directory.value,SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION|protection,nullptr,nullptr,replacement,nullptr);
        if(set_error!=ERROR_SUCCESS){Result(output,set_error);return false;}
        PACL verified=nullptr;PSECURITY_DESCRIPTOR checked=nullptr;
        const auto verify_error=GetSecurityInfo(directory.value,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,
            nullptr,nullptr,&verified,nullptr,&checked);
        Local verification{checked};
        if(verify_error!=ERROR_SUCCESS){Result(output,verify_error);return false;}
        if(verified)for(DWORD index=0;index<verified->AceCount;++index){
            void* raw=nullptr;
            if(!GetAce(verified,index,&raw)){Result(output,GetLastError());return false;}
            if(Marker(static_cast<ACE_HEADER*>(raw),sid)){
                Result(output,ERROR_ACCESS_DENIED);return false;
            }
        }
        return true;
    } catch(const std::bad_alloc&) {Result(output,ERROR_NOT_ENOUGH_MEMORY);return false;}
      catch(...) {Result(output,ERROR_UNHANDLED_EXCEPTION);return false;}
}

bool MigrateLegacyUpdateAcl(DWORD* output) noexcept {
    Result(output,ERROR_SUCCESS);PWSTR local=nullptr;
    const auto result=SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local);
    if(FAILED(result)) {
        CoTaskMemFree(local);
        Result(output,HRESULT_FACILITY(result)==FACILITY_WIN32?HRESULT_CODE(result):ERROR_PATH_NOT_FOUND);
        return false;
    }
    const std::wstring spotify=std::wstring(local)+L"\\Spotify";
    CoTaskMemFree(local);return RemoveLegacyUpdateAcl(spotify.c_str(),output);
}
}
