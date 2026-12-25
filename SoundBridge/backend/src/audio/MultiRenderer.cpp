#include "MultiRenderer.h"
#include "../util/Win32Util.h"

#include <algorithm>
#include <iostream>

bool MultiRenderer::AddDevice(
    Microsoft::WRL::ComPtr<IMMDevice> device,
    const std::wstring&               deviceId,
    const std::wstring&               name,
    const WAVEFORMATEX*               format,
    float                             gain,
    int                               delayMs)
{
    try {
        auto stream = std::make_unique<RenderStream>(device, name, format, gain, delayMs);
        AddPreparedStream(deviceId, std::move(stream));
        return true;
    } catch (const std::exception& e) {
        std::cerr << "[MultiRenderer] Could not open '" << ToUtf8(name) << "': "
                  << e.what() << "\n";
        return false;
    }
}

void MultiRenderer::AddPreparedStream(
    const std::wstring&           deviceId,
    std::unique_ptr<RenderStream> stream)
{
    if (!stream) return;

    std::unique_ptr<RenderStream> replaced;
    {
        std::lock_guard<std::mutex> lock(m_streamsMutex);
        for (auto& [id, existing] : m_streams) {
            if (id == deviceId) {
                replaced = std::move(existing);
                existing = std::move(stream);
                break;
            }
        }
        if (stream) {
            m_streams.emplace_back(deviceId, std::move(stream));
        }
    }
    // `replaced` (if any) destructs outside m_streamsMutex.
}

bool MultiRenderer::RemoveDevice(const std::wstring& deviceId) {
    std::unique_ptr<RenderStream> removed;
    {
        std::lock_guard<std::mutex> lock(m_streamsMutex);
        for (auto it = m_streams.begin(); it != m_streams.end(); ++it) {
            if (it->first == deviceId) {
                removed = std::move(it->second);
                m_streams.erase(it);
                break;
            }
        }
    }
    return removed != nullptr;
}

bool MultiRenderer::HasDevice(const std::wstring& deviceId) const {
    std::lock_guard<std::mutex> lock(m_streamsMutex);
    for (const auto& [id, stream] : m_streams) {
        if (id == deviceId && stream && !stream->IsFailed()) {
            return true;
        }
    }
    return false;
}

std::vector<std::wstring> MultiRenderer::PruneFailedStreams() {
    std::vector<std::wstring> removedIds;
    std::vector<std::unique_ptr<RenderStream>> removedStreams;

    {
        std::lock_guard<std::mutex> lock(m_streamsMutex);
        auto it = m_streams.begin();
        while (it != m_streams.end()) {
            if (!it->second || it->second->IsFailed()) {
                removedIds.push_back(it->first);
                removedStreams.push_back(std::move(it->second));
                it = m_streams.erase(it);
            } else {
                ++it;
            }
        }
    }
    // `removedStreams` destruct outside m_streamsMutex so thread::join() cannot deadlock.
    return removedIds;
}

void MultiRenderer::PushAudio(const BYTE* data, size_t numBytes) {
    std::lock_guard<std::mutex> lock(m_streamsMutex);
    for (auto& [id, stream] : m_streams) {
        if (stream) stream->Push(data, numBytes);
    }
}

void MultiRenderer::SetGain(const std::wstring& deviceId, float gain) {
    std::lock_guard<std::mutex> lock(m_streamsMutex);
    for (auto& [id, stream] : m_streams) {
        if (id == deviceId && stream) {
            stream->SetGain(gain);
            return;
        }
    }
}

size_t MultiRenderer::DeviceCount() const {
    std::lock_guard<std::mutex> lock(m_streamsMutex);
    return m_streams.size();
}
