// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A program that answers --gtest_list_tests as a GoogleTest program does. Each
// case checks the environment that phosphor_gtest_discover_tests() gives it:
// a HOME and an XDG sandbox of the test's own name, which exist, an appearance
// socket in that sandbox, and the ENVIRONMENT of the caller.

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

} // namespace

int main(int argc, char** argv)
{
    std::string filter;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--gtest_list_tests") == 0) {
            std::puts("Isolation.\n  OwnHome\n  OwnSandbox");
            return 0;
        }
        if (std::strncmp(argv[i], "--gtest_filter=", 15) == 0) {
            filter = argv[i] + 15;
        }
    }
    if (filter.empty()) {
        std::fputs("No --gtest_filter\n", stderr);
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
        || !checkDirectory("XDG_CACHE_HOME", filter + "/cache")) {
        return 1;
    }
    // No test follows the desktop shell of the machine: the socket is a path
    // of the sandbox, where nothing listens.
    const char* socket = std::getenv("PHOSPHOR_APPEARANCE_SOCKET");
    const char* sandbox = std::getenv("XDG_CONFIG_HOME");
    const std::string expected =
        std::string(sandbox).substr(0, std::strlen(sandbox) - std::strlen("config")) + "phosphor-appearance.sock";
    struct stat info{};
    if (!socket || expected != socket || stat(socket, &info) == 0) {
        std::fprintf(stderr, "PHOSPHOR_APPEARANCE_SOCKET is %s, not the absent %s\n", socket ? socket : "unset",
                     expected.c_str());
        return 1;
    }
    std::printf("[       OK ] %s\n", filter.c_str());
    return 0;
}
