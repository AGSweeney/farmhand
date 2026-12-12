// fakessh.exe - a stand-in for ssh + the Windows OpenSSH server, for the self-test (test/selftest-win.ps1).
//   fakessh [ssh options] TARGET COMMAND...
// Like sshd on Windows it runs the command with the default shell (FAKESSH_SHELL: cmd (default):
// cmd.exe /c "COMMAND", or powershell: powershell.exe -c COMMAND), passes stdin/stdout/stderr
// through, and runs the session in a job object that is closed when the command ends, which kills
// every process still in it (FAKESSH_JOB: kill (default) = kill on close, breakaway not allowed;
// breakaway = kill on close, breakaway allowed; none = no job).
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>

#include <string>

int main()
{
    int n = 0;
    LPWSTR *a = CommandLineToArgvW(GetCommandLineW(), &n);
    int i = 1;
    while (i < n && a[i][0] == L'-') {
        std::wstring o = a[i];
        // options with a value (as ssh has them)
        if (o == L"-o" || o == L"-p" || o == L"-i" || o == L"-l" || o == L"-F" || o == L"-J") i += 2;
        else ++i;
    }
    if (i >= n) return 255;   // no target
    ++i;
    std::wstring cmd;
    for (; i < n; ++i) cmd += (cmd.empty() ? L"" : L" ") + std::wstring(a[i]);
    wchar_t buf[64];
    std::wstring shell = GetEnvironmentVariableW(L"FAKESSH_SHELL", buf, 64) ? buf : L"cmd";
    std::wstring jobMode = GetEnvironmentVariableW(L"FAKESSH_JOB", buf, 64) ? buf : L"kill";
    std::wstring cl = shell == L"powershell" ? L"powershell.exe -NoProfile -c " + cmd : L"cmd.exe /c \"" + cmd + L"\"";

    HANDLE job = nullptr;
    if (jobMode != L"none") {
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (jobMode == L"breakaway") li.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    HANDLE std3[3] = {GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)};
    for (HANDLE h : std3)
        if (h && h != INVALID_HANDLE_VALUE) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = std3[0];
    si.hStdOutput = std3[1];
    si.hStdError = std3[2];
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cl[0], nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) return 255;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 255;
    GetExitCodeProcess(pi.hProcess, &code);
    if (job) CloseHandle(job);   // the session ends: everything left in the job is killed
    return int(code);
}
