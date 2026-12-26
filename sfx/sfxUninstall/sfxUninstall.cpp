// Generic sfxPackager uninstaller. Win32 only; no MFC, scripts or package-specific resources.
#include "../sfx/InstallJournal.h"
#include <commctrl.h>
#include <shellapi.h>
#include <string>
#include <vector>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")

namespace
{
    constexpr wchar_t title[] = L"Uninstall";
    LRESULT CALLBACK ProgressProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_CLOSE) return 0; // Do not interrupt a removal halfway through.
        return DefWindowProcW(hwnd,msg,wp,lp);
    }

    struct ProgressWindow {
        HWND window=nullptr, label=nullptr, bar=nullptr;
        ProgressWindow(HINSTANCE instance,const std::wstring& name)
        {
            INITCOMMONCONTROLSEX ic{sizeof(ic),ICC_PROGRESS_CLASS};
            InitCommonControlsEx(&ic);
            WNDCLASSW wc{};
            wc.lpfnWndProc=ProgressProc;
            wc.hInstance=instance;
            wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
            wc.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_BTNFACE+1);
            wc.lpszClassName=L"SfxUninstallProgress";
            RegisterClassW(&wc);
            window=CreateWindowExW(WS_EX_DLGMODALFRAME,wc.lpszClassName,
                (L"Uninstalling "+name).c_str(),WS_CAPTION|WS_SYSMENU,
                CW_USEDEFAULT,CW_USEDEFAULT,520,128,nullptr,nullptr,instance,nullptr);
            if (!window) return;
            RECT r{}; GetWindowRect(window,&r);
            SetWindowPos(window,nullptr,(GetSystemMetrics(SM_CXSCREEN)-(r.right-r.left))/2,
                (GetSystemMetrics(SM_CYSCREEN)-(r.bottom-r.top))/2,0,0,SWP_NOSIZE|SWP_NOZORDER);
            label=CreateWindowExW(0,L"STATIC",L"Removing installed files…",WS_CHILD|WS_VISIBLE|SS_PATHELLIPSIS,
                16,14,474,22,window,nullptr,instance,nullptr);
            bar=CreateWindowExW(0,PROGRESS_CLASSW,L"",WS_CHILD|WS_VISIBLE,
                16,42,474,18,window,nullptr,instance,nullptr);
            SendMessageW(label,WM_SETFONT,reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),TRUE);
            SendMessageW(bar,PBM_SETRANGE32,0,1000);
            EnableMenuItem(GetSystemMenu(window,FALSE),SC_CLOSE,MF_BYCOMMAND|MF_GRAYED);
            ShowWindow(window,SW_SHOW); UpdateWindow(window);
        }
        ~ProgressWindow() { if(window) DestroyWindow(window); }
        void Update(size_t i,size_t total,const std::wstring& path)
        {
            if(!window) return;
            SetWindowTextW(label,path.c_str());
            SendMessageW(bar,PBM_SETPOS,total?i*1000/total:1000,0);
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                if(msg.message!=WM_QUIT) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            }
        }
    };

    // Only for non-elevated installs: a fixed, non-interactive cleanup command
    // waits for this executable to exit. Paths are passed via environment variables
    // and expanded late, never interpreted as commands from the journal.
    bool ScheduleUserCleanup(const std::wstring& exe,const std::wstring& directory)
    {
        if(CInstallJournal::IsElevated()) return false;
        wchar_t system[MAX_PATH];
        UINT n=GetSystemDirectoryW(system,MAX_PATH);
        if(!n || n>=MAX_PATH) return false;
        std::wstring cmd=std::wstring(system)+L"\\cmd.exe";
        std::wstring ping=std::wstring(system)+L"\\ping.exe";
        if(!SetEnvironmentVariableW(L"SFX_CLEAN_EXE",exe.c_str()) ||
           !SetEnvironmentVariableW(L"SFX_CLEAN_DIR",directory.c_str()) ||
           !SetEnvironmentVariableW(L"SFX_CLEAN_PING",ping.c_str())) return false;
        std::wstring args=L"\""+cmd+L"\" /D /Q /V:ON /C \"for /L %i in (1,1,20) do @(del /Q \"!SFX_CLEAN_EXE!\" 2>nul & if not exist \"!SFX_CLEAN_EXE!\" (rd \"!SFX_CLEAN_DIR!\" 2>nul & exit /B 0) & \"!SFX_CLEAN_PING!\" -n 2 127.0.0.1 >nul)\"";
        STARTUPINFOW si{}; si.cb=sizeof(si);
        PROCESS_INFORMATION pi{};
        BOOL ok=CreateProcessW(cmd.c_str(),args.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
            nullptr,system,&si,&pi);
        if(ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        return !!ok;
    }
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int)
{
    wchar_t exe[MAX_PATH];
    DWORD n=GetModuleFileNameW(nullptr,exe,MAX_PATH);
    CInstallJournal journal;
    if(!n || n>=MAX_PATH || !journal.OpenForUninstall(exe)) {
        MessageBoxW(nullptr,L"The registered installation or its journal could not be validated. No files were removed.",
            title,MB_OK|MB_ICONERROR);
        return 1;
    }
    if(journal.MachineWide() && !CInstallJournal::IsElevated()) {
        auto result=ShellExecuteW(nullptr,L"runas",exe,nullptr,nullptr,SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(result)>32?0:1;
    }
    auto question=L"Uninstall "+journal.Name()+L"?\n\nOnly recorded installation files and shortcuts will be removed. User-created files will be left alone.";
    if(MessageBoxW(nullptr,question.c_str(),title,MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES) return 0;

    std::vector<std::wstring> failures;
    bool ok=false;
    {
        ProgressWindow progress(instance,journal.Name());
        ok=journal.RemoveArtifacts([&](size_t i,size_t total,const std::wstring& path){
            progress.Update(i,total,path);
        },failures);
    }
    if(!ok) {
        std::wstring msg=L"Some installation files could not be removed. Close any running applications and try again. The journal has been preserved.";
        size_t count=0;
        for(const auto& path:failures) { if(count++==8) { msg+=L"\n…"; break; } msg+=L"\n"+path; }
        MessageBoxW(nullptr,msg.c_str(),title,MB_OK|MB_ICONWARNING);
        return 2;
    }
    if(!journal.RemoveRegistrationAndJournal()) {
        MessageBoxW(nullptr,L"The installed files were processed, but the uninstall registration or journal could not be removed.",
            title,MB_OK|MB_ICONWARNING);
        return 3;
    }
    bool cleanup=!journal.MachineWide() || journal.RemoveSelf(true);
    std::wstring done=journal.Name()+L" has been uninstalled. Remaining user files were left in place.";
    if(journal.MachineWide() && cleanup) done+=L"\n\nThe uninstaller will remove itself when Windows next restarts.";
    if(!cleanup) done+=L"\n\nThe uninstaller could not schedule its own removal. You may delete its folder manually after closing this window:\n"+journal.Directory();
    MessageBoxW(nullptr,done.c_str(),title,MB_OK|MB_ICONINFORMATION);
    if(!journal.MachineWide() && !ScheduleUserCleanup(exe,journal.Directory())) {
        MessageBoxW(nullptr,(L"Please remove the uninstaller folder manually after closing this window:\n"+journal.Directory()).c_str(),title,MB_OK|MB_ICONWARNING);
        return 4;
    }
    return cleanup?0:4;
}
