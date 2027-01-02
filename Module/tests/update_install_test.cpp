#include "core/update/update_install.hpp"

#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace
{
void WriteBytes(gzFile gz, const void* data, size_t size)
{
    if (size > 0 && gzwrite(gz, data, static_cast<unsigned int>(size)) != static_cast<int>(size))
        std::abort();
}

std::string Octal(size_t value, size_t width)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%0*lo", static_cast<int>(width - 1), static_cast<unsigned long>(value));
    return std::string(buffer) + '\0';
}

void WriteTarEntry(gzFile gz, const std::string& name, const std::string& content, char type = '0')
{
    std::vector<unsigned char> header(512, 0);
    std::memcpy(header.data(), name.data(), std::min<size_t>(name.size(), 99));
    const std::string mode = Octal(0644, 8);
    const std::string size = Octal(content.size(), 12);
    std::memcpy(header.data() + 100, mode.data(), 8);
    std::memcpy(header.data() + 124, size.data(), 12);
    header[156] = static_cast<unsigned char>(type);
    std::memcpy(header.data() + 257, "ustar", 5);
    unsigned int checksum = 0;
    for (unsigned char byte : header)
        checksum += byte;
    char checksumText[8];
    std::snprintf(checksumText, sizeof(checksumText), "%06o", checksum);
    std::memcpy(header.data() + 148, checksumText, 6);
    WriteBytes(gz, header.data(), header.size());
    if (!content.empty())
    {
        WriteBytes(gz, content.data(), content.size());
        const size_t pad = (512 - (content.size() % 512)) % 512;
        std::string zeros(pad, '\0');
        WriteBytes(gz, zeros.data(), zeros.size());
    }
}

void WriteTarEnd(gzFile gz)
{
    std::string zeros(1024, '\0');
    WriteBytes(gz, zeros.data(), zeros.size());
}

std::string ReadFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
} // namespace

int main()
{
    if (UpdateInstall::Sha256Hex("abc", 3) !=
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
        return 1;
    if (UpdateInstall::Sha256Hex("", 0) !=
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
        return 2;

    char temp[] = "/tmp/kittenware-update-test-XXXXXX";
    if (!mkdtemp(temp))
        return 3;
    const fs::path root = temp;
    const fs::path archive = root / "update.tar.gz";
    {
        gzFile gz = gzopen(archive.c_str(), "wb");
        if (!gz)
            return 4;
        WriteTarEntry(gz, "kittenware-test/libroblox_module.so", "module-bytes");
        WriteTarEntry(gz, "kittenware-test/kittenware-ui", "ui-bytes");
        WriteTarEntry(gz, "kittenware-test/LICENSE", "license-bytes");
        WriteTarEntry(gz, "kittenware-test/assets/icon.png", "ignored");
        WriteTarEnd(gz);
        if (gzclose(gz) != Z_OK)
            return 5;
    }

    std::string error;
    const fs::path stage = root / "stage";
    std::vector<std::string> extracted;
    if (!UpdateInstall::ExtractArchive(archive.string(), stage.string(), extracted, error))
    {
        std::fprintf(stderr, "extract failed: %s\n", error.c_str());
        return 6;
    }
    if (extracted.size() != 3)
    {
        std::fprintf(stderr, "unexpected extracted count: %zu\n", extracted.size());
        return 7;
    }
    if (ReadFile(stage / "libroblox_module.so") != "module-bytes")
        return 8;
    if (fs::exists(stage / "assets" / "icon.png"))
        return 9;

    std::string hash;
    if (!UpdateInstall::Sha256File(archive.string(), hash, error) || hash.size() != 64)
        return 10;

    const fs::path install = root / "install";
    fs::create_directories(install);
    if (!UpdateInstall::InstallFiles(stage.string(), install.string(), extracted, error))
    {
        std::fprintf(stderr, "install failed: %s\n", error.c_str());
        return 11;
    }
    if (ReadFile(install / "kittenware-ui") != "ui-bytes")
        return 12;
    struct stat st{};
    if (stat((install / "kittenware-ui").c_str(), &st) != 0 || (st.st_mode & 0777) != 0755)
        return 13;
    if (stat((install / "LICENSE").c_str(), &st) != 0 || (st.st_mode & 0777) != 0644)
        return 14;

    const fs::path evilArchive = root / "evil.tar.gz";
    {
        gzFile gz = gzopen(evilArchive.c_str(), "wb");
        WriteTarEntry(gz, "../escape", "nope");
        WriteTarEnd(gz);
        gzclose(gz);
    }
    std::vector<std::string> evilExtracted;
    error.clear();
    if (UpdateInstall::ExtractArchive(evilArchive.string(), (root / "evil-stage").string(), evilExtracted, error))
        return 15;
    if (fs::exists(root / "escape"))
        return 16;

    std::error_code ec;
    fs::remove_all(root, ec);
    return 0;
}
