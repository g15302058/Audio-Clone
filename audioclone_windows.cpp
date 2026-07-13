// Controls:
//   +/-  volume
//   m    mute
//   q    exit
//
// Build (MinGW): g++ -O2 -municode -static -static-libgcc -static-libstdc++ audioclone_windows.cpp -o audioclone.exe -lole32
// Build (MSVC):  cl /O2 /EHsc audioclone_windows.cpp ole32.lib

#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <fcntl.h>
#include <io.h>
#include <conio.h>
#include <vector>
#include <string>

DEFINE_GUID(MY_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM      0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

#define CHECK(hr, msg) do { if (FAILED(hr)) { fwprintf(stderr, L"Errore: %ls (hr=0x%08lx)\n", L##msg, (unsigned long)(hr)); exit(1); } } while (0)

static volatile bool g_running = true;
static BOOL WINAPI CtrlHandler(DWORD) { g_running = false; return TRUE; }

struct Device {
    IMMDevice*   dev;
    std::wstring name;
};

static std::vector<Device> ListRenderDevices(IMMDeviceEnumerator* enumr) {
    std::vector<Device> out;
    IMMDeviceCollection* coll = nullptr;
    CHECK(enumr->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll),
          "Error: can't find devices");
    UINT count = 0;
    coll->GetCount(&count);
    for (UINT i = 0; i < count; i++) {
        IMMDevice* dev = nullptr;
        if (FAILED(coll->Item(i, &dev))) continue;
        IPropertyStore* props = nullptr;
        std::wstring name = L"(Error: unkown device)";
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
            PROPVARIANT v; PropVariantInit(&v);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.pwszVal)
                name = v.pwszVal;
            PropVariantClear(&v);
            props->Release();
        }
        out.push_back({dev, name});
    }
    coll->Release();
    return out;
}

static int PickDevice(const std::vector<Device>& devs, const wchar_t* prompt, int exclude) {
    for (;;) {
        wprintf(L"%ls", prompt);
        wchar_t buf[16] = {0};
        if (!fgetws(buf, 16, stdin)) exit(1);
        int n = _wtoi(buf);
        if (n >= 1 && n <= (int)devs.size() && (n - 1) != exclude) return n - 1;
        if ((n - 1) == exclude) wprintf(L"  You choosed the same device, choose another one\n");
        else wprintf(L"  Insert a number between 1 and %d.\n", (int)devs.size());
    }
}

static bool IsFloatFormat(const WAVEFORMATEX* fmt) {
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)fmt;
        return IsEqualGUID(ext->SubFormat, MY_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
    }
    return false;
}

static void PlayTestTone(IAudioClient* client, IAudioRenderClient* render,
                         const WAVEFORMATEX* fmt, UINT32 bufFrames) {
    const bool isFloat = IsFloatFormat(fmt);
    const bool isPcm16 = !isFloat && fmt->wBitsPerSample == 16;
    if (!isFloat && !isPcm16) return;
    const double PI = 3.14159265358979323846;
    const double step = 2.0 * PI * 440.0 / (double)fmt->nSamplesPerSec;
    double phase = 0.0;
    UINT32 total = fmt->nSamplesPerSec / 2;
    UINT32 written = 0;
    while (written < total) {
        UINT32 padding = 0;
        client->GetCurrentPadding(&padding);
        UINT32 room = bufFrames - padding;
        UINT32 chunk = (room < total - written) ? room : (total - written);
        if (chunk == 0) { Sleep(5); continue; }
        BYTE* data = nullptr;
        HRESULT thr = render->GetBuffer(chunk, &data);
        if (FAILED(thr)) {
            wprintf(L"(GetBuffer error during the beep: hr=0x%08lx)\n", (unsigned long)thr);
            return;
        }
        for (UINT32 f = 0; f < chunk; f++) {
            double s = sin(phase) * 0.25;
            phase += step;
            for (UINT32 c = 0; c < fmt->nChannels; c++) {
                if (isFloat) ((float*)data)[f * fmt->nChannels + c] = (float)s;
                else         ((short*)data)[f * fmt->nChannels + c] = (short)(s * 32767.0);
            }
        }
        render->ReleaseBuffer(chunk, 0);
        written += chunk;
    }
    UINT32 padding = 1;
    while (padding > 0) { client->GetCurrentPadding(&padding); Sleep(10); }
}

