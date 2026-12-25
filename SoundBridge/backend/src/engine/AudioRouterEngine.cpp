#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "AudioRouterEngine.h"

#include "../audio/DeviceNotificationClient.h"
#include "../audio/LoopbackCapture.h"
#include "../audio/MultiRenderer.h"
#include "../util/Win32Util.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>

// ---------------------------------------------------------------------------
namespace {

constexpr float Pi = 3.14159265358979323846f;

class ComApartment {
public:
    ComApartment() {
        m_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(m_hr) && m_hr != RPC_E_CHANGED_MODE)
            throw std::runtime_error("CoInitializeEx failed");
    }
    ~ComApartment() { if (SUCCEEDED(m_hr)) CoUninitialize(); }
private:
    HRESULT m_hr = E_FAIL;
};

float CalculatePeakLevel(const std::vector<BYTE>& buf, const WAVEFORMATEX* fmt) {
    if (buf.empty() || !fmt) return 0.0f;
    float peak = 0.0f;
    if (fmt->wBitsPerSample == 32) {
        const float* s = reinterpret_cast<const float*>(buf.data());
        size_t n = buf.size() / sizeof(float);
        for (size_t i = 0; i < n; ++i)
            peak = std::max(peak, std::fabs(s[i]));
    } else if (fmt->wBitsPerSample == 16) {
        const int16_t* s = reinterpret_cast<const int16_t*>(buf.data());
        size_t n = buf.size() / sizeof(int16_t);
        for (size_t i = 0; i < n; ++i)
            peak = std::max(peak, std::fabs(s[i] / 32768.0f));
    }
    return std::min(peak, 1.0f);
}

// Generate 3 × 800 Hz sine-wave beeps (200ms on, 100ms silence between).
// Format must be 32-bit float PCM; other formats produce silent buffers
// (tone generation for integer PCM can be added later if needed).
std::vector<uint8_t> GenerateCalibrationBeeps(
    uint32_t sampleRate,
    uint32_t bitsPerSample,
    uint32_t channels,
    uint32_t blockAlign)
{
    const float  freq       = 800.0f;
    const float  amplitude  = 0.45f;   // -7 dBFS — audible but not harsh
    const int    beepMs     = 200;
    const int    gapMs      = 100;
    const int    numBeeps   = 3;

    auto msToFrames = [&](int ms) {
        return static_cast<size_t>(sampleRate) * ms / 1000;
    };

    size_t beepFrames = msToFrames(beepMs);
    size_t gapFrames  = msToFrames(gapMs);
    size_t totalFrames = numBeeps * beepFrames + (numBeeps - 1) * gapFrames;
    size_t totalBytes  = totalFrames * blockAlign;

    std::vector<uint8_t> buffer(totalBytes, 0);

    if (bitsPerSample == 32 && channels > 0 && blockAlign > 0) {
        float* out = reinterpret_cast<float*>(buffer.data());
        size_t frame = 0;

        for (int b = 0; b < numBeeps; ++b) {
            for (size_t i = 0; i < beepFrames; ++i, ++frame) {
                float sample = amplitude *
                    std::sin(2.0f * Pi * freq * i / sampleRate);
                for (uint32_t ch = 0; ch < channels; ++ch)
                    out[frame * channels + ch] = sample;
            }
            if (b < numBeeps - 1)
                frame += gapFrames;   // already zero-filled
        }
    }
    return buffer;
}

class NotificationRegistration {
public:
    explicit NotificationRegistration(DeviceNotificationClient* client)
        : m_client(client)
    {
        if (!m_client) return;
        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(m_enumerator.GetAddressOf()));
        if (SUCCEEDED(hr) && m_enumerator) {
            if (SUCCEEDED(m_enumerator->RegisterEndpointNotificationCallback(m_client.Get()))) {
                m_registered = true;
            }
        }
    }

    ~NotificationRegistration() {
        if (m_registered && m_enumerator && m_client) {
            m_enumerator->UnregisterEndpointNotificationCallback(m_client.Get());
        }
    }

private:
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator>      m_enumerator;
    Microsoft::WRL::ComPtr<DeviceNotificationClient> m_client;
    bool                                             m_registered = false;
};

bool ContainsCaseInsensitive(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
    return it != haystack.end();
}

