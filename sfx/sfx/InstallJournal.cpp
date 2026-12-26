// Shared native Win32 installation journal.
#include "InstallJournal.h"
#include <shlobj.h>
#include <sddl.h>
#include <aclapi.h>
#include <objbase.h>
#include <algorithm>
#include <cwchar>
#include <cstdint>
#include <utility>
#pragma comment(lib, "uuid.lib")
#include <winver.h>
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "version.lib")

namespace
{
    constexpr wchar_t prefix[] = L"sfxUninstall-";
    constexpr wchar_t journalName[] = L"install.journal";
    constexpr wchar_t exeName[] = L"sfxUninstall.exe";
    constexpr wchar_t regBase[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\";
    constexpr char header[] = "SFXJOURNAL,1\n";
    constexpr size_t maxJournal = 64 * 1024 * 1024;

    struct Handle {
        HANDLE h = INVALID_HANDLE_VALUE;
        explicit Handle(HANDLE value = INVALID_HANDLE_VALUE) : h(value) {}
        ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
        Handle(Handle&& other) noexcept : h(other.h) { other.h = INVALID_HANDLE_VALUE; }
        explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    };

    bool Equal(const std::wstring& a, const std::wstring& b)
    { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }

    bool Missing(DWORD error)
    { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }

    // Reject device paths, streams, UNC, ambiguous trailing characters and root deletion.
    bool SafePath(const std::wstring& p)
    {
        if (p.size() < 4 || p.size() >= MAX_PATH || p[1] != L':' || p[2] != L'\\' ||
            !((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z'))) return false;
        if (GetDriveTypeW(p.substr(0, 3).c_str()) != DRIVE_FIXED) return false;
        size_t start = 3;
        while (start < p.size()) {
            size_t end = p.find(L'\\', start);
            if (end == std::wstring::npos) end = p.size();
            if (end == start || p[end-1] == L'.' || p[end-1] == L' ') return false;
            auto part = p.substr(start, end-start);
            for (wchar_t c : part)
                if (c < 32 || c == L':' || c == L'"' || c == L'<' || c == L'>' ||
                    c == L'|' || c == L'?' || c == L'*' || c == L'/') return false;
            auto stem = part.substr(0, part.find(L'.'));
            if (Equal(stem,L"CON") || Equal(stem,L"PRN") || Equal(stem,L"AUX") ||
                Equal(stem,L"NUL") || Equal(stem,L"CONIN$") || Equal(stem,L"CONOUT$")) return false;
            if (stem.size() == 4 && (Equal(stem.substr(0,3),L"COM") ||
                Equal(stem.substr(0,3),L"LPT")) &&
                ((stem[3] >= L'0' && stem[3] <= L'9') || stem[3] == 0xb9 ||
                 stem[3] == 0xb2 || stem[3] == 0xb3)) return false;
            start = end + 1;
        }
        return p.back() != L'\\';
    }

    // Hold parent directory handles without FILE_SHARE_DELETE or FILE_SHARE_WRITE.
    // No junctions or links are followed, and parent renames/reparse changes are blocked.
    bool LockParents(const std::wstring& path, std::vector<Handle>& locks, DWORD& error)
    {
        for (size_t pos = path.find(L'\\',3); pos != std::wstring::npos; pos = path.find(L'\\',pos+1)) {
            Handle h(CreateFileW(path.substr(0,pos).c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!h) { error = GetLastError(); return false; }
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(h.h, &info)) { error = GetLastError(); return false; }
            if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                error = ERROR_REPARSE_TAG_INVALID; return false;
            }
            locks.push_back(std::move(h));
        }
        return true;
    }

    std::wstring Identity(HANDLE file, bool directory)
    {
        BY_HANDLE_FILE_INFORMATION i{};
        if (!GetFileInformationByHandle(file, &i) ||
            !!(i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory ||
            (i.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            (!directory && i.nNumberOfLinks != 1)) return {};
        wchar_t buf[64];
        swprintf_s(buf, L"%08lX:%08lX:%08lX", i.dwVolumeSerialNumber,
                   i.nFileIndexHigh, i.nFileIndexLow);
        return buf;
    }

    bool ValidIdentity(const std::wstring& id)
    {
        if (id.size() != 26) return false;
        for (size_t i=0;i<id.size();++i) {
            wchar_t c=id[i];
            if (i==8 || i==17) { if (c!=L':') return false; }
            else if (!((c>=L'0' && c<=L'9') || (c>=L'A' && c<=L'F'))) return false;
        }
        return true;
    }

    bool Append(HANDLE file, const std::string& bytes)
    {
        if (bytes.size() > MAXDWORD) return false;
        LARGE_INTEGER zero{}, start{};
        if (!SetFilePointerEx(file, zero, &start, FILE_CURRENT)) return false;
        DWORD n = 0;
        if (WriteFile(file, bytes.data(), DWORD(bytes.size()), &n, nullptr) &&
            n == bytes.size() && FlushFileBuffers(file)) return true;
        // Best effort: preserve the previous valid journal if an append failed.
        if (SetFilePointerEx(file,start,nullptr,FILE_BEGIN)) {
            SetEndOfFile(file);
            FlushFileBuffers(file);
        }
        return false;
    }

    std::string UTF8(const std::wstring& s)
    {
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(),
            int(s.size()), nullptr, 0, nullptr, nullptr);
        if (!n) return {};
        std::string out(n, 0);
        return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(),
            int(s.size()), out.data(), n, nullptr, nullptr) == n ? out : std::string();
    }

    std::wstring Wide(const std::string& s)
    {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
            int(s.size()), nullptr, 0);
        if (!n) return {};
        std::wstring out(n, 0);
        return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
            int(s.size()), out.data(), n) == n ? out : std::wstring();
    }

    std::wstring KnownRoot(bool machine)
    {
        PWSTR path = nullptr;
        if (FAILED(SHGetKnownFolderPath(machine ? FOLDERID_ProgramFiles : FOLDERID_LocalAppData,
                0, nullptr, &path))) return {};
        std::wstring result(path);
        CoTaskMemFree(path);
        return result;
    }

    std::wstring Quote(const std::wstring& s) { return L"\"" + s + L"\""; }
    std::wstring Join(const std::wstring& a, const wchar_t* b) { return a + L"\\" + b; }
    HKEY Hive(bool machine) { return machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER; }

    bool SetString(HKEY key, const wchar_t* name, const std::wstring& value)
    {
        return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
            DWORD((value.size()+1)*sizeof(wchar_t))) == ERROR_SUCCESS;
    }

