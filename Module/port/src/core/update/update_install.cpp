#include "core/update/update_install.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace UpdateInstall
{
namespace
{
namespace fs = std::filesystem;

constexpr uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t Rotr(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

class Sha256
{
  public:
    void Update(const void* data, size_t size)
    {
        const auto* bytes = static_cast<const unsigned char*>(data);
        length_ += size;
        while (size > 0)
        {
            const size_t take = std::min(size, sizeof(buffer_) - buffer_len_);
            std::memcpy(buffer_ + buffer_len_, bytes, take);
            buffer_len_ += take;
            bytes += take;
            size -= take;
            if (buffer_len_ == 64)
            {
                Transform(buffer_);
                buffer_len_ = 0;
            }
        }
    }

    std::string HexFinal()
    {
        const uint64_t bit_length = length_ * 8;
        const unsigned char pad_one = 0x80;
        Update(&pad_one, 1);
        const unsigned char zero = 0;
        while (buffer_len_ != 56)
            Update(&zero, 1);
        unsigned char length_bytes[8];
        for (int i = 0; i < 8; ++i)
            length_bytes[i] = static_cast<unsigned char>(bit_length >> ((7 - i) * 8));
        Update(length_bytes, sizeof(length_bytes));
        static const char* kHex = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (int i = 0; i < 8; ++i)
        {
            for (int shift = 28; shift >= 0; shift -= 4)
                out.push_back(kHex[(state_[i] >> shift) & 0xF]);
        }
        return out;
    }

  private:
    void Transform(const unsigned char* block)
    {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
        {
            w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
                   (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i)
        {
            const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i)
        {
            const uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
            const uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    uint32_t state_[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                          0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint64_t length_ = 0;
    unsigned char buffer_[64]{};
    size_t buffer_len_ = 0;
};

bool ReadGzExact(gzFile gz, void* out, size_t size)
{
    auto* ptr = static_cast<unsigned char*>(out);
    size_t done = 0;
    while (done < size)
    {
        const int got = gzread(gz, ptr + done, static_cast<unsigned int>(size - done));
        if (got <= 0)
            return false;
        done += static_cast<size_t>(got);
    }
    return true;
}

bool SkipGz(gzFile gz, size_t size)
{
    unsigned char buffer[4096];
    while (size > 0)
    {
        const size_t chunk = std::min(size, sizeof(buffer));
        if (!ReadGzExact(gz, buffer, chunk))
            return false;
        size -= chunk;
    }
    return true;
}

size_t Align512(size_t size)
{
    return (size + 511) & ~size_t(511);
}

bool ParseOctal(const char* field, size_t length, size_t& value)
{
    value = 0;
    size_t index = 0;
    while (index < length && (field[index] == ' ' || field[index] == '\0'))
        ++index;
    if (index < length && (static_cast<unsigned char>(field[index]) & 0x80))
        return false;
    bool found = false;
    for (; index < length; ++index)
    {
        const char c = field[index];
        if (c == '\0' || c == ' ')
            break;
        if (c < '0' || c > '7')
            return false;
        found = true;
        if (value > (SIZE_MAX - 7) / 8)
            return false;
        value = value * 8 + static_cast<size_t>(c - '0');
    }
    return found || value == 0;
}

std::string HeaderString(const char* data, size_t length)
{
    size_t size = 0;
    while (size < length && data[size] != '\0')
        ++size;
    return std::string(data, size);
}

bool AllowedFile(const std::string& name)
{
    for (const auto& allowed : RuntimeFiles())
    {
        if (name == allowed)
            return true;
    }
    return false;
}

bool SafeRelativePath(const std::string& path, std::string& relative, std::string& error)
{
    if (path.empty() || path.front() == '/')
    {
        error = "archive contains an absolute path";
        return false;
    }
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= path.size())
    {
        const size_t slash = path.find('/', start);
        const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..")
        {
            error = "archive contains a path traversal entry";
            return false;
        }
        if (!part.empty() && part != ".")
            parts.push_back(part);
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    if (parts.size() < 2)
        return true;
    relative = parts[1];
    return true;
}

bool WriteFileFromGz(gzFile gz, const std::string& path, size_t size, std::string& error)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        error = "could not create update file " + path + ": " + std::strerror(errno);
        return false;
    }
    unsigned char buffer[65536];
    size_t remaining = size;
    while (remaining > 0)
    {
        const size_t chunk = std::min(remaining, sizeof(buffer));
        if (!ReadGzExact(gz, buffer, chunk))
        {
            ::close(fd);
            error = "archive is truncated";
            return false;
        }
        size_t written = 0;
        while (written < chunk)
        {
            const ssize_t n = ::write(fd, buffer + written, chunk - written);
            if (n > 0)
            {
                written += static_cast<size_t>(n);
            }
            else if (n < 0 && errno == EINTR)
            {
                continue;
            }
            else
            {
                const std::string message = std::strerror(errno);
                ::close(fd);
                error = "could not write update file " + path + ": " + message;
                return false;
            }
        }
        remaining -= chunk;
    }
    if (::close(fd) != 0)
    {
        error = "could not close update file " + path + ": " + std::strerror(errno);
        return false;
    }
    return true;
}
} // namespace

const std::vector<std::string>& RuntimeFiles()
{
    static const std::vector<std::string> files = {
        "libroblox_module.so", "kittenware-ui", "kittenware-mcp", "decompiler-linux",
        "Tovek-LICENSE.txt", "LICENSE", "THIRD_PARTY_NOTICES.md"};
    return files;
}

std::string Sha256Hex(const void* data, size_t size)
{
    Sha256 hash;
    hash.Update(data, size);
    return hash.HexFinal();
}

bool Sha256File(const std::string& path, std::string& hex, std::string& error)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        error = "could not open update archive: " + std::string(std::strerror(errno));
        return false;
    }
    Sha256 hash;
    unsigned char buffer[65536];
    while (true)
    {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n > 0)
        {
            hash.Update(buffer, static_cast<size_t>(n));
            continue;
        }
        if (n == 0)
            break;
        if (errno == EINTR)
            continue;
        const std::string message = std::strerror(errno);
        ::close(fd);
        error = "could not read update archive: " + message;
        return false;
    }
    ::close(fd);
    hex = hash.HexFinal();
    return true;
}

bool ExtractArchive(const std::string& archivePath, const std::string& stageDir,
                    std::vector<std::string>& extracted, std::string& error)
{
    extracted.clear();
    std::error_code ec;
    fs::create_directories(stageDir, ec);
    if (ec)
    {
        error = "could not create update staging directory: " + ec.message();
        return false;
    }
    ::chmod(stageDir.c_str(), 0700);

    gzFile gz = gzopen(archivePath.c_str(), "rb");
    if (!gz)
    {
        error = "could not open update archive";
        return false;
    }
    std::string pendingLongName;
    constexpr size_t kMaxFileSize = 128u * 1024u * 1024u;
    while (true)
    {
        unsigned char header[512];
        const int got = gzread(gz, header, sizeof(header));
        if (got == 0)
            break;
        if (got != static_cast<int>(sizeof(header)))
        {
            gzclose(gz);
            error = "update archive is truncated";
            return false;
        }
        bool empty = true;
        for (unsigned char c : header)
        {
            if (c != 0)
            {
                empty = false;
                break;
            }
        }
        if (empty)
            break;

        const char* headerChars = reinterpret_cast<const char*>(header);
        std::string name = HeaderString(headerChars, 100);
        const std::string prefix = HeaderString(headerChars + 345, 155);
        if (!prefix.empty())
            name = prefix + "/" + name;
        size_t size = 0;
        if (!ParseOctal(headerChars + 124, 12, size))
        {
            gzclose(gz);
            error = "update archive has an invalid entry size";
            return false;
        }
        const char type = headerChars[156];
        const size_t padded = Align512(size);

        if (type == 'L')
        {
            if (size > 4096)
            {
                gzclose(gz);
                error = "update archive has an invalid long name";
                return false;
            }
            pendingLongName.assign(size, '\0');
            if (!ReadGzExact(gz, pendingLongName.data(), size) || !SkipGz(gz, padded - size))
            {
                gzclose(gz);
                error = "update archive is truncated";
                return false;
            }
            continue;
        }
        if (type == 'x' || type == 'g')
        {
            if (!SkipGz(gz, padded))
            {
                gzclose(gz);
                error = "update archive is truncated";
                return false;
            }
            continue;
        }
        if (!pendingLongName.empty())
        {
            name = pendingLongName;
            pendingLongName.clear();
        }
        std::string relative;
        if (!SafeRelativePath(name, relative, error))
        {
            gzclose(gz);
            return false;
        }
        const bool wanted = !relative.empty() && AllowedFile(relative);
        if (wanted && (type == '0' || type == '\0'))
        {
            if (size > kMaxFileSize)
            {
                gzclose(gz);
                error = "update archive contains an oversized file";
                return false;
            }
            const fs::path target = fs::path(stageDir) / relative;
            if (fs::exists(target, ec) && !ec)
            {
                gzclose(gz);
                error = "update archive contains duplicate files";
                return false;
            }
            if (!WriteFileFromGz(gz, target.string(), size, error) || !SkipGz(gz, padded - size))
            {
                if (error.empty())
                    error = "update archive is truncated";
                gzclose(gz);
                return false;
            }
            extracted.push_back(relative);
        }
        else
        {
            if (!SkipGz(gz, padded))
            {
                gzclose(gz);
                error = "update archive is truncated";
                return false;
            }
        }
    }
    const int closeStatus = gzclose(gz);
    if (closeStatus != Z_OK && error.empty())
        error = "update archive could not be closed";
    if (extracted.empty())
    {
        if (error.empty())
            error = "update archive contains no runtime files";
        return false;
    }
    return error.empty();
}

bool InstallFiles(const std::string& stageDir, const std::string& installDir,
                  const std::vector<std::string>& files, std::string& error)
{
    std::error_code ec;
    fs::create_directories(installDir, ec);
    if (ec)
    {
        error = "could not create install directory: " + ec.message();
        return false;
    }
    for (const auto& name : files)
    {
        if (!AllowedFile(name))
        {
            error = "refusing to install unknown file: " + name;
            return false;
        }
        const fs::path staged = fs::path(stageDir) / name;
        const fs::path destination = fs::path(installDir) / name;
        const int source = ::open(staged.c_str(), O_RDONLY | O_CLOEXEC);
        if (source < 0)
        {
            error = "missing staged update file " + name;
            return false;
        }
        std::string tempTemplate = (fs::path(installDir) / (".kittenware-update-" + name + "-XXXXXX")).string();
        std::vector<char> tempPath(tempTemplate.begin(), tempTemplate.end());
        tempPath.push_back('\0');
        const int tempFd = ::mkstemp(tempPath.data());
        if (tempFd < 0)
        {
            const std::string message = std::strerror(errno);
            ::close(source);
            error = "could not create temporary file in install directory: " + message;
            return false;
        }
        const mode_t mode = (name == "LICENSE" || name == "THIRD_PARTY_NOTICES.md" || name == "Tovek-LICENSE.txt")
                                ? 0644
                                : 0755;
        ::fchmod(tempFd, mode);
        unsigned char buffer[65536];
        bool ok = true;
        while (true)
        {
            const ssize_t n = ::read(source, buffer, sizeof(buffer));
            if (n > 0)
            {
                size_t written = 0;
                while (written < static_cast<size_t>(n))
                {
                    const ssize_t w = ::write(tempFd, buffer + written, static_cast<size_t>(n) - written);
                    if (w > 0)
                    {
                        written += static_cast<size_t>(w);
                    }
                    else if (w < 0 && errno == EINTR)
                    {
                        continue;
                    }
                    else
                    {
                        error = "could not write update file " + name + ": " + std::strerror(errno);
                        ok = false;
                        break;
                    }
                }
                if (!ok)
                    break;
                continue;
            }
            if (n == 0)
                break;
            if (errno == EINTR)
                continue;
            error = "could not read staged update file " + name + ": " + std::strerror(errno);
            ok = false;
            break;
        }
        ::close(source);
        if (ok && ::fsync(tempFd) != 0)
        {
            error = "could not flush update file " + name + ": " + std::strerror(errno);
            ok = false;
        }
        if (::close(tempFd) != 0 && ok)
        {
            error = "could not close update file " + name + ": " + std::strerror(errno);
            ok = false;
        }
        if (!ok)
        {
            ::unlink(tempPath.data());
            return false;
        }
        if (::rename(tempPath.data(), destination.c_str()) != 0)
        {
            error = "could not install update file " + name + ": " + std::strerror(errno);
            ::unlink(tempPath.data());
            return false;
        }
    }
    return true;
}
} // namespace UpdateInstall
