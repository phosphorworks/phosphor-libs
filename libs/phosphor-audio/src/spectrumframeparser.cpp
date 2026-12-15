// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/SpectrumFrameParser.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <utility>

namespace PhosphorAudio {

namespace {

[[nodiscard]] constexpr bool isAsciiSpace(char c) noexcept
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

[[nodiscard]] constexpr std::string_view trimAscii(std::string_view view) noexcept
{
    std::size_t begin = 0;
    std::size_t end = view.size();
    while (begin < end && isAsciiSpace(view[begin])) {
        ++begin;
    }
    while (end > begin && isAsciiSpace(view[end - 1U])) {
        --end;
    }
    return view.substr(begin, end - begin);
}

[[nodiscard]] inline float sanitizeBar(float value) noexcept
{
    return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
}

} // namespace

SpectrumFrameParser::SpectrumFrameParser(SpectrumFrameParser&& other) noexcept
    : m_pending(std::move(other.m_pending))
    , m_readPos(std::exchange(other.m_readPos, 0U))
    , m_rawBars(other.m_rawBars)
    , m_smoothedBars(other.m_smoothedBars)
    , m_barCount(std::exchange(other.m_barCount, 0U))
{
    other.m_pending.clear();
}

SpectrumFrameParser& SpectrumFrameParser::operator=(SpectrumFrameParser&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    m_pending = std::move(other.m_pending);
    m_readPos = std::exchange(other.m_readPos, 0U);
    m_rawBars = other.m_rawBars;
    m_smoothedBars = other.m_smoothedBars;
    m_barCount = std::exchange(other.m_barCount, 0U);
    other.m_pending.clear();
    return *this;
}

std::size_t SpectrumFrameParser::parseAsciiLine(std::string_view line, std::span<float> outBars,
                                                int asciiMaxRange) noexcept
{
    if (asciiMaxRange <= 0 || outBars.empty()) {
        return 0;
    }

    line = trimAscii(line);
    if (line.empty()) {
        return 0;
    }
    if (line.back() == ';') {
        line.remove_suffix(1U);
    }

    const float maxF = static_cast<float>(asciiMaxRange);
    const std::size_t cap = outBars.size();
    std::size_t written = 0;
    std::size_t pos = 0;

    while (pos <= line.size() && written < cap) {
        const std::size_t sep = line.find(';', pos);
        const std::size_t tokenEnd = (sep == std::string_view::npos) ? line.size() : sep;
        std::string_view token = trimAscii(line.substr(pos, tokenEnd - pos));

        if (!token.empty()) {
            const char* first = token.data();
            const char* const last = first + token.size();
            // Match QByteArray::toInt() handling of an optional leading '+'.
            if (*first == '+') {
                ++first;
            }
            if (first < last && *first != '+' && (*first != '-' || first == token.data())) {
                int val = 0;
                const auto [ptr, ec] = std::from_chars(first, last, val);
                if (ec == std::errc{} && ptr == last) {
                    const int clamped = std::clamp(val, 0, asciiMaxRange);
                    outBars[written++] = static_cast<float>(clamped) / maxF;
                }
            }
        }

        if (sep == std::string_view::npos) {
            break;
        }
        pos = sep + 1U;
    }

    return written;
}

bool SpectrumFrameParser::appendChunk(std::string_view chunk)
{
    if (chunk.empty()) {
        return false;
    }

    if (m_readPos > 0U) {
        compactPending();
    }

    const std::size_t currentSize = m_pending.size();
    if (chunk.size() > kMaxBufferBytes || currentSize > kMaxBufferBytes - chunk.size()) {
        constexpr std::size_t kRetainedBytes = kMaxBufferBytes / 2U;
        if (chunk.size() >= kRetainedBytes) {
            const char* const src = chunk.data() + (chunk.size() - kRetainedBytes);
            m_pending.resize(kRetainedBytes);
            std::memcpy(m_pending.data(), src, kRetainedBytes);
        } else {
            const std::size_t keepOld = kRetainedBytes - chunk.size();
            const std::size_t dropOld = currentSize - keepOld;
            if (keepOld > 0U && dropOld > 0U) {
                std::memmove(m_pending.data(), m_pending.data() + dropOld, keepOld);
            }
            m_pending.resize(kRetainedBytes);
            std::memcpy(m_pending.data() + keepOld, chunk.data(), chunk.size());
        }
        m_readPos = 0U;
        return true;
    }

    m_pending.resize(currentSize + chunk.size());
    std::memcpy(m_pending.data() + currentSize, chunk.data(), chunk.size());
    return false;
}

bool SpectrumFrameParser::nextFrame(float retainFactor, int asciiMaxRange) noexcept
{
    if (asciiMaxRange <= 0) {
        return false;
    }

    while (m_readPos < m_pending.size()) {
        const char* const start = m_pending.data() + m_readPos;
        const std::size_t remaining = m_pending.size() - m_readPos;
        const void* const found = std::memchr(start, '\n', remaining);
        if (!found) {
            compactPending();
            return false;
        }

        const std::size_t lineLen = static_cast<std::size_t>(static_cast<const char*>(found) - start);
        const std::string_view line(start, lineLen);
        m_readPos += lineLen + 1U;

        const std::size_t count = parseAsciiLine(line, std::span<float>(m_rawBars), asciiMaxRange);
        if (count > 0U) {
            (void)applyFrame(std::span<const float>(m_rawBars.data(), count), retainFactor);
            if (m_readPos == m_pending.size()) {
                m_pending.clear();
                m_readPos = 0U;
            }
            return true;
        }
    }

    m_pending.clear();
    m_readPos = 0U;
    return false;
}

std::span<const float> SpectrumFrameParser::applyFrame(std::span<const float> rawBars, float retainFactor) noexcept
{
    if (rawBars.empty()) {
        return smoothedSpectrum();
    }

    const std::size_t count = std::min(rawBars.size(), kMaxBars);
    const float retain = std::isfinite(retainFactor)
        ? std::clamp(retainFactor, 0.0f, static_cast<float>(Defaults::MaxExtraSmoothing))
        : 0.0f;

    if (retain > 0.0f && m_barCount == count) {
        const float alpha = 1.0f - retain;
        for (std::size_t i = 0; i < count; ++i) {
            const float sample = sanitizeBar(rawBars[i]);
            m_smoothedBars[i] = alpha * sample + retain * m_smoothedBars[i];
        }
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            m_smoothedBars[i] = sanitizeBar(rawBars[i]);
        }
        m_barCount = count;
    }

    return smoothedSpectrum();
}

void SpectrumFrameParser::reset() noexcept
{
    m_pending.clear();
    m_readPos = 0U;
    m_barCount = 0U;
}

void SpectrumFrameParser::reserveBuffer(std::size_t bytes)
{
    m_pending.reserve(std::min(bytes, kMaxBufferBytes));
}

void SpectrumFrameParser::compactPending() noexcept
{
    if (m_readPos == 0U) {
        return;
    }
    const std::size_t remaining = m_pending.size() - m_readPos;
    if (remaining > 0U) {
        std::memmove(m_pending.data(), m_pending.data() + m_readPos, remaining);
    }
    m_pending.resize(remaining);
    m_readPos = 0U;
}

} // namespace PhosphorAudio