    std::wstring GetString(HKEY key, const wchar_t* name)
    {
        DWORD type=0, bytes=0;
        if (RegQueryValueExW(key,name,nullptr,&type,nullptr,&bytes)!=ERROR_SUCCESS ||
            type!=REG_SZ || bytes<sizeof(wchar_t) || bytes>65536 || bytes%sizeof(wchar_t)) return {};
        std::wstring s(bytes/sizeof(wchar_t),0);
        if (RegQueryValueExW(key,name,nullptr,&type,reinterpret_cast<BYTE*>(s.data()),&bytes)!=ERROR_SUCCESS ||
            type!=REG_SZ || bytes<sizeof(wchar_t) || bytes%sizeof(wchar_t)) return {};
        s.resize(bytes/sizeof(wchar_t));
        if (s.back()!=0 || s.find(L'\0')!=s.size()-1) return {};
        s.pop_back(); return s;
    }

    bool GuidName(const std::wstring& id)
    {
        if (id.size()!=38 || id.front()!=L'{' || id.back()!=L'}') return false;
        for(size_t i=1;i<37;++i) {
            wchar_t c=id[i];
            if(i==9 || i==14 || i==19 || i==24) { if(c!=L'-') return false; }
            else if(!((c>=L'0'&&c<=L'9')||(c>=L'A'&&c<=L'F')||(c>=L'a'&&c<=L'f'))) return false;
        }
        return true;
    }

