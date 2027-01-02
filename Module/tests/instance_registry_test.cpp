#include "port/instance_registry.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace kw::port::instance_registry;

static bool Check(bool condition, const char* message)
{
    if (!condition)
        std::cerr << "instance_registry_test: " << message << '\n';
    return condition;
}

int main()
{
    char tempTemplate[] = "/tmp/kittenware-registry-test-XXXXXX";
    char* tempDir = ::mkdtemp(tempTemplate);
    if (!tempDir)
        return 1;
    const std::string root = tempDir;
    ::setenv("KITTENWARE_DATA_DIR", root.c_str(), 1);
    bool ok = true;
    const uint64_t now = NowMs();

    Instance first;
    first.id = "abc123";
    first.uiSocket = UiSocketPath(root, first.id);
    first.token = std::string(32, 'a');
    first.version = "test";
    first.username = "alice";
    first.jobId = "job";
    first.profileId = "p-test";
    first.profileHome = "/tmp/p-test";
    first.pid = 12;
    first.hostPid = 99;
    first.port = 4321;
    first.placeId = 1234567890123ull;
    first.createdMs = now - 1000;
    first.lastSeenMs = now;
    ok &= Check(Write(root, first), "write first");

    struct stat st{};
    ok &= Check(::stat(InstancesDir(root).c_str(), &st) == 0 && (st.st_mode & 0777) == 0700, "instances dir mode");
    ok &= Check(::stat(RecordPath(root, first.id).c_str(), &st) == 0 && (st.st_mode & 0777) == 0600, "record mode");

    Instance second = first;
    second.id = "def456";
    second.uiSocket = UiSocketPath(root, second.id);
    second.username = "bob";
    second.placeId = 0;
    second.createdMs = now;
    ok &= Check(Write(root, second), "write second");

    const auto live = List(root, 10000);
    ok &= Check(live.size() == 2, "list size");
    if (live.size() == 2)
    {
        ok &= Check(live[0].id == "def456", "newest first");
        ok &= Check(live[1].placeId == first.placeId && live[1].username == "alice" &&
                        live[1].hostPid == first.hostPid && live[1].profileId == "p-test" &&
                        live[1].profileHome == "/tmp/p-test", "round trip fields");
        ok &= Check(DisplayLabel(live[1]).find("alice") != std::string::npos, "display label username");
        ok &= Check(DisplayLabel(live[1]).find("PID 99") != std::string::npos, "display label host pid");
    }

    Instance stale = first;
    stale.id = "stale1";
    stale.lastSeenMs = now - 20000;
    ok &= Check(Write(root, stale), "write stale");
    auto filtered = List(root, 10000);
    ok &= Check(filtered.size() == 2, "stale filtered");
    ok &= Check(List(root, 0).size() == 3, "unfiltered list");

    Instance invalid;
    invalid.id = "../escape";
    ok &= Check(!Write(root, invalid), "invalid id rejected");
    ok &= Check(!ValidId("has space") && ValidId("abc-123_X"), "valid id rules");

    const fs::path bad = InstancesDir(root) / "bad.json";
    {
        std::ofstream out(bad);
        out << "not json";
    }
    ok &= Check(!ReadFile(bad, invalid), "malformed json ignored");

    Remove(root, first.id);
    ok &= Check(!fs::exists(RecordPath(root, first.id)), "remove record");
    ok &= Check(::unlink(bad.c_str()) == 0, "cleanup malformed");

    fs::remove_all(root);
    if (!ok)
        return 1;
    std::cout << "instance registry ok\n";
    return 0;
}
