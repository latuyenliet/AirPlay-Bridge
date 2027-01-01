// SPDX-License-Identifier: Apache-2.0
//
// audiodevices.h -- 列出音频设备（诊断用）。
//
// 原来是个独立的小工具 listaudio.exe，为了让发布只有一个 exe，
// 把功能并进主程序：airplay_bridge --audio-devices
//
// 排查"串流没声音"时先跑这个 —— 确认系统默认设备是不是你以为的那个。
//
// 输出同时写 stdout 和 %LOCALAPPDATA%\AirPlayBridge\audio-devices.log：
// 这是 WIN32 子系统程序，双击或从某些终端调用时 stdout 可能没地方去，
// 落一份文件保证用户永远能看到结果。

#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

namespace fxchain {

// 日志文件的完整路径
inline std::string audioDevLogPath() {
    char buf[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", buf, MAX_PATH);
    // ★ 绝不能回落 "."（托盘程序工作目录可能是任何地方，如 system32）
    //   —— config_store.cpp 同一问题已修过，这里同步（P3-23）。
    std::string dir;
    if (n > 0 && n < MAX_PATH) {
        dir.assign(buf, n);
    } else {
        char t[MAX_PATH] = {};
        if (GetTempPathA(MAX_PATH, t) > 0) dir = t;
        else dir = ".";
    }
    dir += "\\AirPlayBridge\\";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir + "audio-devices.log";
}

// 输出到 stdout + 日志文件
inline void audioOut(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::fflush(stdout);

    // ★ 不要用「函数内静态 FILE*」缓存句柄。
    //
    // 静态变量只初始化一次：首次调用若恰好碰上磁盘满、路径无权限、杀软锁文件，
    // 句柄永久为 nullptr，此后所有诊断输出静默消失 —— 而这正是用户排查
    // 「串流没声音」时要看的东西。
    //
    // 改为每次打开/追加/关闭。诊断输出不是热路径，这点开销无所谓。
    // 同时加锁：对比 logLine 是加了的，这里原来没有，多线程会交错写。
    //
    // 用 "a" 而不是 "w"：每次启动截断会把上一次的诊断抹掉，
    // 而用户往往是「出了问题才打开日志看」—— 那时上一次的可能正是线索。
    // 但纯追加会让文件无限增长，所以启动时轮转一次（只留一份 .old），
    // 与主日志的清理策略保持一致。
    {
        static std::mutex am;
        std::lock_guard<std::mutex> lk(am);
        static bool rotated = false;
        if (!rotated) {
            rotated = true;
            const std::string path = audioDevLogPath();
            const std::string old = path + ".old";
            const DWORD attr = GetFileAttributesA(path.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES
                && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fad)) {
                    const ULONGLONG size =
                        (ULONGLONG(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                    if (size > 256 * 1024) {         // 超过 256KB 才轮转
                        DeleteFileA(old.c_str());
                        MoveFileA(path.c_str(), old.c_str());
                    }
                }
            }
        }
        FILE* lf = std::fopen(audioDevLogPath().c_str(), "a");
        if (lf) {
            va_list ap2;
            va_start(ap2, fmt);
            std::vfprintf(lf, fmt, ap2);
            va_end(ap2);
            std::fclose(lf);
        }
    }
}

inline std::string audioDevName(IMMDevice* d) {
    ComPtr<IPropertyStore> ps;
    if (FAILED(d->OpenPropertyStore(STGM_READ, &ps))) return "(unnamed device)";
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::string out = "(unnamed device)";
    if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) {
        char b[512] = {};
        WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, b, 511, nullptr, nullptr);
        out = b;
    }
    PropVariantClear(&pv);
    return out;
}

