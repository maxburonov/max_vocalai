#include "maxdsp/vocal/WavIO.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace maxdsp::vocal
{
    namespace
    {
        template <typename T> void put (std::ofstream& o, T v) { o.write (reinterpret_cast<const char*> (&v), sizeof (T)); }
        uint32_t u32 (const unsigned char* p) { return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24); }
        uint16_t u16 (const unsigned char* p) { return (uint16_t) (p[0] | (p[1] << 8)); }
        bool fail (std::string* e, const char* m) { if (e != nullptr) *e = m; return false; }
    }

    bool readWav (const std::string& path, Signal& out, int channel, std::string* error)
    {
        std::ifstream f (path, std::ios::binary);
        if (! f) return fail (error, "cannot open the file");
        std::vector<unsigned char> d ((std::istreambuf_iterator<char> (f)), {});
        if (d.size() < 12 || std::memcmp (d.data(), "RIFF", 4) != 0 || std::memcmp (d.data() + 8, "WAVE", 4) != 0)
            return fail (error, "not a WAV file");
        int fmt = 0, chans = 0, bits = 0; double rate = 0; const unsigned char* data = nullptr; size_t dataLen = 0;
        for (size_t p = 12; p + 8 <= d.size();)
        {
            const auto len = (size_t) u32 (d.data() + p + 4);
            const auto* body = d.data() + p + 8;
            if (p + 8 + len > d.size()) { if (std::memcmp (d.data() + p, "data", 4) == 0) { data = body; dataLen = d.size() - p - 8; } break; }
            if (std::memcmp (d.data() + p, "fmt ", 4) == 0 && len >= 16)
            {
                fmt = u16 (body); chans = u16 (body + 2); rate = u32 (body + 4); bits = u16 (body + 14);
                if (fmt == 0xFFFE && len >= 26) fmt = u16 (body + 24);        // WAVE_FORMAT_EXTENSIBLE: the sub-format
            }
            else if (std::memcmp (d.data() + p, "data", 4) == 0) { data = body; dataLen = len; }
            p += 8 + len + (len & 1);
        }
        if (data == nullptr || chans <= 0 || rate <= 0) return fail (error, "no audio in the file");
        if (! ((fmt == 1 && (bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && bits == 32))) return fail (error, "unsupported sample format");
        const int bps = bits / 8;
        const size_t frames = dataLen / (size_t) (bps * chans);
        out.sampleRate = rate;
        out.samples.assign (frames, 0.0f);
        auto sampleAt = [&] (size_t i, int c) -> float
        {
            const auto* s = data + (i * (size_t) chans + (size_t) c) * (size_t) bps;
            if (fmt == 3) { float v; std::memcpy (&v, s, 4); return v; }
            if (bits == 16) return (float) (int16_t) u16 (s) / 32768.0f;
            if (bits == 24) { int32_t v = (int32_t) ((uint32_t) s[0] << 8 | (uint32_t) s[1] << 16 | (uint32_t) s[2] << 24) >> 8; return (float) v / 8388608.0f; }
            return (float) ((double) (int32_t) u32 (s) / 2147483648.0);
        };
        for (size_t i = 0; i < frames; ++i)
        {
            if (channel >= 0 && channel < chans) out.samples[i] = sampleAt (i, channel);
            else { float sum = 0; for (int c = 0; c < chans; ++c) sum += sampleAt (i, c); out.samples[i] = sum / (float) chans; }
        }
        return true;
    }

    int wavChannelCount (const std::string& path)
    {
        std::ifstream f (path, std::ios::binary);
        unsigned char h[12];
        if (! f || ! f.read ((char*) h, 12) || std::memcmp (h, "RIFF", 4) != 0 || std::memcmp (h + 8, "WAVE", 4) != 0) return 0;
        unsigned char c[8];
        while (f.read ((char*) c, 8))
        {
            const auto len = (std::streamoff) u32 (c + 4);
            if (std::memcmp (c, "fmt ", 4) == 0 && len >= 16)
            {
                unsigned char b[16];
                if (! f.read ((char*) b, 16)) return 0;
                return (int) u16 (b + 2);
            }
            f.seekg (len + (len & 1), std::ios::cur);
        }
        return 0;
    }

    bool writeWav (const std::string& path, const Signal& in, int bits)
    {
        std::ofstream o (path, std::ios::binary);
        if (! o) return false;
        const bool isFloat = bits == 32;
        if (! isFloat) bits = 16;
        const uint32_t bps = (uint32_t) bits / 8, dataLen = (uint32_t) (in.samples.size() * bps);
        o.write ("RIFF", 4); put<uint32_t> (o, 36 + dataLen); o.write ("WAVEfmt ", 8);
        put<uint32_t> (o, 16); put<uint16_t> (o, isFloat ? 3 : 1); put<uint16_t> (o, 1);
        put<uint32_t> (o, (uint32_t) in.sampleRate); put<uint32_t> (o, (uint32_t) in.sampleRate * bps);
        put<uint16_t> (o, (uint16_t) bps); put<uint16_t> (o, (uint16_t) bits);
        o.write ("data", 4); put<uint32_t> (o, dataLen);
        for (auto s : in.samples)
        {
            if (isFloat) put<float> (o, s);
            else put<int16_t> (o, (int16_t) std::lround (std::fmax (-1.0f, std::fmin (1.0f, s)) * 32767.0f));
        }
        return (bool) o;
    }

    bool writeWavChannels (const std::string& path, const std::vector<Signal>& channels, int bits)
    {
        if (channels.empty() || channels.size() > 8) return false;
        const size_t n = channels[0].samples.size();
        for (auto& c : channels) if (c.samples.size() != n) return false;
        std::ofstream o (path, std::ios::binary);
        if (! o) return false;
        const bool isFloat = bits == 32;
        if (! isFloat && bits != 24) bits = 16;
        const uint16_t nch = (uint16_t) channels.size();
        const uint32_t bps = (uint32_t) bits / 8, rate = (uint32_t) channels[0].sampleRate, dataLen = (uint32_t) (n * nch * bps);
        o.write ("RIFF", 4); put<uint32_t> (o, 36 + dataLen); o.write ("WAVEfmt ", 8);
        put<uint32_t> (o, 16); put<uint16_t> (o, isFloat ? 3 : 1); put<uint16_t> (o, nch);
        put<uint32_t> (o, rate); put<uint32_t> (o, rate * nch * bps);
        put<uint16_t> (o, (uint16_t) (nch * bps)); put<uint16_t> (o, (uint16_t) bits);
        o.write ("data", 4); put<uint32_t> (o, dataLen);
        for (size_t i = 0; i < n; ++i)
            for (auto& c : channels)
            {
                const float x = std::fmax (-1.0f, std::fmin (1.0f, c.samples[i]));
                if (isFloat) put<float> (o, c.samples[i]);
                else if (bits == 24)
                {
                    const int32_t v = (int32_t) std::lround ((double) x * 8388607.0);
                    const unsigned char b[3] = { (unsigned char) (v & 0xFF), (unsigned char) ((v >> 8) & 0xFF), (unsigned char) ((v >> 16) & 0xFF) };
                    o.write (reinterpret_cast<const char*> (b), 3);
                }
                else put<int16_t> (o, (int16_t) std::lround (x * 32767.0f));
            }
        return (bool) o;
    }

    bool patchWavChannels (const std::string& path, const std::vector<Signal>& channels, size_t s0, size_t s1)
    {
        if (channels.empty() || channels.size() > 8) return false;
        const size_t n = channels[0].samples.size(), nch = channels.size();
        for (auto& c : channels) if (c.samples.size() != n) return false;
        s1 = std::min (s1, n);
        if (s0 >= s1) return true;
        std::fstream f (path, std::ios::binary | std::ios::in | std::ios::out);
        if (! f) return false;
        char hd[44];
        if (! f.read (hd, 44)) return false;
        uint16_t fmt = 0, ch = 0, bits = 0; uint32_t len = 0;
        std::memcpy (&fmt, hd + 20, 2); std::memcpy (&ch, hd + 22, 2); std::memcpy (&bits, hd + 34, 2); std::memcpy (&len, hd + 40, 4);
        if (std::memcmp (hd, "RIFF", 4) != 0 || std::memcmp (hd + 36, "data", 4) != 0 || fmt != 1 || ch != nch || bits != 24 || len != n * nch * 3) return false;
        std::vector<unsigned char> buf ((s1 - s0) * nch * 3);
        size_t q = 0;
        for (size_t i = s0; i < s1; ++i)
            for (auto& c : channels)
            {
                const float x = std::fmax (-1.0f, std::fmin (1.0f, c.samples[i]));
                const int32_t v = (int32_t) std::lround ((double) x * 8388607.0);
                buf[q++] = (unsigned char) (v & 0xFF); buf[q++] = (unsigned char) ((v >> 8) & 0xFF); buf[q++] = (unsigned char) ((v >> 16) & 0xFF);
            }
        f.seekp ((std::streamoff) (44 + s0 * nch * 3));
        f.write (reinterpret_cast<const char*> (buf.data()), (std::streamsize) buf.size());
        return (bool) f;
    }
}
