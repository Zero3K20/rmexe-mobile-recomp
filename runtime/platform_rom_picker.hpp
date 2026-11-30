#pragma once

// ============================================================================
// runtime/platform_rom_picker.hpp
// Cross-platform native ROM picker bridge:
//   - Android: SAF ACTION_OPEN_DOCUMENT / ACTION_OPEN_DOCUMENT_TREE via JNI
//   - iOS:     UIDocumentPickerViewController via ios/ios_rom_picker.mm
//   - Windows: GetOpenFileNameW (multi-select)
//   - macOS:   osascript choose file (multi-select)
//   - Linux:   zenity / kdialog (fork+execvp, shell-free) + SDL_DROPFILE
// Note: Include ONLY from runtime/collection_main.cpp.
// ============================================================================

#include "rom_importer.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#if defined(__ANDROID__)
#include <jni.h>
#if __has_include(<SDL2/SDL.h>)
#include <SDL2/SDL.h>
#else
#include <SDL.h>
#endif
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#elif defined(__linux__)
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#elif defined(__APPLE__) && !defined(__IPHONEOS__)
#include <cstdio>
#endif

#if defined(__IPHONEOS__)
extern "C" bool rmexe_ios_open_rom_picker(const char* dest_root, int preferred_slot, int folders_only);
#endif

namespace rmexe::rom_import {

namespace picker_detail {

struct AsyncPickerState {
    std::mutex mu;
    bool busy = false;
    bool ready = false;
    bool cancelled = false;
    ImportResult result;
};

inline AsyncPickerState& state() {
    static AsyncPickerState s;
    return s;
}

inline void mark_busy(bool v) {
    std::lock_guard<std::mutex> lk(state().mu);
    state().busy = v;
}

inline void submit_result(ImportResult res, bool cancelled) {
    std::lock_guard<std::mutex> lk(state().mu);
    state().result = std::move(res);
    state().cancelled = cancelled;
    state().ready = true;
    state().busy = false;
}

#if defined(_WIN32)
inline std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

inline bool pick_files_windows(std::vector<std::string>& out_paths, bool& out_cancelled) {
    out_paths.clear();
    out_cancelled = false;
    std::vector<wchar_t> buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"ROM Files (*.zip;*.jar;*.sp)\0*.zip;*.jar;*.sp\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrTitle = L"Select PoN / LoN ROM (.zip, .jar, .sp)";
    ofn.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetOpenFileNameW(&ofn)) {
        out_cancelled = (CommDlgExtendedError() == 0);
        return true;
    }

    const wchar_t* p = buf.data();
    std::wstring first = p;
    p += first.size() + 1;
    if (*p == L'\0') {
        out_paths.push_back(wide_to_utf8(first));
    } else {
        while (*p != L'\0') {
            std::wstring fname = p;
            p += fname.size() + 1;
            std::wstring full = first;
            if (!full.empty() && full.back() != L'\\' && full.back() != L'/') full.push_back(L'\\');
            full += fname;
            out_paths.push_back(wide_to_utf8(full));
        }
    }
    return true;
}
#elif defined(__linux__) && !defined(__ANDROID__)
inline int run_tool_capture_stdout(const char* prog, const std::vector<const char*>& args, std::string& out) {
    out.clear();
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        // Redirect stderr to /dev/null to keep terminal clean
        FILE* devnull = std::fopen("/dev/null", "w");
        if (devnull) {
            dup2(fileno(devnull), STDERR_FILENO);
            std::fclose(devnull);
        }
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const char* a : args) argv.push_back(const_cast<char*>(a));
        argv.push_back(nullptr);
        execvp(prog, argv.data());
        _exit(127);
    }
    close(pipefd[1]);
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
        out.append(buf, static_cast<size_t>(n));
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

