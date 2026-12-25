#include <lib/fpscounter.h>

#include <algorithm>

namespace nfs
{

bool FpsCounter::frame(std::uint64_t now)
{
    constexpr std::uint64_t kSecond = 1000000000;
    if (m_frames < 0)
    {
        m_from = now;
        m_frames = 0;
        return false;
    }
    ++m_frames;
    const std::uint64_t span = now - m_from;
    if (span < kSecond)
        return false;
    const int fps = int(std::min<std::uint64_t>((std::uint64_t(m_frames) * kSecond + span / 2) / span, 999));
    m_from = now;
    m_frames = 0;
    if (fps == m_shown)
        return false;
    m_shown = fps;
    return true;
}

void drawFpsPlate(int fps, std::uint8_t (&rgba)[kFpsPlateBytes])
{
    constexpr int kDigitWidth = 5, kDigitHeight = 7;
    // A row of a digit is five bits, the left one highest.
    static constexpr std::uint8_t digits[10][kDigitHeight] = {
        { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E },
        { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },
        { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F },
        { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E },
        { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 },
        { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },
        { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E },
        { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
        { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E },
        { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },
    };
    for (int i = 0; i < kFpsPlateBytes; i += 4)
    {
        rgba[i] = rgba[i + 1] = rgba[i + 2] = 16;
        rgba[i + 3] = 255;
    }
    fps = std::clamp(fps, 0, 999);
    const int count = fps > 99 ? 3 : fps > 9 ? 2 : 1;
    int left = (kFpsPlateWidth + count * (kDigitWidth + 1) - 1) / 2 - kDigitWidth;  // the last digit's
    for (int i = 0; i < count; ++i, fps /= 10, left -= kDigitWidth + 1)
        for (int y = 0; y < kDigitHeight; ++y)
            for (int x = 0; x < kDigitWidth; ++x)
                if (digits[fps % 10][y] & (0x10 >> x))
                {
                    std::uint8_t* const pixel = rgba + ((y + 1) * kFpsPlateWidth + left + x) * 4;
                    pixel[0] = pixel[1] = pixel[2] = 235;
                }
}

}
