// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A program that answers --gtest_list_tests as a GoogleTest program does. Each
// case checks the environment that phosphor_gtest_discover_tests() gives it:
// a HOME and an XDG sandbox of the test's own name, which exist, an appearance
// socket in that sandbox, the ENVIRONMENT of the caller, and an XDG_DATA_DIRS of
// the sandbox. With --check <name>, it checks the same for the test <name> of a
// target or a command.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>

namespace {

bool isDirectory(const std::string& path)
{
    struct stat info{};
    return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool endsWith(const std::string& text, const std::string& end)
{
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// Fails when <variable> does not end with <end> or is not a directory.
bool checkDirectory(const char* variable, const std::string& end)
{
    const char* value = std::getenv(variable);
    if (!value || !endsWith(value, end) || !isDirectory(value)) {
        std::fprintf(stderr, "%s is %s, not an existing folder that ends with %s\n", variable, value ? value : "unset",
                     end.c_str());
        return false;
    }
    return true;
}

// XDG_DATA_DIRS: the folder <expected> first, when the test names one with
// --data-dir, then only the system data folders of the sandbox of <name>. These
// hold the vulkan folder of the configure's system data folder (a link), and not
// its other data (installed/).
bool checkDataDirs(const std::string& name, const std::string& expected)
{
    const char* value = std::getenv("XDG_DATA_DIRS");
    if (!value || !*value) {
        std::fputs("XDG_DATA_DIRS is not set\n", stderr);
        return false;
    }
    std::string rest = value;
    bool first = true;
    bool vulkan = false;
    while (true) {
        const std::size_t colon = rest.find(':');
        const std::string entry = rest.substr(0, colon);
        if (first && !expected.empty()) {
            if (entry != expected) {
                std::fprintf(stderr, "XDG_DATA_DIRS is %s, not %s first\n", value, expected.c_str());
                return false;
            }
        } else if (!contains(entry, name + "/system-") || !isDirectory(entry)) {
            std::fprintf(stderr, "XDG_DATA_DIRS has %s, which is not a system data folder of the sandbox\n",
                         entry.c_str());
            return false;
        } else {
            vulkan = vulkan || isDirectory(entry + "/vulkan/icd.d");
            if (isDirectory(entry + "/installed")) {
                std::fprintf(stderr, "%s has the installed data\n", entry.c_str());
                return false;
            }
        }
        first = false;
        if (colon == std::string::npos) {
            break;
        }
        rest = rest.substr(colon + 1);
    }
    if (!vulkan) {
        std::fprintf(stderr, "XDG_DATA_DIRS (%s) has no vulkan folder\n", value);
        return false;
    }
    return true;
}

// The variable names the file beside the config directory of the sandbox, and
// the file does not exist.
bool checkSocket(const char* variable, const char* file)
{
    const char* socket = std::getenv(variable);
    const std::string config = std::getenv("XDG_CONFIG_HOME");
    const std::string expected = config.substr(0, config.size() - std::strlen("config")) + file;
    struct stat info{};
    if (!socket || expected != socket || stat(socket, &info) == 0) {
        std::fprintf(stderr, "%s is %s, not the absent %s\n", variable, socket ? socket : "unset", expected.c_str());
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    std::string filter;
    std::string dataDir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--gtest_list_tests") == 0) {
            std::puts("Isolation.\n  OwnHome\n  OwnSandbox");
            return 0;
        }
        if (std::strncmp(argv[i], "--gtest_filter=", 15) == 0) {
            filter = argv[i] + 15;
        }
        if (std::strcmp(argv[i], "--check") == 0 && i + 1 < argc) {
            filter = argv[++i];
        }
        if (std::strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
            dataDir = argv[++i];
        }
    }
    if (filter.empty()) {
        std::fputs("No --gtest_filter or --check\n", stderr);
        return 1;
    }
    // The prefix of the second target is part of the test name, not of the
    // filter, so either name can end the paths.
    const char* kept = std::getenv("PHOSPHOR_KEPT");
    if (!kept || std::strcmp(kept, "1") != 0) {
        std::fputs("The ENVIRONMENT of the caller is missing\n", stderr);
        return 1;
    }
    if (!checkDirectory("HOME", filter) || !checkDirectory("XDG_CONFIG_HOME", filter + "/config")
        || !checkDirectory("XDG_DATA_HOME", filter + "/data") || !checkDirectory("XDG_STATE_HOME", filter + "/state")
        || !checkDirectory("XDG_CACHE_HOME", filter + "/cache") || !checkDataDirs(filter, dataDir)) {
        return 1;
    }
    // No test reaches a program of the running session: each socket is a path
    // of the sandbox, where nothing listens. The third is from
    // SOCKET_VARIABLES.
    if (!checkSocket("PHOSPHOR_APPEARANCE_SOCKET", "phosphor-appearance.sock")
        || !checkSocket("PHOSPHOR_PLACEMENT_SOCKET", "phosphor-placement.sock")
        || !checkSocket("EXAMPLE_HOST_SOCKET", "example-host.sock")) {
        return 1;
    }
    std::printf("[       OK ] %s\n", filter.c_str());
    return 0;
}