bool IsLikelyBluetooth(const AudioDevice& d) {
    return ContainsCaseInsensitive(d.friendlyName, L"bluetooth")
        || ContainsCaseInsensitive(d.friendlyName, L"hands-free")
        || ContainsCaseInsensitive(d.friendlyName, L"bthhfenum");
}

bool FormatsMatch(const WAVEFORMATEX* a, const WAVEFORMATEX* b) {
    if (!a || !b) return false;
    return a->wFormatTag == b->wFormatTag
        && a->nChannels == b->nChannels
        && a->nSamplesPerSec == b->nSamplesPerSec
        && a->wBitsPerSample == b->wBitsPerSample
        && a->nBlockAlign == b->nBlockAlign
        && a->cbSize == b->cbSize;
}

std::wstring SelectFallbackSource(
    const std::vector<AudioDevice>& devices,
    const std::wstring&             failedSourceId,
    const std::set<std::wstring>&   activeOutputs)
{
    int bestScore = -1;
    std::wstring bestId;
    for (const auto& d : devices) {
        if (d.id == failedSourceId) continue;
        int score = 0;
        if (!IsLikelyBluetooth(d)) score += 100;
        if (d.formFactor == Speakers || d.formFactor == LineLevel || d.formFactor == SPDIF) score += 20;
        if (activeOutputs.find(d.id) == activeOutputs.end()) score += 10;
        if (d.isDefault) score += 5;
        if (score > bestScore) {
            bestScore = score;
            bestId = d.id;
        }
    }
    return bestId;
}

} // namespace

// ---------------------------------------------------------------------------
AudioRouterEngine::~AudioRouterEngine() { Stop(); }

// ---------------------------------------------------------------------------
std::vector<AudioDevice> AudioRouterEngine::GetRenderDevices() const {
    ComApartment com;
    DeviceEnumerator enumerator;
    return enumerator.GetRenderDevices();
}

// ---------------------------------------------------------------------------
void AudioRouterEngine::StoreLastError(const std::string& msg) {
    std::lock_guard<std::mutex> lock(m_configMutex);
    m_lastError = msg;
}

std::string AudioRouterEngine::GetLastError() const {
    std::lock_guard<std::mutex> lock(m_configMutex);
    return m_lastError;
}

std::wstring AudioRouterEngine::GetActiveSourceDeviceId() const {
    std::lock_guard<std::mutex> lock(m_configMutex);
    return m_activeSourceDeviceId.empty() ? m_sourceDeviceId : m_activeSourceDeviceId;
}

// ---------------------------------------------------------------------------
void AudioRouterEngine::SetSourceDevice(std::wstring deviceId) {
    if (IsRunning())
        throw std::runtime_error("Cannot change source device while routing is active. Call Stop() first.");
    std::lock_guard<std::mutex> lock(m_configMutex);
    m_sourceDeviceId = std::move(deviceId);
    m_lastError.clear();
}

void AudioRouterEngine::SetOutputDevices(std::vector<std::wstring> deviceIds) {
    if (IsRunning())
        throw std::runtime_error("Cannot change output devices while routing is active. Call Stop() first.");
    std::lock_guard<std::mutex> lock(m_configMutex);
    m_outputDeviceIds = std::move(deviceIds);
    m_lastError.clear();
}

void AudioRouterEngine::SetOutputVolume(const std::wstring& deviceId, float gain) {
    std::lock_guard<std::mutex> lock(m_configMutex);
    m_outputVolumes[deviceId] = std::max(0.0f, std::min(1.0f, gain));
}

void AudioRouterEngine::SetOutputDelayMs(const std::wstring& deviceId, int ms) {
    std::lock_guard<std::mutex> lock(m_configMutex);
    m_outputDelays[deviceId] = std::max(0, std::min(ms, 2000));
}

// ---------------------------------------------------------------------------
void AudioRouterEngine::Start() {
    if (IsRunning()) return;

    std::wstring sourceId;
    std::vector<std::wstring>    outputIds;
    std::map<std::wstring,float> volumes;
    std::map<std::wstring,int>   delays;
    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        sourceId  = m_sourceDeviceId;
        outputIds = m_outputDeviceIds;
        volumes   = m_outputVolumes;
        delays    = m_outputDelays;
        m_activeSourceDeviceId = sourceId;
        m_lastError.clear();
    }

    if (sourceId.empty())
        throw std::runtime_error("Source device is not configured.");
    if (outputIds.empty())
        throw std::runtime_error("At least one output device must be configured.");

    m_running          = true;
    m_peakLevel        = 0.0f;
    m_activeOutputCount = 0;
    m_worker = std::thread(
        &AudioRouterEngine::RoutingLoop, this,
        std::move(sourceId),
        std::move(outputIds),
        std::move(volumes),
        std::move(delays));
}

