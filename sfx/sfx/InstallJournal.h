// Shared by sfx and sfxUninstall. No MFC or scripting dependencies.
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <functional>

class CInstallJournal
{
public:
    CInstallJournal() = default;
    ~CInstallJournal();
    CInstallJournal(const CInstallJournal&) = delete;
    CInstallJournal& operator=(const CInstallJournal&) = delete;

    // Store the executable and journal in a new, private installation directory.
    bool Begin(const void* executable, DWORD size, const wchar_t* name,
               const wchar_t* publisher, const wchar_t* version, const wchar_t* location);
    bool OpenForUninstall(const wchar_t* executable);
    bool Active() const { return m_file != INVALID_HANDLE_VALUE; }
    bool Healthy() const { return m_healthy; }
    bool MachineWide() const { return m_machine; }
    const std::wstring& Name() const { return m_name; }
    const std::wstring& Directory() const { return m_directory; }

    bool CreateDirectories(const wchar_t* path);
    bool PrepareFile(const wchar_t* path);
    // Only call for newly-created files, not overwrites. The handle, if supplied,
    // must identify the object actually created by the installation operation.
    bool RecordFile(const wchar_t* path, HANDLE file = INVALID_HANDLE_VALUE);
    bool RecordShortcut(const wchar_t* path);
    bool Finish();

    using Progress = std::function<void(size_t, size_t, const std::wstring&)>;
    bool RemoveArtifacts(const Progress& progress, std::vector<std::wstring>& failures);
    bool RemoveRegistrationAndJournal();
    bool RemoveSelf(bool running);

    static bool IsElevated();
    static std::wstring Absolute(const wchar_t* path);
    static std::wstring Parent(const std::wstring& path);
    static std::wstring VersionString(const wchar_t* exe, const wchar_t* field);

private:
    struct Entry { wchar_t command; std::wstring path; std::wstring identity; };
    std::vector<Entry> m_entries;
    std::wstring m_directory, m_id, m_name;
    HANDLE m_file = INVALID_HANDLE_VALUE;
    bool m_machine = false, m_healthy = true;
    bool Record(wchar_t command, const wchar_t* path, HANDLE file);
    bool Register(const wchar_t* publisher, const wchar_t* version, const wchar_t* location);
    bool Load();
    bool Parse(const std::string& data);
};