int wmain() {
    _setmode(_fileno(stdout), _O_U16TEXT);
    _setmode(_fileno(stderr), _O_U16TEXT);
    CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Error: COM inizialization failed");
    SetConsoleCtrlHandler(CtrlHandler, TRUE);

    IMMDeviceEnumerator* enumr = nullptr;
    CHECK(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                           __uuidof(IMMDeviceEnumerator), (void**)&enumr),
          "Error: impossible to create the enumeration of devices");

    auto devs = ListRenderDevices(enumr);
    if (devs.size() < 2) {
        fwprintf(stderr, L"Found less than 2 devices, please add the other devices.\n");
        return 1;
    }

    std::wstring defaultId;
    {
        IMMDevice* defDev = nullptr;
        if (SUCCEEDED(enumr->GetDefaultAudioEndpoint(eRender, eConsole, &defDev))) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(defDev->GetId(&id)) && id) { defaultId = id; CoTaskMemFree(id); }
            defDev->Release();
        }
    }

    wprintf(L"Devices found:\n\n");
    for (size_t i = 0; i < devs.size(); i++) {
        LPWSTR id = nullptr;
        bool isDefault = false;
        if (SUCCEEDED(devs[i].dev->GetId(&id)) && id) {
            isDefault = (defaultId == id);
            CoTaskMemFree(id);
        }
        wprintf(L"  [%d] %ls%ls\n", (int)(i + 1), devs[i].name.c_str(),
                isDefault ? L"   <-- DEFAULT (Windows Default device)" : L"");
    }
    wprintf(L"\n");

    int si = PickDevice(devs, L"Source number:      ", -1);
    int ti = PickDevice(devs, L"Destination number:  ", si);

    IAudioClient* capClient = nullptr;
    CHECK(devs[si].dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                 (void**)&capClient), "Error: impossible to open the source");
    WAVEFORMATEX* fmt = nullptr;
    CHECK(capClient->GetMixFormat(&fmt), "Error: impossible to read source format");

    CHECK(capClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_LOOPBACK,
                                2000000 /*200 ms*/, 0, fmt, nullptr),
          "Error: impossible to begin the loopback capture on the source");

    IAudioCaptureClient* capture = nullptr;
    CHECK(capClient->GetService(__uuidof(IAudioCaptureClient), (void**)&capture),
          "Error: impossible to obtain capture services");

    IAudioClient* renClient = nullptr;
    CHECK(devs[ti].dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                 (void**)&renClient), "Error: impossible to open the destination");

    CHECK(renClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                1000000 /*100 ms*/, 0, fmt, nullptr),
          "Error: impossible to initialize the destination");

    IAudioRenderClient* render = nullptr;
    CHECK(renClient->GetService(__uuidof(IAudioRenderClient), (void**)&render),
          "Error: impossible to obtaion replication service");

    ISimpleAudioVolume* vol = nullptr;
    renClient->GetService(__uuidof(ISimpleAudioVolume), (void**)&vol);
    if (vol) { vol->SetMasterVolume(1.0f, nullptr); vol->SetMute(FALSE, nullptr); }
    float volume = 1.0f;              
    const float VOL_MAX = 3.0f;
    BOOL muted = FALSE;
    const bool fmtFloat = IsFloatFormat(fmt);
    const bool fmtPcm16 = !fmtFloat && fmt->wBitsPerSample == 16;
    if (!fmtFloat && !fmtPcm16)
        wprintf(L"(volume limited to 100%%)\n");

    UINT32 renBufFrames = 0;
    renClient->GetBufferSize(&renBufFrames);
    const UINT32 frameBytes = fmt->nBlockAlign;
    const UINT32 maxPadding = (UINT32)((double)fmt->nSamplesPerSec * 0.060); // 60 ms

    CHECK(renClient->Start(), "Error: impossible to start the reproduction");

    wprintf(L"\n>>> TEST: beep on the destination device: %ls\n", devs[ti].name.c_str());
    PlayTestTone(renClient, render, fmt, renBufFrames);

    CHECK(capClient->Start(), "Error: impossible to begin the capture");

    wprintf(L"\Cloning in progress:\n  %ls  ->  %ls\n\n"
            L"Controls:  [+]/[-] volume   [m] mute   [q] exit\n\n",
            devs[si].name.c_str(), devs[ti].name.c_str());

    ULONGLONG lastReport = GetTickCount64();
    unsigned long long capFrames = 0, dropFrames = 0;
    bool silentHintShown = false;

    while (g_running) {
        while (_kbhit()) {
            wint_t k = _getwch();
            if (k == L'q' || k == L'Q') g_running = false;
            else if (k == L'm' || k == L'M') {
                muted = !muted;
                wprintf(L"  Mute: %ls\n", muted ? L"YES" : L"NO");
            }
            else if (k == L'+' || k == L'=' || k == L'-' || k == L'_') {
                float d = (k == L'+' || k == L'=') ? 0.05f : -0.05f;
                volume += d;
                float cap = (fmtFloat || fmtPcm16) ? VOL_MAX : 1.0f;
                if (volume > cap) volume = cap;
                if (volume < 0.0f) volume = 0.0f;
                wprintf(L"  Volume: %.0f%%%ls\n", volume * 100.0f,
                        volume > 1.0f ? L"  (boost)" : L"");
            }
        }
        
        ULONGLONG now = GetTickCount64();
        if (now - lastReport >= 5000) {
            UINT32 padding = 0;
            renClient->GetCurrentPadding(&padding);
            double latencyMs = (double)padding * 1000.0 / (double)fmt->nSamplesPerSec;
            wprintf(L"  [status] audio: %ls | latency: %.0f ms | volume: %.0f%%%ls\n",
                    capFrames > 0 ? L"active" : L"absent",
                    latencyMs, volume * 100.0f, muted ? L" (muto)" : L"");
            if (capFrames == 0 && !silentHintShown) {
                wprintf(L"  -> No audio from source.\n");
                silentHintShown = true;
            }
            if (capFrames > 0) silentHintShown = false;
            capFrames = dropFrames = 0;
            lastReport = now;
        }

        UINT32 packetFrames = 0;
        capture->GetNextPacketSize(&packetFrames);
        if (packetFrames == 0) { Sleep(2); continue; }

        while (packetFrames != 0 && g_running) {
            BYTE* capData = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(capture->GetBuffer(&capData, &frames, &flags, nullptr, nullptr)))
                break;
            capFrames += frames;

            UINT32 padding = 0;
            renClient->GetCurrentPadding(&padding);

            if (padding > maxPadding) {
                dropFrames += frames;
            } else {
                UINT32 room = renBufFrames - padding;
                UINT32 toWrite = (frames < room) ? frames : room;
                if (toWrite > 0) {
                    BYTE* renData = nullptr;
                    if (SUCCEEDED(render->GetBuffer(toWrite, &renData))) {
                        if (muted || (flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                            memset(renData, 0, (size_t)toWrite * frameBytes);
                        } else if (volume == 1.0f || (!fmtFloat && !fmtPcm16)) {
                            memcpy(renData, capData, (size_t)toWrite * frameBytes);
                        } else if (fmtFloat) {
                            const float* in = (const float*)capData;
                            float* out = (float*)renData;
                            size_t nsamp = (size_t)toWrite * fmt->nChannels;
                            for (size_t s = 0; s < nsamp; s++) {
                                float x = in[s] * volume;
                                if (x >  1.0f) x =  1.0f;   
                                if (x < -1.0f) x = -1.0f;
                                out[s] = x;
                            }
                        } else { // PCM 16 bit
                            const short* in = (const short*)capData;
                            short* out = (short*)renData;
                            size_t nsamp = (size_t)toWrite * fmt->nChannels;
                            for (size_t s = 0; s < nsamp; s++) {
                                int x = (int)((float)in[s] * volume);
                                if (x >  32767) x =  32767;
                                if (x < -32768) x = -32768;
                                out[s] = (short)x;
                            }
                        }
                        render->ReleaseBuffer(toWrite, 0);
                    }
                }
            }

            capture->ReleaseBuffer(frames);
            capture->GetNextPacketSize(&packetFrames);
        }
    }

    wprintf(L"\Closing...\n");
    capClient->Stop();
    renClient->Stop();
    if (vol) vol->Release();
    render->Release();
    capture->Release();
    renClient->Release();
    capClient->Release();
    CoTaskMemFree(fmt);
    for (auto& d : devs) d.dev->Release();
    enumr->Release();
    CoUninitialize();
    return 0;
}