void AudioRouterEngine::Stop() {
    m_running = false;
    if (m_worker.joinable()) m_worker.join();
    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        m_activeSourceDeviceId.clear();
    }
    m_peakLevel         = 0.0f;
    m_activeOutputCount = 0;
    m_sampleRate        = 0;
    m_bitsPerSample     = 0;
    m_channels          = 0;
    m_blockAlign        = 0;
    {
        std::lock_guard<std::mutex> lock(m_calibMutex);
        m_calibBuffer.clear();
    }
}

void AudioRouterEngine::UpdateRouting(
    std::wstring               sourceDeviceId,
    std::vector<std::wstring>  outputDeviceIds)
{
    Stop();
    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        m_sourceDeviceId  = std::move(sourceDeviceId);
        m_outputDeviceIds = std::move(outputDeviceIds);
        m_lastError.clear();
    }
    Start();
}

// ---------------------------------------------------------------------------
void AudioRouterEngine::PlayCalibrationTone() {
    if (!IsRunning())
        throw std::runtime_error("Routing is not active. Start routing before playing calibration beeps.");

    uint32_t sr  = m_sampleRate.load();
    uint32_t bps = m_bitsPerSample.load();
    uint32_t ch  = m_channels.load();
    uint32_t ba  = m_blockAlign.load();

    if (sr == 0)
        throw std::runtime_error("Audio format not yet initialised. Wait a moment and try again.");

    auto beeps = GenerateCalibrationBeeps(sr, bps, ch, ba);

    std::lock_guard<std::mutex> lock(m_calibMutex);
    m_calibBuffer = std::move(beeps);
}

void AudioRouterEngine::RequestReconnectOutput(const std::wstring& deviceId) {
    if (deviceId.empty() || !IsRunning()) return;
    std::lock_guard<std::mutex> lock(m_manualReconnectMutex);
    m_manualReconnectQueue.push_back(deviceId);
}