// captureId：当前生效的采集端点 id（UTF-8，空 = 跟随系统默认输出设备）。
// virtualSink：是否检测到虚拟输出端点。-1 = 未检测，0 = 没有，1 = 有。
//   有它才能判断「接管模式」（把系统声音切到虚拟声卡、本机不出声）能不能用；
//   没有时程序是「监听复制」，电脑和音箱会同时出声 —— 这是最常见的一个疑问。
//
// 为什么要传进来：这份输出是「采不到声音」时的第一手材料，而它原来只列
// 系统里有哪些端点 —— 用户指定过采集设备、或程序处在接管模式下采的和
// 他以为的不是同一个时，列表里看不出**程序到底在采哪个**，只能靠猜。
inline void printAudioDevices(const std::string& captureId = std::string(),
                              int virtualSink = -1) {
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&en)))) {
        audioOut("(cannot get the device enumerator)\n");
        return;
    }

    audioOut("=== Default playback devices ===\n");
    // 说明程序到底采哪个：不指定采集端点时采的就是这里列出的默认端点，
    // 指定了则采那一个（见下面的「当前采集端点」段）。
    audioOut("  (without a chosen capture endpoint, this default output is what gets captured)\n");
    struct { const char* label; ERole role; } roles[] = {
        {"Console       ", eConsole},
        {"Multimedia    ", eMultimedia},
        {"Communications", eCommunications},
    };
    for (auto& r : roles) {
        ComPtr<IMMDevice> dev;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, r.role, &dev)))
            audioOut("  %s => %s\n", r.label, audioDevName(dev.Get()).c_str());
        else
            audioOut("  %s => (none)\n", r.label);
    }

    audioOut("\n=== Active output devices ===\n");
    ComPtr<IMMDeviceCollection> coll;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll))) {
        audioOut("  (enumeration failed)\n");
        return;
    }

    UINT32 n = 0;
    coll->GetCount(&n);
    bool captureMarked = false;
    for (UINT32 i = 0; i < n; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(coll->Item(i, &dev))) continue;

        // 端点 id 与配置里存的是同一串（{0.0.0.00000000}.{GUID}），
        // 用来给「当前采集端点」打标记。
        std::string thisId;
        {
            LPWSTR wid = nullptr;
            if (SUCCEEDED(dev->GetId(&wid)) && wid) {
                char b[512] = {};
                WideCharToMultiByte(CP_UTF8, 0, wid, -1, b, 511, nullptr, nullptr);
                thisId = b;
                CoTaskMemFree(wid);
            }
        }
        const bool isCapture = !captureId.empty() && thisId == captureId;
        if (isCapture) captureMarked = true;

        audioOut("  %s%s\n", audioDevName(dev.Get()).c_str(),
                 isCapture ? "    <- capturing" : "");

        ComPtr<IAudioClient> client;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
            audioOut("       (cannot open)\n");
            continue;
        }

        WAVEFORMATEX* fmt = nullptr;
        if (FAILED(client->GetMixFormat(&fmt))) continue;

        REFERENCE_TIME def = 0, minP = 0;
        client->GetDevicePeriod(&def, &minP);
        audioOut("       %u Hz / %u ch  |  default period %.2f ms  min period %.2f ms\n",
                 fmt->nSamplesPerSec, fmt->nChannels,
                 def / 10000.0, minP / 10000.0);
        CoTaskMemFree(fmt);
    }

    // 输入设备与串流采集无关（本程序采的是**输出端点的环回**），
    // 列出来只是完整起见 —— 加一句说明，免得用户以为要在这里选麦克风。
    audioOut("\n=== Active input devices (reference only, not streamed) ===\n");
    ComPtr<IMMDeviceCollection> caps;
    if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &caps))) {
        UINT32 cn = 0;
        caps->GetCount(&cn);
        for (UINT32 i = 0; i < cn; ++i) {
            ComPtr<IMMDevice> dev;
            if (SUCCEEDED(caps->Item(i, &dev)))
                audioOut("  %s\n", audioDevName(dev.Get()).c_str());
        }
    }

    // 一句话结论，省得用户自己在上面那堆里找「程序到底采的是哪个」。
    audioOut("\n=== Current capture endpoint ===\n");
    if (captureId.empty()) {
        audioOut("  following the system default output (none chosen)\n");
    } else if (captureMarked) {
        audioOut("  the chosen endpoint is marked above (<- capturing)\n");
    } else {
        // 指定了但不在活动列表里：常见于端点被拔出/禁用，或换了设备后
        // GUID 变了 —— 这正是「显示已连接但没声音」的典型原因。
        audioOut("  the chosen endpoint is not in the active list (maybe unplugged or disabled)\n");
        // 完整 id 打全：配置文件里的 captureDeviceId 就是这个值，
        // 用户要手工核对/回填时能直接复制，缩略了反而没法用。
        audioOut("  id: %s\n", captureId.c_str());
    }
    // 指明去哪改：诊断输出只回答「现在是什么」，改要在菜单里做。
    audioOut("  (change it from the tray menu: Devices > Capture from)\n");

    // 接管模式是否可用 —— 「电脑和音箱同时出声」十有八九是因为缺这个。
    audioOut("\n=== Virtual sound card (takeover mode) ===\n");
    if (virtualSink < 0) {
        audioOut("  (not checked)\n");
    } else if (virtualSink == 1) {
        audioOut("  virtual output found: system audio can be taken over, PC stays silent\n");
    } else {
        audioOut("  no virtual output found: system audio also goes to the PC output"
                 " (install VB-Cable for takeover)\n");
    }

    // 输出位置的提示：从没有控制台的父进程（双击、计划任务）拉起时，
    // 终端里看不到这段，唯一能看的地方就是这个日志文件。
    audioOut("\noutput also written to: %s\n", audioDevLogPath().c_str());
}

} // namespace fxchain
