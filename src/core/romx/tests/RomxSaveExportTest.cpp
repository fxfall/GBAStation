#include "../RomxSaveExport.hpp"
#include "../RomxSavePaths.hpp"

#include <romx/romx.h>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace beiklive::romx
{
bool isPsp(const GameEntry& entry)
{
    return entry.platform == static_cast<int>(enums::EmuPlatform::EmuPSP);
}

bool isThreeDs(const GameEntry& entry)
{
    return entry.platform == static_cast<int>(enums::EmuPlatform::Emu3DS);
}

bool isRomxPath(const std::string& path)
{
    return path.size() >= 5U &&
        path.compare(path.size() - 5U, 5U, ".romx") == 0;
}

bool GameEntryAdapter::validateSaveSlotKey(const std::string& key,
                                           std::string* error)
{
    if (key.empty() || key == "." || key == ".." ||
        key.find('/') != std::string::npos ||
        key.find('\\') != std::string::npos)
    {
        if (error != nullptr)
            *error = "invalid key";
        return false;
    }
    return true;
}
}

static void writeFile(const fs::path& path, const std::string& value)
{
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    assert(output);
    output << value;
}

static void addBundle(const fs::path& romx, const char* key,
                      const std::vector<std::pair<std::string, fs::path>>& files)
{
    std::vector<romx_mutable_bundle_path_entry_t> entries;
    std::vector<std::string> sourcePaths;
    entries.reserve(files.size());
    sourcePaths.reserve(files.size());
    for (const auto& item : files)
    {
        sourcePaths.push_back(item.second.string());
        romx_mutable_bundle_path_entry_t entry =
            ROMX_MUTABLE_BUNDLE_PATH_ENTRY_INIT;
        entry.relative_path = item.first.c_str();
        entry.source_path = sourcePaths.back().c_str();
        entries.push_back(entry);
    }
    romx_mutable_write_options_t options = ROMX_MUTABLE_WRITE_OPTIONS_INIT;
    romx_mutable_object_info_t object = ROMX_MUTABLE_OBJECT_INFO_INIT;
    romx_error_t error{};
    assert(romx_mutable_bundle_write_path_entries(
        romx.string().c_str(), ROMX_MUTABLE_NAMESPACE_SAVE, key,
        entries.data(), static_cast<uint32_t>(entries.size()), nullptr,
        &options, &object, &error) == ROMX_OK);
}

static fs::path makeRomx(const fs::path& root)
{
    const fs::path payload = root / "payload.cci";
    writeFile(payload, "Nintendo 3DS test payload");
    const std::string payloadString = payload.string();
    romx_writer_path_entry_t entry = ROMX_WRITER_PATH_ENTRY_INIT;
    entry.flags = ROMX_RIDX_ENTRYPOINT;
    entry.virtual_path = "payload.cci";
    entry.source_path = payloadString.c_str();
    entry.format_id = ROMX_FORMAT_CCI;
    romx_writer_options_t options = ROMX_WRITER_OPTIONS_INIT;
    options.platform_id = ROMX_PLATFORM_NINTENDO_3DS;
    options.launch_format_id = ROMX_LAUNCH_RAW_SINGLE_FILE;
    options.mutable_capacity = 128U * 1024U;
    const fs::path output = root / "test.romx";
    romx_writer_report_t report = ROMX_WRITER_REPORT_INIT;
    romx_error_t error{};
    assert(romx_writer_write_path_entries(
        output.string().c_str(), &entry, 1, nullptr, nullptr, &options,
        &report, &error) == ROMX_OK);
    return output;
}

static uint32_t mutableCount(const fs::path& romx)
{
    romx_reader_t* reader = nullptr;
    romx_error_t error{};
    assert(romx_reader_open_path(romx.string().c_str(), nullptr, &reader,
                                 &error) == ROMX_OK);
    uint32_t count = 0;
    assert(romx_reader_get_mutable_object_count(reader, &count, &error) ==
           ROMX_OK);
    romx_reader_close(reader);
    return count;
}

int main()
{
    const fs::path root = fs::temp_directory_path() /
        ("gbastation-romx-save-export-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    const fs::path romx = makeRomx(root);

    const fs::path legacy = root / "legacy";
    const fs::path canonical = root / "extdata" / "00000000" / "000016e1";
    const fs::path title = root / "title" / "00000000" / "00000001" /
        "data" / "00000001";
    writeFile(legacy / "000016e1.dat", "legacy-meta");
    writeFile(legacy / "000016e1" / "save.sav", "legacy-save");
    writeFile(legacy / "000016e1_.dat", "legacy-index");
    writeFile(legacy / "export.log", "legacy-log");
    writeFile(canonical / "user" / "save.sav", "canonical-save");
    writeFile(title / "saveData.bin", "title-save");

    addBundle(romx, "20161015140648", {
        {"000016e1.dat", legacy / "000016e1.dat"},
        {"000016e1/save.sav", legacy / "000016e1" / "save.sav"},
        {"000016e1_.dat", legacy / "000016e1_.dat"},
        {"export.log", legacy / "export.log"},
    });
    addBundle(romx, "000016e1", {
        {"extdata/00000000/000016e1/user/save.sav",
         canonical / "user" / "save.sav"},
    });
    addBundle(romx, "00000001", {
        {"saveData.bin", title / "saveData.bin"},
    });
    assert(mutableCount(romx) == 3U);

    uint32_t written = 0;
    std::string error;
    const auto result = beiklive::romx::writeThreeDsSaveCatalog(
        root, romx, "libretro", &written, &error);
    assert(result == beiklive::romx::SyncResult::Success);
    assert(written == 2U);
    assert(mutableCount(romx) == 2U);
    fs::remove_all(root);
    return 0;
}
