/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Starts the AI helper program and watches it. Also small things about files and folders.

#ifndef APFX_TRACKHELPER_H
#define APFX_TRACKHELPER_H

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <csignal>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

#include "APFXTrackMesh.h"

namespace APFXTrack {

inline std::string
variable(const char* n)
{
#ifdef _WIN32
    const wchar_t* w = _wgetenv(wide(n).c_str());
    if (!w) {
        return std::string();
    }
    const int c = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    std::string s(c > 0 ? c - 1 : 0, '\0');
    if (c > 1) { WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], c, NULL, NULL); }

    return s;
#else
    const char* v = std::getenv(n);

    return v ? v : "";
#endif
}

inline bool
exists(const std::string& p)
{
    FILE* f = openFile(p, "rb");
    if (f) { fclose(f); }

    return f != NULL;
}

inline bool
makeFolder(const std::string& p)
{
    // all levels
    for (size_t i = 1; i <= p.size(); ++i) {
        if ( (i == p.size()) || (p[i] == '/') || (p[i] == '\\') ) {
            const std::string s = p.substr(0, i);
#ifdef _WIN32
            _wmkdir( wide(s).c_str() );
#else
            mkdir(s.c_str(), 0777);
#endif
        }
    }
    const std::string t = p + "/.apfx_test";
    FILE* f = openFile(t, "wb");
    if (!f) {
        return false;
    }
    fclose(f);
#ifdef _WIN32
    _wremove( wide(t).c_str() );
#else
    std::remove( t.c_str() );
#endif

    return true;
}

inline void
removeFile(const std::string& p)
{
#ifdef _WIN32
    _wremove( wide(p).c_str() );
#else
    std::remove( p.c_str() );
#endif
}

inline bool
moveFile(const std::string& a, const std::string& b)
{
#ifdef _WIN32
    return MoveFileExW(wide(a).c_str(), wide(b).c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    if (std::rename( a.c_str(), b.c_str() ) == 0) {
        return true;
    }
    // another disk
    FILE *f = openFile(a, "rb"), *g = openFile(b, "wb");
    std::vector<char> d(1 << 20);
    bool ok = f && g;
    for (size_t n = 0; ok && ( n = fread(d.data(), 1, d.size(), f) ) > 0; ) { ok = fwrite(d.data(), 1, n, g) == n; }
    if (f) { fclose(f); }
    if (g) { ok = (fclose(g) == 0) && ok; }
    if (ok) { removeFile(a); }

    return ok;
#endif
}

inline std::string
readText(const std::string& p)
{
    std::string s;
    FILE* f = openFile(p, "rb");
    if (f) {
        char b[1024];
        for (size_t n; ( n = fread(b, 1, sizeof(b), f) ) > 0; ) { s.append(b, n); }
        fclose(f);
    }

    return s;
}

inline long
sizeOf(const std::string& p)
{
    FILE* f = openFile(p, "rb");
    if (!f) {
        return 0;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fclose(f);

    return n;
}

inline std::string
tempFolder()
{
#ifdef _WIN32
    std::string t = variable("TEMP");
    if ( t.empty() ) { t = variable("USERPROFILE"); }

    return t + "/SOLVFX";
#else
    const std::string t = variable("TMPDIR");

    return (t.empty() ? std::string("/tmp") : t) + "/solvfx-" + std::to_string( (long)getuid() );
#endif
}

// where the AI pack goes when it is not next to the program
inline std::string
packHome()
{
#ifdef _WIN32
    return variable("LOCALAPPDATA") + "/SOLVFX/alltracker";
#else
    return variable("HOME") + "/.local/share/SOLVFX/alltracker";
#endif
}

inline bool
isPack(const std::string& p)
{
#ifdef _WIN32
    const char* lib = "/onnxruntime.dll";
#else
    const char* lib = "/libonnxruntime.so";
#endif

    return !p.empty() && exists(p + lib) && exists(p + "/alltracker_encoder.onnx") && exists(p + "/alltracker_window.onnx");
}

inline std::string
stamp()
{
    const std::time_t t = std::time(NULL);
    char b[64];
    std::strftime( b, sizeof(b), "%Y%m%d_%H%M%S", std::localtime(&t) );

    return b;
}

// a program that runs beside us
class Helper
{
public:
    Helper() {}
    ~Helper() { stop(); }

    bool start(const std::string& program, const std::string& folder)
    {
#ifdef _WIN32
        std::wstring line = L"\"" + wide(program) + L"\" \"" + wide(folder) + L"\"";
        STARTUPINFOW si;
        ZeroMemory( &si, sizeof(si) );
        si.cb = sizeof(si);
        ZeroMemory( &_p, sizeof(_p) );
        std::vector<wchar_t> l( line.begin(), line.end() );
        l.push_back(0);
        _on = CreateProcessW(wide(program).c_str(), l.data(), NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, wide(folder).c_str(), &si, &_p) != 0;
#else
        char* v[3] = { const_cast<char*>( program.c_str() ), const_cast<char*>( folder.c_str() ), NULL };
        _on = posix_spawn(&_p, program.c_str(), NULL, NULL, v, environ) == 0;
#endif

        return _on;
    }

    bool running()
    {
        if (!_on) {
            return false;
        }
#ifdef _WIN32
        if (WaitForSingleObject(_p.hProcess, 0) == WAIT_TIMEOUT) {
            return true;
        }
        CloseHandle(_p.hProcess); CloseHandle(_p.hThread);
#else
        int s;
        if (waitpid(_p, &s, WNOHANG) == 0) {
            return true;
        }
#endif
        _on = false;

        return false;
    }

    void stop()
    {
        if ( !running() ) {
            return;
        }
#ifdef _WIN32
        TerminateProcess(_p.hProcess, 1);
        WaitForSingleObject(_p.hProcess, 5000);
        CloseHandle(_p.hProcess); CloseHandle(_p.hThread);
#else
        kill(_p, SIGKILL);
        int s;
        waitpid(_p, &s, 0);
#endif
        _on = false;
    }

private:
    Helper(const Helper&);
    Helper& operator=(const Helper&);
#ifdef _WIN32
    PROCESS_INFORMATION _p;
#else
    pid_t _p = 0;
#endif
    bool _on = false;
};
} // namespace APFXTrack

#endif // APFX_TRACKHELPER_H