inline void split_lines(const std::string& raw, std::vector<std::string>& out) {
    size_t start = 0;
    while (start < raw.size()) {
        size_t nl = raw.find('\n', start);
        std::string line = (nl == std::string::npos) ? raw.substr(start) : raw.substr(start, nl - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (!line.empty()) out.push_back(std::move(line));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
}

inline bool pick_files_linux(std::vector<std::string>& out_paths, bool& out_cancelled) {
    out_paths.clear();
    out_cancelled = false;
    std::string captured;
    int rc = run_tool_capture_stdout(
        "zenity",
        {
            "zenity",
            "--file-selection",
            "--multiple",
            "--separator=\n",
            "--title=Select PoN / LoN ROM (.zip, .jar, .sp)",
            "--file-filter=ROM Files (*.zip *.jar *.sp) | *.zip *.jar *.sp *.ZIP *.JAR *.SP",
            "--file-filter=All Files | *",
        },
        captured);
    if (rc != 127 && rc >= 0) {
        if (rc == 0) {
            split_lines(captured, out_paths);
        } else {
            out_cancelled = true;
        }
        return true;
    }

    rc = run_tool_capture_stdout(
        "kdialog",
        {
            "kdialog",
            "--getopenfilename",
            "--multiple",
            "--separate-output",
            ".",
            "*.zip *.jar *.sp|ROM Files",
        },
        captured);
    if (rc != 127 && rc >= 0) {
        if (rc == 0) {
            split_lines(captured, out_paths);
        } else {
            out_cancelled = true;
        }
        return true;
    }
    return false;
}
#elif defined(__APPLE__) && !defined(__IPHONEOS__)
inline bool pick_files_macos(std::vector<std::string>& out_paths, bool& out_cancelled) {
    out_paths.clear();
    out_cancelled = false;
    static const char* kCmd =
        "osascript "
        "-e 'try' "
        "-e 'set fs to choose file with prompt \"Select PoN / LoN ROM (.zip, .jar, .sp)\" with multiple selections allowed' "
        "-e 'set out to \"\"' "
        "-e 'repeat with f in fs' "
        "-e 'set out to out & POSIX path of f & linefeed' "
        "-e 'end repeat' "
        "-e 'return out' "
        "-e 'on error number -128' "
        "-e 'return \"\"' "
        "-e 'end try'";
    FILE* fp = popen(kCmd, "r");
    if (!fp) return false;
    std::string captured;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), fp)) {
        captured += buf;
    }
    int rc = pclose(fp);
    if (rc != 0) return false;
    size_t start = 0;
    while (start < captured.size()) {
        size_t nl = captured.find('\n', start);
        std::string line = (nl == std::string::npos) ? captured.substr(start) : captured.substr(start, nl - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (!line.empty()) out_paths.push_back(std::move(line));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    if (out_paths.empty()) out_cancelled = true;
    return true;
}
#endif

} // namespace picker_detail

inline bool is_platform_picker_busy() {
    std::lock_guard<std::mutex> lk(picker_detail::state().mu);
    return picker_detail::state().busy;
}

inline bool poll_platform_picker_result(ImportResult& out_result, bool& out_cancelled) {
    std::lock_guard<std::mutex> lk(picker_detail::state().mu);
    if (!picker_detail::state().ready) return false;
    out_result = std::move(picker_detail::state().result);
    out_cancelled = picker_detail::state().cancelled;
    picker_detail::state().ready = false;
    picker_detail::state().cancelled = false;
    picker_detail::state().result = ImportResult{};
    return true;
}

inline bool platform_supports_folder_picker() {
#if defined(__ANDROID__) || defined(__IPHONEOS__)
    return true;
#else
    return false;
#endif
}

