#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <chrono>
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "protocol.h"
#include "screen_capture.h"
#include "h264_encoder.h"
#include "audio_capture.h"

constexpr UINT WM_TRAYICON = WM_USER + 1;
constexpr UINT ID_TRAY_EXIT = 1001;
constexpr UINT ID_TRAY_CONSOLE = 1002;

static std::atomic<bool> g_appRunning{true};
static std::atomic<bool> g_streaming{false};
static bool g_consoleVisible = false;
static HWND g_hwnd = nullptr;
static NOTIFYICONDATAW g_nid = {};

void LogMsg(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    printf("[BedCast] %s\n", buf);
    fflush(stdout);
}

std::string GetLocalIPs() {
    char hostname[256] = {};
    gethostname(hostname, sizeof(hostname));
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    std::string result;
    if (getaddrinfo(hostname, nullptr, &hints, &res) == 0) {
        for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
            auto* sin = reinterpret_cast<sockaddr_in*>(p->ai_addr);
            char ip[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
            if (std::string(ip) != "127.0.0.1") {
                if (!result.empty()) result += " / ";
                result += ip;
            }
        }
        freeaddrinfo(res);
    }
    return result.empty() ? "Unknown" : result;
}

void StreamingServerLoop() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL reuse = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in bindAddr = {};
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_addr.s_addr = INADDR_ANY;
    bindAddr.sin_port = htons(BEDCAST_PORT);

    if (bind(sock, reinterpret_cast<sockaddr*>(&bindAddr), sizeof(bindAddr)) == SOCKET_ERROR) {
        LogMsg("Failed to bind UDP port %d (err=%d)", BEDCAST_PORT, WSAGetLastError());
        closesocket(sock);
        WSACleanup();
        return;
    }

    u_long nonBlocking = 1;
    ioctlsocket(sock, FIONBIO, &nonBlocking);

    char computerName[128] = "Windows-PC";
    DWORD nameLen = sizeof(computerName);
    GetComputerNameA(computerName, &nameLen);

    LogMsg("Ready on UDP %d | Host: %s | IP: %s", BEDCAST_PORT, computerName, GetLocalIPs().c_str());

    sockaddr_in clientAddr = {};
    int clientAddrLen = sizeof(clientAddr);
    auto lastHeartbeat = std::chrono::steady_clock::now();

    ScreenCapture capture;
    H264Encoder encoder;
    AudioCapture audio;
    std::mutex sockMutex;

    int targetW = 1280;
    int targetH = 720;
    int targetFps = 30;
    uint32_t frameId = 0;
    std::atomic<uint32_t> audioSeq{0};
    std::vector<uint8_t> nv12Buf;
    std::vector<uint8_t> h264Buf;
    auto lastFrameSentTime = std::chrono::steady_clock::now();

    auto stopSession = [&]() {
        if (g_streaming.exchange(false)) {
            LogMsg("Stopping stream session -> entering zero-power idle mode.");
            audio.Stop();
            encoder.Shutdown();
            capture.Shutdown();
        }
    };

    while (g_appRunning) {
        while (true) {
            uint8_t rxBuf[256];
            sockaddr_in fromAddr = {};
            int fromLen = sizeof(fromAddr);
            int n = recvfrom(sock, reinterpret_cast<char*>(rxBuf), sizeof(rxBuf), 0,
                             reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);
            if (n <= 0) break;

            uint8_t pktType = rxBuf[0];
            if (pktType == PKT_DISCOVER_REQ) {
                std::vector<uint8_t> rsp;
                uint8_t len = static_cast<uint8_t>(strlen(computerName));
                rsp.push_back(PKT_DISCOVER_RSP);
                rsp.push_back(len);
                rsp.insert(rsp.end(), computerName, computerName + len);
                std::lock_guard<std::mutex> lk(sockMutex);
                sendto(sock, reinterpret_cast<const char*>(rsp.data()), static_cast<int>(rsp.size()), 0,
                       reinterpret_cast<sockaddr*>(&fromAddr), fromLen);
            } else if (pktType == PKT_START_STREAM && n >= static_cast<int>(sizeof(StartStreamPacket))) {
                auto* req = reinterpret_cast<const StartStreamPacket*>(rxBuf);
                int reqW = ntohs(req->width);
                int reqH = ntohs(req->height);
                int reqFps = std::clamp(static_cast<int>(req->fps), 15, 60);
                int reqBitrate = std::clamp(static_cast<int>(ntohs(req->bitrateKbps)), 500, 20000);

                reqW = (reqW > 0 ? reqW : 1280) & ~1;
                reqH = (reqH > 0 ? reqH : 720) & ~1;

                stopSession();

                clientAddr = fromAddr;
                clientAddrLen = fromLen;
                targetW = reqW;
                targetH = reqH;
                targetFps = reqFps;
                frameId = 0;
                audioSeq = 0;
                lastHeartbeat = std::chrono::steady_clock::now();

                char clientIp[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &clientAddr.sin_addr, clientIp, sizeof(clientIp));
                LogMsg("Starting stream to %s (%dx%d @ %dfps, %dkbps)",
                       clientIp, targetW, targetH, targetFps, reqBitrate);

                if (capture.Init() && encoder.Init(targetW, targetH, targetFps, reqBitrate)) {
                    g_streaming = true;
                    audio.Start([&](const uint8_t* pcmData, size_t byteLen) {
                        if (!g_streaming) return;
                        std::vector<uint8_t> pkt(sizeof(AudioPacketHeader) + byteLen);
                        auto* hdr = reinterpret_cast<AudioPacketHeader*>(pkt.data());
                        hdr->type = PKT_AUDIO_PACKET;
                        hdr->seq = htonl(audioSeq.fetch_add(1));
                        hdr->payloadLen = htons(static_cast<uint16_t>(byteLen));
                        hdr->reserved = 0;
                        std::memcpy(pkt.data() + sizeof(AudioPacketHeader), pcmData, byteLen);

                        std::lock_guard<std::mutex> lk(sockMutex);
                        sendto(sock, reinterpret_cast<const char*>(pkt.data()), static_cast<int>(pkt.size()), 0,
                               reinterpret_cast<sockaddr*>(&clientAddr), clientAddrLen);
                    });
                } else {
                    LogMsg("Failed to initialize capture or H264 encoder!");
                    stopSession();
                }
            } else if (pktType == PKT_HEARTBEAT) {
                lastHeartbeat = std::chrono::steady_clock::now();
            } else if (pktType == PKT_REQ_IDR) {
                if (g_streaming) encoder.RequestKeyFrame();
            } else if (pktType == PKT_STOP_STREAM) {
                stopSession();
            }
        }

        if (!g_streaming) {
            Sleep(50);
            continue;
        }

        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastHeartbeat).count() > 4000) {
            LogMsg("Client heartbeat timeout.");
            stopSession();
            continue;
        }

        auto frameStart = std::chrono::steady_clock::now();
        CaptureStatus capSt = capture.CaptureNV12(targetW, targetH, nv12Buf);

        bool forceKeepAlive = std::chrono::duration_cast<std::chrono::milliseconds>(
            frameStart - lastFrameSentTime).count() >= 500;

        if (capSt == CaptureStatus::Ok || (capSt == CaptureStatus::NoChange && forceKeepAlive && !nv12Buf.empty())) {
            int64_t ts100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                frameStart.time_since_epoch()).count() / 100;
            bool isKey = false;
            if (encoder.EncodeNV12(nv12Buf, ts100ns, h264Buf, isKey)) {
                uint32_t curFrame = ++frameId;
                uint16_t totalChunks = static_cast<uint16_t>((h264Buf.size() + MAX_UDP_PAYLOAD - 1) / MAX_UDP_PAYLOAD);

                std::vector<uint8_t> pkt(sizeof(VideoChunkHeader) + MAX_UDP_PAYLOAD);
                for (uint16_t idx = 0; idx < totalChunks; ++idx) {
                    size_t offset = idx * MAX_UDP_PAYLOAD;
                    uint16_t chunkLen = static_cast<uint16_t>(
                        std::min(MAX_UDP_PAYLOAD, h264Buf.size() - offset));

                    auto* hdr = reinterpret_cast<VideoChunkHeader*>(pkt.data());
                    hdr->type = PKT_VIDEO_CHUNK;
                    hdr->frameId = htonl(curFrame);
                    hdr->chunkIdx = htons(idx);
                    hdr->totalChunks = htons(totalChunks);
                    hdr->flags = isKey ? 1 : 0;
                    hdr->payloadLen = htons(chunkLen);
                    hdr->reserved = 0;

                    std::memcpy(pkt.data() + sizeof(VideoChunkHeader), h264Buf.data() + offset, chunkLen);

                    std::lock_guard<std::mutex> lk(sockMutex);
                    sendto(sock, reinterpret_cast<const char*>(pkt.data()),
                           static_cast<int>(sizeof(VideoChunkHeader) + chunkLen), 0,
                           reinterpret_cast<sockaddr*>(&clientAddr), clientAddrLen);
                }
                lastFrameSentTime = frameStart;
            }
        }

        int frameBudgetMs = 1000 / targetFps;
        int elapsedMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - frameStart).count());
        if (elapsedMs < frameBudgetMs) {
            Sleep(frameBudgetMs - elapsedMs);
        }
    }

    stopSession();
    closesocket(sock);
    WSACleanup();
}