    // Machine-wide data is a privilege boundary. Verify the actual owner and
    // DACL rather than relying solely on the expected Program Files location.
    bool TrustedMachineObject(HANDLE handle, bool directory)
    {
        PSID owner=nullptr; PACL acl=nullptr; PSECURITY_DESCRIPTOR sd=nullptr;
        if (GetSecurityInfo(handle,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,
            &owner,nullptr,&acl,nullptr,&sd)!=ERROR_SUCCESS) return false;
        SECURITY_DESCRIPTOR_CONTROL control=0; DWORD revision=0;
        bool ok=owner && acl &&
            (IsWellKnownSid(owner,WinBuiltinAdministratorsSid) || IsWellKnownSid(owner,WinLocalSystemSid)) &&
            GetSecurityDescriptorControl(sd,&control,&revision) &&
            (!directory || (control&SE_DACL_PROTECTED));
        constexpr DWORD writeMask=FILE_WRITE_DATA|FILE_APPEND_DATA|FILE_WRITE_EA|FILE_WRITE_ATTRIBUTES|
            FILE_DELETE_CHILD|DELETE|WRITE_DAC|WRITE_OWNER|GENERIC_WRITE|GENERIC_ALL;
        for (DWORD i=0;ok && i<acl->AceCount;++i) {
            void* raw=nullptr;
            if (!GetAce(acl,i,&raw)) { ok=false; break; }
            const auto* ace=static_cast<const ACCESS_ALLOWED_ACE*>(raw);
            if (ace->Header.AceType!=ACCESS_ALLOWED_ACE_TYPE) { ok=false; break; }
            PSID sid=const_cast<DWORD*>(&ace->SidStart);
            if (IsWellKnownSid(sid,WinBuiltinAdministratorsSid) || IsWellKnownSid(sid,WinLocalSystemSid)) continue;
            if (!IsWellKnownSid(sid,WinBuiltinUsersSid) || (ace->Mask&writeMask)) ok=false;
        }
        LocalFree(sd);
        return ok;
    }

    bool InStore(const std::wstring& path, const std::wstring& store)
    {
        return Equal(path,store) || (path.size()>store.size() &&
            path[store.size()]==L'\\' && Equal(path.substr(0,store.size()),store));
    }
}

CInstallJournal::~CInstallJournal() { Finish(); }

bool CInstallJournal::IsElevated()
{
    HANDLE raw=nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    TOKEN_ELEVATION e{}; DWORD n=0;
    return GetTokenInformation(token.h,TokenElevation,&e,sizeof(e),&n) && e.TokenIsElevated;
}

std::wstring CInstallJournal::Absolute(const wchar_t* path)
{
    if (!path || !*path) return {};
    wchar_t buf[MAX_PATH];
    DWORD n=GetFullPathNameW(path,MAX_PATH,buf,nullptr);
    if (!n || n>=MAX_PATH) return {};
    std::wstring s(buf,n);
    std::replace(s.begin(),s.end(),L'/',L'\\');
    while(s.size()>3 && s.back()==L'\\') s.pop_back();
    return s;
}

std::wstring CInstallJournal::Parent(const std::wstring& p)
{
    auto pos=p.find_last_of(L'\\');
    return pos==std::wstring::npos ? std::wstring() : p.substr(0,pos==2?3:pos);
}

std::wstring CInstallJournal::VersionString(const wchar_t* exe,const wchar_t* field)
{
    DWORD dummy=0, size=GetFileVersionInfoSizeW(exe,&dummy);
    if (!size) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(exe,0,size,data.data())) return {};
    struct Translation { WORD lang, code; };
    Translation* tr=nullptr; UINT n=0;
    if (!VerQueryValueW(data.data(),L"\\VarFileInfo\\Translation",reinterpret_cast<void**>(&tr),&n)) return {};
    for (UINT j=0;j<n/sizeof(Translation);++j) {
        wchar_t query[128];
        swprintf_s(query,L"\\StringFileInfo\\%04x%04x\\%s",tr[j].lang,tr[j].code,field);
        wchar_t* value=nullptr; UINT len=0;
        if (VerQueryValueW(data.data(),query,reinterpret_cast<void**>(&value),&len) && len && *value)
            return std::wstring(value,len-1);
    }
    return {};
}

