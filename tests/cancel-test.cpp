//! 取消路径的测试驱动：新进程组里启动 gsim-cpp，然后发 Ctrl+Break 或真实输入。
//!
//! 仅测试用；产品本身不会调用 SendInput。
//! 用法：cancel-test.exe <gsim-cpp.exe> <脚本> <break|input> [延迟ms]

#include <windows.h>

#include <cstdio>
#include <string>

namespace {

std::wstring quote(const std::wstring& text) {
    return L"\"" + text + L"\"";
}

std::string readFile(const wchar_t* path) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string text;
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        text.append(buffer, read);
    }
    CloseHandle(file);
    return text;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) {
        std::printf("usage: cancel-test.exe <exe> <script> <break|input> [delayMs]\n");
        return 2;
    }
    const std::wstring exe = argv[1];
    const std::wstring script = argv[2];
    const std::wstring mode = argv[3];
    const int delayMs = argc > 4 ? _wtoi(argv[4]) : 1500;

    const std::wstring command =
        quote(exe) + L" run " + quote(script) + L" --no-render --speed 0.2";

    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE output = CreateFileW(L"cancel-out.txt", GENERIC_WRITE, FILE_SHARE_READ, &attributes,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        std::printf("cannot create output file\n");
        return 2;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = output;
    startup.hStdError = output;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION process{};
    std::wstring mutableCommand = command;
    const BOOL created = CreateProcessW(exe.c_str(), mutableCommand.data(), nullptr, nullptr, TRUE,
                                        CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup,
                                        &process);
    if (!created) {
        std::printf("CreateProcess failed: %lu\n", GetLastError());
        CloseHandle(output);
        return 2;
    }

    Sleep(static_cast<DWORD>(delayMs));

    if (mode == L"break") {
        SetConsoleCtrlHandler(nullptr, TRUE);
        if (!GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, process.dwProcessId)) {
            std::printf("GenerateConsoleCtrlEvent failed: %lu\n", GetLastError());
        }
        SetConsoleCtrlHandler(nullptr, FALSE);
    } else if (mode == L"input") {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dx = 2;
        input.mi.dy = 2;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &input, sizeof(input));
        Sleep(60);
        input.mi.dx = -2;
        input.mi.dy = -2;
        SendInput(1, &input, sizeof(input));
    } else {
        std::printf("unknown mode\n");
    }

    const DWORD wait = WaitForSingleObject(process.hProcess, 10000);
    DWORD exitCode = 0;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(output);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    std::printf("wait=%lu exit=%lu\n", wait, exitCode);
    const std::string text = readFile(L"cancel-out.txt");
    if (!text.empty()) {
        std::printf("--- child output ---\n%s\n", text.c_str());
    }
    return static_cast<int>(exitCode);
}