inline bool launch_platform_picker(const std::string& dest_root, RomSlot preferred_slot, bool folders_only = false) {
    if (is_platform_picker_busy()) return true;

#if defined(__ANDROID__)
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return false;

    jclass clazz = env->GetObjectClass(activity);
    if (!clazz) {
        env->DeleteLocalRef(activity);
        return false;
    }
    const char* method_name = folders_only ? "openRomFolderPicker" : "openRomPicker";
    jmethodID mid = env->GetMethodID(clazz, method_name, "(Ljava/lang/String;I)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(clazz);
        env->DeleteLocalRef(activity);
        return false;
    }
    jstring jdest = env->NewStringUTF(dest_root.c_str());
    picker_detail::mark_busy(true);
    env->CallVoidMethod(activity, mid, jdest, static_cast<jint>(preferred_slot));
    bool ok = true;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        picker_detail::mark_busy(false);
        ok = false;
    }
    if (jdest) env->DeleteLocalRef(jdest);
    env->DeleteLocalRef(clazz);
    env->DeleteLocalRef(activity);
    return ok;

#elif defined(__IPHONEOS__)
    picker_detail::mark_busy(true);
    if (!rmexe_ios_open_rom_picker(dest_root.c_str(), static_cast<int>(preferred_slot), folders_only ? 1 : 0)) {
        picker_detail::mark_busy(false);
        return false;
    }
    return true;

#else
    (void)folders_only;
    std::vector<std::string> picked;
    bool cancelled = false;
    bool supported = false;
#if defined(_WIN32)
    supported = picker_detail::pick_files_windows(picked, cancelled);
#elif defined(__APPLE__)
    supported = picker_detail::pick_files_macos(picked, cancelled);
#elif defined(__linux__)
    supported = picker_detail::pick_files_linux(picked, cancelled);
#endif
    if (!supported) return false;
    if (cancelled || picked.empty()) {
        picker_detail::submit_result(ImportResult{}, true);
        return true;
    }
    ImportResult res = import_rom_paths(picked, dest_root, preferred_slot);
    picker_detail::submit_result(std::move(res), false);
    return true;
#endif
}

} // namespace rmexe::rom_import

// Shared C callbacks invoked by iOS UIDocumentPicker and Android JNI
extern "C" void rmexe_native_submit_rom_import_paths(const char* const* paths,
                                                     int count,
                                                     const char* dest_root,
                                                     int preferred_slot) {
    std::vector<std::string> vec;
    if (paths && count > 0) {
        vec.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            if (paths[i] && paths[i][0] != '\0') vec.emplace_back(paths[i]);
        }
    }
    std::string dst = dest_root ? dest_root : "";
    auto res = rmexe::rom_import::import_rom_paths(vec, dst, static_cast<rmexe::rom_import::RomSlot>(preferred_slot));
    rmexe::rom_import::picker_detail::submit_result(std::move(res), false);
}

extern "C" void rmexe_native_submit_rom_import_cancelled() {
    rmexe::rom_import::picker_detail::submit_result(rmexe::rom_import::ImportResult{}, true);
}

#if defined(__ANDROID__)
extern "C" JNIEXPORT void JNICALL
Java_com_rmexe_recomp_RmexeActivity_nativeOnRomImportStageReady(
    JNIEnv* env, jobject /*thiz*/, jstring jstage_dir, jstring jdest_root, jint preferred_slot) {
    const char* stage_c = jstage_dir ? env->GetStringUTFChars(jstage_dir, nullptr) : nullptr;
    const char* dest_c = jdest_root ? env->GetStringUTFChars(jdest_root, nullptr) : nullptr;
    std::string stage = stage_c ? stage_c : "";
    std::string dest = dest_c ? dest_c : "";
    if (stage_c) env->ReleaseStringUTFChars(jstage_dir, stage_c);
    if (dest_c) env->ReleaseStringUTFChars(jdest_root, dest_c);

    const char* arr[1] = {stage.c_str()};
    rmexe_native_submit_rom_import_paths(arr, stage.empty() ? 0 : 1, dest.c_str(), static_cast<int>(preferred_slot));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rmexe_recomp_RmexeActivity_nativeOnRomImportCancelled(JNIEnv* /*env*/, jobject /*thiz*/) {
    rmexe_native_submit_rom_import_cancelled();
}
#endif