bool CInstallJournal::Begin(const void* exe,DWORD size,const wchar_t* name,
                           const wchar_t* publisher,const wchar_t* version,const wchar_t* location)
{
    if (Active() || !exe || !size) return false;
    m_entries.clear(); m_healthy=true;
    m_machine=IsElevated();
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return false;
    wchar_t id[40];
    if (!StringFromGUID2(guid,id,40)) return false;
    m_id=id; m_name=name && *name ? name : L"Installed package";
    auto root=KnownRoot(m_machine);
    if (root.empty()) return false;
    m_directory=Join(root,(std::wstring(prefix)+m_id).c_str());
    if (!SafePath(m_directory)) return false;
    std::vector<Handle> locks; DWORD error=0;
    if (!LockParents(m_directory,locks,error)) return false;

    // Elevated journals can only be created below Program Files, in a fresh
    // directory with an explicit protected ACL. Never use a user-supplied path.
    PSECURITY_DESCRIPTOR sd=nullptr;
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,FALSE};
    if (m_machine) {
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)",
            SDDL_REVISION_1,&sd,nullptr)) return false;
        sa.lpSecurityDescriptor=sd;
    }
    BOOL created=CreateDirectoryW(m_directory.c_str(),m_machine?&sa:nullptr);
    if (!created) { if (sd) LocalFree(sd); return false; }
    if (sd) LocalFree(sd);
    sd=nullptr;
    if (m_machine && !ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;BU)",
        SDDL_REVISION_1,&sd,nullptr)) {
        RemoveDirectoryW(m_directory.c_str()); return false;
    }
    sa.lpSecurityDescriptor=sd;
    const auto exePath=Join(m_directory,exeName);
    bool wrote=false;
    {
        Handle file(CreateFileW(exePath.c_str(),GENERIC_WRITE,0,m_machine?&sa:nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
        DWORD n=0;
        wrote=file && WriteFile(file.h,exe,size,&n,nullptr) && n==size && FlushFileBuffers(file.h);
    }
    if (wrote) {
        m_file=CreateFileW(Join(m_directory,journalName).c_str(),GENERIC_WRITE,0,m_machine?&sa:nullptr,
            CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        wrote=Active() && Append(m_file,header) && Register(publisher,version,location);
    }
    if (sd) LocalFree(sd);
    if (!wrote) {
        Finish();
        RegDeleteKeyExW(Hive(m_machine),(std::wstring(regBase)+m_id).c_str(),KEY_WOW64_64KEY,0);
        DeleteFileW(Join(m_directory,journalName).c_str());
        DeleteFileW(exePath.c_str());
        RemoveDirectoryW(m_directory.c_str());
        m_directory.clear();
        return false;
    }
    return true;
}

bool CInstallJournal::Register(const wchar_t* pub,const wchar_t* ver,const wchar_t* location)
{
    HKEY key=nullptr; DWORD disposition=0;
    if (RegCreateKeyExW(Hive(m_machine),(std::wstring(regBase)+m_id).c_str(),0,nullptr,0,
        KEY_SET_VALUE|KEY_WOW64_64KEY,nullptr,&key,&disposition)!=ERROR_SUCCESS) return false;
    DWORD one=1;
    bool ok=disposition==REG_CREATED_NEW_KEY &&
        SetString(key,L"DisplayName",m_name) &&
        SetString(key,L"Publisher",pub?pub:L"") &&
        SetString(key,L"DisplayVersion",ver?ver:L"") &&
        SetString(key,L"InstallLocation",location?location:L"") &&
        SetString(key,L"UninstallString",Quote(Join(m_directory,exeName))) &&
        RegSetValueExW(key,L"NoModify",0,REG_DWORD,reinterpret_cast<BYTE*>(&one),sizeof(one))==ERROR_SUCCESS &&
        RegSetValueExW(key,L"NoRepair",0,REG_DWORD,reinterpret_cast<BYTE*>(&one),sizeof(one))==ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

bool CInstallJournal::OpenForUninstall(const wchar_t* executable)
{
    auto exe=Absolute(executable);
    if (!SafePath(exe)) return false;
    m_directory=Parent(exe);
    auto leaf=m_directory.substr(m_directory.find_last_of(L'\\')+1);
    if (leaf.size()<=_countof(prefix)-1 || !Equal(leaf.substr(0,_countof(prefix)-1),prefix)) return false;
    m_id=leaf.substr(_countof(prefix)-1);
    if (!GuidName(m_id) || !Equal(exe,Join(m_directory,exeName))) return false;
    auto root=Parent(m_directory);
    if (Equal(root,KnownRoot(true))) m_machine=true;
    else if (Equal(root,KnownRoot(false))) m_machine=false;
    else return false;
    // An elevated process must NEVER accept a per-user journal.
    if (!m_machine && IsElevated()) return false;
    std::vector<Handle> locks; DWORD error=0;
    if (!LockParents(exe,locks,error)) return false;
    if (m_machine) {
        Handle store(CreateFileW(m_directory.c_str(),READ_CONTROL|FILE_READ_ATTRIBUTES,FILE_SHARE_READ,
            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if (!store || !TrustedMachineObject(store.h,true)) return false;
    }
    HKEY key=nullptr;
    if (RegOpenKeyExW(Hive(m_machine),(std::wstring(regBase)+m_id).c_str(),0,
        KEY_QUERY_VALUE|KEY_WOW64_64KEY,&key)!=ERROR_SUCCESS) return false;
    auto cmd=GetString(key,L"UninstallString");
    m_name=GetString(key,L"DisplayName");
    RegCloseKey(key);
    if (!Equal(cmd,Quote(exe)) || m_name.empty()) return false;
    // The non-elevated instance may request UAC only for a registered machine
    // installation. The elevated instance repeats all validation.
    if (m_machine && !IsElevated()) return true;
    return Load();
}

bool CInstallJournal::CreateDirectories(const wchar_t* path)
{
    if (!Active() || !m_healthy) return false;
    auto p=Absolute(path);
    if (p.size()==3 && p[1]==L':' && p[2]==L'\\') return true;
    if (!SafePath(p) || InStore(p,m_directory)) return m_healthy=false;
    auto parent=Parent(p);
    if (parent.size()>3 && !CreateDirectories(parent.c_str())) return false;
    std::vector<Handle> locks; DWORD error=0;
    if (!LockParents(p,locks,error)) return m_healthy=false;
    if (CreateDirectoryW(p.c_str(),nullptr)) return Record(L'D',p.c_str(),INVALID_HANDLE_VALUE);
    if (GetLastError()!=ERROR_ALREADY_EXISTS) return m_healthy=false;
    Handle h(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    return (h && GetFileInformationByHandle(h.h,&info) &&
        (info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) &&
        !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)) || (m_healthy=false);
}

bool CInstallJournal::PrepareFile(const wchar_t* path)
{
    auto p=Absolute(path);
    if (!SafePath(p) || InStore(p,m_directory)) return m_healthy=false;
    if (!CreateDirectories(Parent(p).c_str())) return false;
    DWORD attrs=GetFileAttributesW(p.c_str());
    if (attrs==INVALID_FILE_ATTRIBUTES) return Missing(GetLastError()) || (m_healthy=false);
    return !(attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) || (m_healthy=false);
}

bool CInstallJournal::Record(wchar_t command,const wchar_t* path,HANDLE file)
{
    if (!Active() || !m_healthy) return false;
    auto p=Absolute(path);
    if (!SafePath(p) || InStore(p,m_directory)) return m_healthy=false;
    std::vector<Handle> locks; DWORD error=0;
    if (!LockParents(p,locks,error)) return m_healthy=false;
    Handle opened;
    if (file==INVALID_HANDLE_VALUE) {
        opened.h=CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if (!opened) return m_healthy=false;
        file=opened.h;
    }
    auto id=Identity(file,command==L'D');
    if (id.empty()) return m_healthy=false;
    std::wstring line=std::wstring(1,command)+L",\""+p+L"\","+id+L"\n";
    auto bytes=UTF8(line);
    LARGE_INTEGER size{};
    if (bytes.empty() || !GetFileSizeEx(m_file,&size) ||
        size.QuadPart+bytes.size()>maxJournal || !Append(m_file,bytes)) return m_healthy=false;
    m_entries.push_back({command,p,id});
    return true;
}

bool CInstallJournal::RecordFile(const wchar_t* path,HANDLE file)
{ return Record(L'F',path,file); }
bool CInstallJournal::RecordShortcut(const wchar_t* path)
{ return Record(L'S',path,INVALID_HANDLE_VALUE); }

bool CInstallJournal::Finish()
{
    if (Active()) {
        if (!FlushFileBuffers(m_file)) m_healthy=false;
        CloseHandle(m_file); m_file=INVALID_HANDLE_VALUE;
    }
    return m_healthy;
}

bool CInstallJournal::Load()
{
    const auto path=Join(m_directory,journalName);
    std::vector<Handle> locks; DWORD error=0;
    if (!LockParents(path,locks,error)) return false;
    Handle file(CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    LARGE_INTEGER size{};
    if (!file || Identity(file.h,false).empty() ||
        (m_machine && !TrustedMachineObject(file.h,false)) || !GetFileSizeEx(file.h,&size) ||
        size.QuadPart<sizeof(header)-1 || size.QuadPart>maxJournal) return false;
    std::string data(size_t(size.QuadPart),0);
    DWORD n=0;
    if (!ReadFile(file.h,data.data(),DWORD(data.size()),&n,nullptr) || n!=data.size()) return false;
    return Parse(data);
}

bool CInstallJournal::Parse(const std::string& data)
{
    if (data.size()<sizeof(header)-1 || data.size()>maxJournal ||
        data.compare(0,sizeof(header)-1,header)!=0 || data.back()!='\n') return false;
    std::vector<Entry> entries;
    for(size_t start=sizeof(header)-1;start<data.size();) {
        size_t end=data.find('\n',start);
        if (end==std::string::npos || end-start>MAX_PATH*4+40) return false;
        auto line=Wide(data.substr(start,end-start));
        if (line.size()<6 || (line[0]!=L'F' && line[0]!=L'S' && line[0]!=L'D') ||
            line[1]!=L',' || line[2]!=L'"') return false;
        size_t quote=line.find(L'"',3);
        if (quote==std::wstring::npos || quote+2>=line.size() || line[quote+1]!=L',') return false;
        auto p=line.substr(3,quote-3), id=line.substr(quote+2);
        if (!SafePath(p) || InStore(p,m_directory) || !Equal(Absolute(p.c_str()),p) || !ValidIdentity(id)) return false;
        entries.push_back({line[0],std::move(p),std::move(id)});
        start=end+1;
    }
    m_entries.swap(entries);
    return true;
}

bool CInstallJournal::RemoveArtifacts(const Progress& progress,std::vector<std::wstring>& failures)
{
    if (m_directory.empty() || Active() || !m_healthy || m_machine!=IsElevated()) return false;
    // Files/shortcuts first, then directories deepest-first; never recurse.
    auto ordered=m_entries;
    std::stable_sort(ordered.begin(),ordered.end(),[](const Entry& a,const Entry& b){
        if ((a.command==L'D')!=(b.command==L'D')) return a.command!=L'D';
        return a.command==L'D' && a.path.size()>b.path.size();
    });
    size_t i=0;
    for(const auto& e:ordered) {
        if (progress) progress(++i,ordered.size(),e.path);
        DWORD error=0;
        std::vector<Handle> locks;
        if (!LockParents(e.path,locks,error)) {
            if (!Missing(error)) failures.push_back(e.path);
            continue;
        }
        Handle h(CreateFileW(e.path.c_str(),DELETE|FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if (!h) {
            if (!Missing(GetLastError())) failures.push_back(e.path);
            continue;
        }
        // A replacement at an old path is not ours. Leave it alone.
        auto identity=Identity(h.h,e.command==L'D');
        if (identity.empty() || identity!=e.identity) continue;
        FILE_DISPOSITION_INFO disposition{TRUE};
        if (!SetFileInformationByHandle(h.h,FileDispositionInfo,&disposition,sizeof(disposition))) {
            error=GetLastError();
            if (!(e.command==L'D' && error==ERROR_DIR_NOT_EMPTY)) failures.push_back(e.path);
        }
    }
    return failures.empty();
}

bool CInstallJournal::RemoveRegistrationAndJournal()
{
    auto path=Join(m_directory,journalName);
    // Retire the journal atomically before removing registration; restore its
    // original name if registry cleanup fails, so uninstall can be retried.
    auto retired=Join(m_directory,L"install.completed");
    if (!MoveFileExW(path.c_str(),retired.c_str(),MOVEFILE_WRITE_THROUGH)) return false;
    auto status=RegDeleteKeyExW(Hive(m_machine),(std::wstring(regBase)+m_id).c_str(),KEY_WOW64_64KEY,0);
    if (status!=ERROR_SUCCESS && status!=ERROR_FILE_NOT_FOUND) {
        MoveFileExW(retired.c_str(),path.c_str(),MOVEFILE_WRITE_THROUGH);
        return false;
    }
    if (DeleteFileW(retired.c_str())) return true;
    return m_machine && MoveFileExW(retired.c_str(),nullptr,MOVEFILE_DELAY_UNTIL_REBOOT);
}

bool CInstallJournal::RemoveSelf(bool running)
{
    if (m_directory.empty()) return false;
    auto exe=Join(m_directory,exeName);
    if (!running && DeleteFileW(exe.c_str())) return !!RemoveDirectoryW(m_directory.c_str());
    if (m_machine && IsElevated())
        return MoveFileExW(exe.c_str(),nullptr,MOVEFILE_DELAY_UNTIL_REBOOT) &&
               MoveFileExW(m_directory.c_str(),nullptr,MOVEFILE_DELAY_UNTIL_REBOOT);
    // Windows does not allow an ordinary user to schedule a reboot deletion.
    // The UI will arrange non-elevated cleanup after its own process exits.
    return false;
}