// ---------------------------------------------------------------------------
void AudioRouterEngine::RoutingLoop(
    std::wstring               sourceDeviceId,
    std::vector<std::wstring>  outputDeviceIds,
    std::map<std::wstring,float> volumes,
    std::map<std::wstring,int>   delays)
{
    try {
        ComApartment com;
        DeviceEnumerator enumerator;

        Microsoft::WRL::ComPtr<DeviceNotificationClient> notifyClient;
        notifyClient.Attach(new DeviceNotificationClient());
        NotificationRegistration notifyReg(notifyClient.Get());

        // ---- Open source device ----------------------------------------
        std::wstring currentSourceId = std::move(sourceDeviceId);
        auto sourceDevice = enumerator.GetDeviceById(currentSourceId);
        if (!sourceDevice)
            throw std::runtime_error("Could not open source device: " + ToUtf8(currentSourceId));

        auto capture = std::make_unique<LoopbackCapture>(sourceDevice);
        const WAVEFORMATEX* format = capture->GetFormat();

        WAVEFORMATEXTENSIBLE currentFormatCopy{};
        {
            size_t copyBytes = std::min(
                sizeof(WAVEFORMATEX) + static_cast<size_t>(format->cbSize),
                sizeof(WAVEFORMATEXTENSIBLE));
            std::memcpy(&currentFormatCopy, format, copyBytes);
        }

        // Store format so PlayCalibrationTone can generate matching PCM
        m_sampleRate    = format->nSamplesPerSec;
        m_bitsPerSample = format->wBitsPerSample;
        m_channels      = format->nChannels;
        m_blockAlign    = format->nBlockAlign;

        // ---- Build renderer for each output device ----------------------
        MultiRenderer renderer;
        auto allDevices = enumerator.GetRenderDevices();
        std::set<std::wstring> activeOutputSet(outputDeviceIds.begin(), outputDeviceIds.end());

        for (const auto& outputId : outputDeviceIds) {
            if (outputId == currentSourceId) continue;
            auto outputDevice = enumerator.GetDeviceById(outputId);
            if (!outputDevice) continue;

            auto it = std::find_if(allDevices.begin(), allDevices.end(),
                [&](const AudioDevice& d) { return d.id == outputId; });

            std::wstring outputName = (it != allDevices.end()) ? it->friendlyName : outputId;

            float gain    = 1.0f;
            int   delayMs = 0;
            auto vit = volumes.find(outputId);  if (vit != volumes.end()) gain    = vit->second;
            auto dit = delays.find(outputId);   if (dit != delays.end())  delayMs = dit->second;

            renderer.AddDevice(outputDevice, outputId, outputName, format, gain, delayMs);
        }

        if (renderer.DeviceCount() == 0)
            throw std::runtime_error("No output devices could be opened. Check device availability.");

        m_activeOutputCount = renderer.DeviceCount();
        capture->Start();

        // ---- Off-thread stream preparation & retry state ----------------
        struct PreparedStreamResult {
            std::wstring                  deviceId;
            std::unique_ptr<RenderStream> stream;
            bool                          success = false;
            std::string                   error;
        };

        struct PendingReconnect {
            int attemptsUsed = 0;
            std::chrono::steady_clock::time_point firstQueuedAt;
            std::chrono::steady_clock::time_point nextTryAt;
        };

        constexpr std::array<int, 8> kRetryBackoffMs = { 250, 500, 1000, 1500, 2000, 2500, 3000, 4000 };

        std::mutex                        readyMutex;
        std::vector<PreparedStreamResult> readyStreams;
        std::set<std::wstring>            inFlightPrep;
        std::map<std::wstring, PendingReconnect> pendingReconnects;
        std::vector<std::thread>          prepThreads;

        auto cleanupPrepThreads = [&]() {
            for (auto& t : prepThreads) {
                if (t.joinable()) t.join();
            }
            prepThreads.clear();
        };

        auto queueRetry = [&](const std::wstring& devId, bool resetAttempts) {
            if (activeOutputSet.find(devId) == activeOutputSet.end()) return;
            if (devId == currentSourceId) return;
            auto now = std::chrono::steady_clock::now();
            auto it = pendingReconnects.find(devId);
            if (it == pendingReconnects.end()) {
                pendingReconnects.emplace(devId, PendingReconnect{
                    0, now, now + std::chrono::milliseconds(kRetryBackoffMs[0])
                });
            } else if (resetAttempts) {
                it->second.attemptsUsed = 0;
                it->second.nextTryAt = now + std::chrono::milliseconds(kRetryBackoffMs[0]);
            }
        };

        auto spawnPrepThread = [&](const std::wstring& devId) {
            if (inFlightPrep.find(devId) != inFlightPrep.end()) return;

            float gain = 1.0f;
            int delayMs = 0;
            {
                std::lock_guard<std::mutex> lock(m_configMutex);
                auto vit = m_outputVolumes.find(devId); if (vit != m_outputVolumes.end()) gain = vit->second;
                auto dit = m_outputDelays.find(devId);  if (dit != m_outputDelays.end())  delayMs = dit->second;
            }

            WAVEFORMATEXTENSIBLE fmtSnapshot = currentFormatCopy;
            inFlightPrep.insert(devId);

            prepThreads.emplace_back([&, devId, gain, delayMs, fmtSnapshot]() {
                PreparedStreamResult res;
                res.deviceId = devId;
                try {
                    ComApartment threadCom;
                    DeviceEnumerator threadEnum;
                    auto dev = threadEnum.GetDeviceById(devId);
                    if (!dev) {
                        throw std::runtime_error("Device not active or not found.");
                    }
                    auto list = threadEnum.GetRenderDevices();
                    auto it = std::find_if(list.begin(), list.end(),
                        [&](const AudioDevice& d) { return d.id == devId; });
                    std::wstring friendlyName = (it != list.end()) ? it->friendlyName : devId;

                    res.stream = std::make_unique<RenderStream>(
                        dev, friendlyName, &fmtSnapshot.Format, gain, delayMs);
                    res.success = true;
                } catch (const std::exception& e) {
                    res.success = false;
                    res.error = e.what();
                } catch (...) {
                    res.success = false;
                    res.error = "Unknown error preparing RenderStream.";
                }

                std::lock_guard<std::mutex> rLock(readyMutex);
                readyStreams.push_back(std::move(res));
            });
        };

        std::vector<BYTE> buffer;

        while (m_running.load()) {
            // ---- 1. Prune failed output streams FIRST -------------------
            auto prunedIds = renderer.PruneFailedStreams();
            if (!prunedIds.empty()) {
                m_activeOutputCount = renderer.DeviceCount();
                for (const auto& id : prunedIds) {
                    queueRetry(id, false);
                }
            }

            // ---- 2. Drain prepared streams from off-thread workers ------
            {
                std::vector<PreparedStreamResult> finished;
                {
                    std::lock_guard<std::mutex> rLock(readyMutex);
                    finished.swap(readyStreams);
                }
                for (auto& res : finished) {
                    inFlightPrep.erase(res.deviceId);
                    if (res.success && res.stream
                        && activeOutputSet.find(res.deviceId) != activeOutputSet.end()
                        && res.deviceId != currentSourceId)
                    {
                        auto pit = pendingReconnects.find(res.deviceId);
                        if (pit != pendingReconnects.end()) {
                            auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - pit->second.firstQueuedAt).count();
                            std::cerr << "[AutoReconnect] Reconnected " << ToUtf8(res.deviceId)
                                      << " in " << elapsedMs << " ms (attempt "
                                      << (pit->second.attemptsUsed + 1) << ")\n";
                            pendingReconnects.erase(pit);
                        }
                        renderer.AddPreparedStream(res.deviceId, std::move(res.stream));
                        m_activeOutputCount = renderer.DeviceCount();
                    } else if (!res.success) {
                        auto pit = pendingReconnects.find(res.deviceId);
                        if (pit != pendingReconnects.end()) {
                            pit->second.attemptsUsed++;
                            if (pit->second.attemptsUsed >= static_cast<int>(kRetryBackoffMs.size())) {
                                std::cerr << "[AutoReconnect] Giving up on " << ToUtf8(res.deviceId)
                                          << ": " << res.error << "\n";
                                pendingReconnects.erase(pit);
                            } else {
                                int waitMs = kRetryBackoffMs[static_cast<size_t>(pit->second.attemptsUsed)];
                                pit->second.nextTryAt = std::chrono::steady_clock::now()
                                                      + std::chrono::milliseconds(waitMs);
                            }
                        }
                    }
                }
            }

            // ---- 3. Drain IMMNotificationClient events ------------------
            bool sourceLost = false;
            auto events = notifyClient->DrainEvents();
            for (const auto& ev : events) {
                if (ev.type == DeviceEventType::Lost) {
                    if (ev.deviceId == currentSourceId) {
                        sourceLost = true;
                    } else {
                        renderer.RemoveDevice(ev.deviceId);
                        pendingReconnects.erase(ev.deviceId);
                        m_activeOutputCount = renderer.DeviceCount();
                    }
                } else if (ev.type == DeviceEventType::Available) {
                    if (activeOutputSet.find(ev.deviceId) != activeOutputSet.end()
                        && ev.deviceId != currentSourceId
                        && !renderer.HasDevice(ev.deviceId))
                    {
                        queueRetry(ev.deviceId, true);
                    }
                }
            }

            // ---- 3b. Drain manual reconnect requests (UI click) ---------
            {
                std::vector<std::wstring> manualIds;
                {
                    std::lock_guard<std::mutex> mLock(m_manualReconnectMutex);
                    manualIds.swap(m_manualReconnectQueue);
                }
                for (const auto& id : manualIds) {
                    if (id == currentSourceId || renderer.HasDevice(id)) continue;
                    // Allow tapping a returning template device back into the ongoing session.
                    activeOutputSet.insert(id);
                    auto now = std::chrono::steady_clock::now();
                    auto pit = pendingReconnects.find(id);
                    if (pit == pendingReconnects.end()) {
                        pendingReconnects.emplace(id, PendingReconnect{ 0, now, now });
                    } else {
                        pit->second.attemptsUsed = 0;
                        pit->second.firstQueuedAt = now;
                        pit->second.nextTryAt = now;
                    }
                }
            }

            // ---- 4. Handle source device loss (auto-switch) -------------
            if (sourceLost || capture->IsFailed()) {
                capture->Stop();
                auto available = enumerator.GetRenderDevices();
                std::wstring fallbackId = SelectFallbackSource(available, currentSourceId, activeOutputSet);
                if (fallbackId.empty()) {
                    cleanupPrepThreads();
                    throw std::runtime_error("Source audio device was disconnected and no fallback device is available.");
                }

                auto newSourceDev = enumerator.GetDeviceById(fallbackId);
                if (!newSourceDev) {
                    cleanupPrepThreads();
                    throw std::runtime_error("Fallback source device could not be opened.");
                }

                // Prevent routing the new source into itself
                if (renderer.RemoveDevice(fallbackId)) {
                    m_activeOutputCount = renderer.DeviceCount();
                }
                pendingReconnects.erase(fallbackId);

                auto newCapture = std::make_unique<LoopbackCapture>(newSourceDev);
                const WAVEFORMATEX* newFmt = newCapture->GetFormat();
                bool formatChanged = !FormatsMatch(newFmt, &currentFormatCopy.Format);

                capture = std::move(newCapture);
                format = capture->GetFormat();
                {
                    size_t copyBytes = std::min(
                        sizeof(WAVEFORMATEX) + static_cast<size_t>(format->cbSize),
                        sizeof(WAVEFORMATEXTENSIBLE));
                    std::memset(&currentFormatCopy, 0, sizeof(currentFormatCopy));
                    std::memcpy(&currentFormatCopy, format, copyBytes);
                }

                m_sampleRate    = format->nSamplesPerSec;
                m_bitsPerSample = format->wBitsPerSample;
                m_channels      = format->nChannels;
                m_blockAlign    = format->nBlockAlign;

                currentSourceId = fallbackId;
                {
                    std::lock_guard<std::mutex> lock(m_configMutex);
                    m_activeSourceDeviceId = currentSourceId;
                }

                if (formatChanged) {
                    for (const auto& outputId : outputDeviceIds) {
                        if (outputId == currentSourceId) continue;
                        renderer.RemoveDevice(outputId);
                        auto outDev = enumerator.GetDeviceById(outputId);
                        if (!outDev) continue;
                        auto it = std::find_if(available.begin(), available.end(),
                            [&](const AudioDevice& d) { return d.id == outputId; });
                        std::wstring outputName = (it != available.end()) ? it->friendlyName : outputId;
                        float gain = 1.0f;
                        int delayMs = 0;
                        {
                            std::lock_guard<std::mutex> lock(m_configMutex);
                            auto vit = m_outputVolumes.find(outputId); if (vit != m_outputVolumes.end()) gain = vit->second;
                            auto dit = m_outputDelays.find(outputId);  if (dit != m_outputDelays.end())  delayMs = dit->second;
                        }
                        renderer.AddDevice(outDev, outputId, outputName, format, gain, delayMs);
                    }
                    m_activeOutputCount = renderer.DeviceCount();
                }

                capture->Start();
                std::cerr << "[AutoSwitch] Source shifted to " << ToUtf8(currentSourceId) << "\n";
            }

            // ---- 5. Dispatch due reconnects off-thread ------------------
            {
                auto now = std::chrono::steady_clock::now();
                for (const auto& [devId, pending] : pendingReconnects) {
                    if (now >= pending.nextTryAt
                        && !renderer.HasDevice(devId)
                        && inFlightPrep.find(devId) == inFlightPrep.end())
                    {
                        spawnPrepThread(devId);
                    }
                }
            }

            // ---- 6. Inject calibration tone if one is pending -----------
            {
                std::lock_guard<std::mutex> cLock(m_calibMutex);
                if (!m_calibBuffer.empty()) {
                    renderer.PushAudio(m_calibBuffer.data(), m_calibBuffer.size());
                    m_calibBuffer.clear();
                }
            }

            // ---- 7. Read captured audio and fan out ---------------------
            buffer.clear();
            size_t bytes = capture->ReadAvailable(buffer);
            if (bytes > 0) {
                renderer.PushAudio(buffer.data(), bytes);
                m_peakLevel = CalculatePeakLevel(buffer, format);
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        capture->Stop();
        cleanupPrepThreads();

    } catch (const std::exception& e) {
        StoreLastError(e.what());
        m_running           = false;
        m_peakLevel         = 0.0f;
        m_activeOutputCount = 0;
        m_sampleRate        = 0;
    } catch (...) {
        StoreLastError("Unknown error in routing loop.");
        m_running           = false;
        m_peakLevel         = 0.0f;
        m_activeOutputCount = 0;
        m_sampleRate        = 0;
    }
}
