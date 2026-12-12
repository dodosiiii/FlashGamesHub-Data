#include "save_manager.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {

int gFailures = 0;

void check(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    ++gFailures;
}

void writeSave(const std::filesystem::path& path, const char* content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << content;
}

std::string readSave(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void testRepeatedExportAndRestore() {
    const std::filesystem::path root = "save-manager-test-data";
    const auto live = root / "flash3ds/sample/save.dat";
    const auto archive = root / "FlashGamesHub/saves/sample/save.dat";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    writeSave(live, "first");

    check(exportGameSaves("sample"), "first save export succeeds");
    check(!std::filesystem::exists(live) && readSave(archive) == "first",
          "first export moves active saves into the archive");

    writeSave(live, "latest");
    check(exportGameSaves("sample"), "export replaces an existing save archive");
    check(!std::filesystem::exists(live) && readSave(archive) == "latest",
          "repeated export archives the latest active saves");

    writeSave(live, "active");
    check(restoreGameSaves("sample"), "restore replaces existing active saves");
    check(readSave(live) == "latest" && !std::filesystem::exists(archive.parent_path()),
          "restore installs archived saves and consumes the archive");
    std::filesystem::remove_all(root, error);
}

}

int main() {
    testRepeatedExportAndRestore();
    if (gFailures) return EXIT_FAILURE;
    std::cout << "All save manager tests passed.\n";
    return EXIT_SUCCESS;
}