void ToggleConsole() {
    g_consoleVisible = !g_consoleVisible;
    HWND consoleWnd = GetConsoleWindow();
    if (consoleWnd) {
        ShowWindow(consoleWnd, g_consoleVisible ? SW_SHOW : SW_HIDE);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_TRAYICON) {
        if (lParam == WM_RBUTTONUP || lParam == WM_LBUTTONUP) {
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);

            HMENU hMenu = CreatePopupMenu();
            std::wstring statusText = g_streaming
                ? L"状态: 正在投屏中"
                : L"状态: 待机中 (IP: " + std::wstring(GetLocalIPs().begin(), GetLocalIPs().end()) + L")";
            AppendMenuW(hMenu, MF_STRING | MF_DISABLED, 0, statusText.c_str());
            AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(hMenu, MF_STRING, ID_TRAY_CONSOLE,
                        g_consoleVisible ? L"隐藏运行日志" : L"显示运行日志");
            AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"退出 BedCast");

            TrackPopupMenu(hMenu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
            DestroyMenu(hMenu);
        }
        return 0;
    } else if (msg == WM_COMMAND) {
        UINT id = LOWORD(wParam);
        if (id == ID_TRAY_CONSOLE) {
            ToggleConsole();
        } else if (id == ID_TRAY_EXIT) {
            g_appRunning = false;
            PostQuitMessage(0);
        }
        return 0;
    } else if (msg == WM_DESTROY) {
        g_appRunning = false;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    EnsureBedCastDpiAwareness();

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Global\\BedCastSingleInstanceMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"BedCast 已在系统托盘运行中！", L"BedCast", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    AllocConsole();
    FILE* fp = nullptr;
    freopen_s(&fp, "CONOUT$", "w", stdout);
    ShowWindow(GetConsoleWindow(), SW_HIDE);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"BedCastTrayClass";
    RegisterClassW(&wc);

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"BedCast", 0, 0, 0, 0, 0, nullptr, nullptr, hInstance, nullptr);

    g_nid.cbSize = sizeof(NOTIFYICONDATAW);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"BedCast 局域网投屏 (右键菜单)");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    std::thread serverThread(StreamingServerLoop);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_appRunning = false;
    if (serverThread.joinable()) serverThread.join();

    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
