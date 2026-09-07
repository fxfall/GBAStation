#include "RomxSaveExport.hpp"

#include "RomxError.hpp"
#include "RomxFrontend.hpp"
#include "RomxPlatformIdentity.hpp"
#include "RomxSavePaths.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
bool openThreeDsSaveCatalog(const fs::path& source,
                            romx_save_catalog_t** catalog,
                            uint32_t* candidateCount,
                            std::string* error)
{
    if (catalog != nullptr)
        *catalog = nullptr;
    if (candidateCount != nullptr)
        *candidateCount = 0;
    if (source.empty())
    {
        beiklive::romx::assignError(error, "3DS save source path is empty");
        return false;
    }

    romx_save_scan_options_t scanOptions = ROMX_SAVE_SCAN_OPTIONS_INIT;
    scanOptions.platform_id = ROMX_PLATFORM_NINTENDO_3DS;
    scanOptions.format_id = ROMX_FORMAT_N3DS;
    scanOptions.launch_format_id = ROMX_LAUNCH_RAW_SINGLE_FILE;

    romx_error_t err{};
    const romx_result_t openResult = romx_save_catalog_open_path(
        source.string().c_str(), &scanOptions, catalog, &err);
    if (openResult != ROMX_OK)
    {
        beiklive::romx::assignError(
            error, beiklive::romx::errorText("romx_save_catalog_open_path",
                                             err, openResult));
        return false;
    }

    uint32_t count = 0;
    const romx_result_t countResult = romx_save_catalog_get_candidate_count(
        *catalog, &count, &err);
    if (countResult != ROMX_OK)
    {
        romx_save_catalog_close(*catalog);
        *catalog = nullptr;
        beiklive::romx::assignError(
            error, beiklive::romx::errorText(
                "romx_save_catalog_get_candidate_count", err, countResult));
        return false;
    }
    if (candidateCount != nullptr)
        *candidateCount = count;
    return true;
}

std::string copyThreeDsCandidateSourcePath(const romx_save_catalog_t* catalog,
                                            uint32_t candidateIndex,
                                            std::string* error)
{
    romx_error_t err{};
    uint64_t required = 0;
    romx_result_t result = romx_save_catalog_copy_candidate_source_path(
        catalog, candidateIndex, nullptr, 0, &required, &err);
    if (result != ROMX_E_BUFFER_TOO_SMALL && result != ROMX_OK)
    {
        beiklive::romx::assignError(
            error, beiklive::romx::errorText(
                "romx_save_catalog_copy_candidate_source_path", err, result));
        return {};
    }
    if (required == 0 || required > static_cast<uint64_t>(
        std::numeric_limits<std::size_t>::max()))
    {
        beiklive::romx::assignError(error, "3DS save source path size is invalid");
        return {};
    }
    std::vector<char> buffer(static_cast<std::size_t>(required));
    result = romx_save_catalog_copy_candidate_source_path(
        catalog, candidateIndex, buffer.data(), required, &required, &err);
    if (result != ROMX_OK)
    {
        beiklive::romx::assignError(
            error, beiklive::romx::errorText(
                "romx_save_catalog_copy_candidate_source_path", err, result));
        return {};
    }
    return std::string(buffer.data());
}

std::string candidateText(const char* value, std::size_t capacity,
                          uint32_t size)
{
    if (value == nullptr || capacity == 0)
        return {};
    const std::size_t bounded = std::min<std::size_t>(size, capacity - 1U);
    return std::string(value, bounded);
}

std::string normalizedExtdataId(const char* value, std::size_t capacity,
                                uint32_t size)
{
    const std::string text = candidateText(value, capacity, size);
    if (text.size() != 16U)
        return {};
    for (const unsigned char character : text)
    {
        if (std::isxdigit(character) == 0)
            return {};
    }
    std::string normalized = text;
    for (char& character : normalized)
        character = static_cast<char>(std::toupper(
            static_cast<unsigned char>(character)));
    return normalized;
}

struct CatalogCandidate
{
    uint32_t index = 0;
    romx_save_candidate_info_t info = ROMX_SAVE_CANDIDATE_INFO_INIT;
    std::string sourcePath;
};

struct ExistingThreeDsSave
{
    std::string key;
    std::string extdataId;
    romx_mutable_save_layout_info_t layout =
        ROMX_MUTABLE_SAVE_LAYOUT_INFO_INIT;
    romx_mutable_object_info_t object = ROMX_MUTABLE_OBJECT_INFO_INIT;
    std::vector<std::string> duplicateKeys;
};

struct ThreeDsWritePlan
{
    uint32_t candidateIndex = 0;
    std::string objectKey;
    std::vector<std::string> duplicateKeys;
};

bool readCatalogCandidate(const romx_save_catalog_t* catalog,
                          uint32_t index, CatalogCandidate* output,
                          std::string* error)
{
    if (catalog == nullptr || output == nullptr)
    {
        beiklive::romx::assignError(error, "3DS save catalog candidate is invalid");
        return false;
    }
    romx_error_t err{};
    romx_save_candidate_info_t candidate = ROMX_SAVE_CANDIDATE_INFO_INIT;
    const romx_result_t candidateResult = romx_save_catalog_get_candidate(
        catalog, index, &candidate, &err);
    if (candidateResult != ROMX_OK)
    {
        beiklive::romx::assignError(
            error, beiklive::romx::errorText("romx_save_catalog_get_candidate",
                                             err, candidateResult));
        return false;
    }
    const std::string sourcePath = copyThreeDsCandidateSourcePath(
        catalog, index, error);
    if (sourcePath.empty())
        return false;
    output->index = index;
    output->info = candidate;
    output->sourcePath = sourcePath;
    return true;
}

bool readCatalogCandidates(const romx_save_catalog_t* catalog, uint32_t count,
                           std::vector<CatalogCandidate>* output,
                           std::string* error)
{
    if (output == nullptr)
        return false;
    output->clear();
    output->reserve(count);
    for (uint32_t index = 0; index < count; ++index)
    {
        CatalogCandidate candidate;
        if (!readCatalogCandidate(catalog, index, &candidate, error))
        {
            output->clear();
            return false;
        }
        output->push_back(std::move(candidate));
    }
    return true;
}

bool isCanonicalExtdataCandidate(const CatalogCandidate& candidate)
{
    return candidate.info.source_format == ROMX_SAVE_SOURCE_3DS_CITRA;
}

bool isBetterExtdataCandidate(const CatalogCandidate& candidate,
                              const CatalogCandidate& current)
{
    if (isCanonicalExtdataCandidate(candidate) !=
        isCanonicalExtdataCandidate(current))
        return isCanonicalExtdataCandidate(candidate);
    if (candidate.info.file_count != current.info.file_count)
        return candidate.info.file_count > current.info.file_count;
    return candidate.info.data_size > current.info.data_size;
}

bool isPreferredExistingExtdata(const ExistingThreeDsSave& candidate,
                                const ExistingThreeDsSave& current,
                                const std::string& preferredKey)
{
    const bool candidateExplicit = !preferredKey.empty() &&
        candidate.key == preferredKey;
    const bool currentExplicit = !preferredKey.empty() &&
        current.key == preferredKey;
    if (candidateExplicit != currentExplicit)
        return candidateExplicit;

    const bool candidateStrict = (candidate.layout.flags &
        ROMX_MUTABLE_SAVE_LAYOUT_STRICT_EXTDATA) != 0U;
    const bool currentStrict = (current.layout.flags &
        ROMX_MUTABLE_SAVE_LAYOUT_STRICT_EXTDATA) != 0U;
    if (candidateStrict != currentStrict)
        return !candidateStrict;

    const std::string candidateLow = candidate.extdataId.size() == 16U
        ? candidate.extdataId.substr(8U) : std::string{};
    const std::string currentLow = current.extdataId.size() == 16U
        ? current.extdataId.substr(8U) : std::string{};
    if ((candidate.key == candidateLow) != (current.key == currentLow))
        return candidate.key == candidateLow;
    return candidate.object.generation > current.object.generation;
}

bool listExistingThreeDsSaves(
    const fs::path& destination,
    const std::string& preferredKey,
    std::vector<ExistingThreeDsSave>* output,
    std::string* error)
{
    if (output == nullptr)
        return false;
    output->clear();
    if (destination.empty())
    {
        beiklive::romx::assignError(error, "3DS ROMX destination path is empty");
        return false;
    }

    romx_reader_t* reader = nullptr;
    romx_error_t err{};
    const romx_result_t openResult = romx_reader_open_path(
        destination.string().c_str(), nullptr, &reader, &err);
    if (openResult != ROMX_OK)
    {
        beiklive::romx::assignError(
            error, beiklive::romx::errorText("romx_reader_open_path", err,
                                             openResult));
        return false;
    }

    uint32_t count = 0;
    const romx_result_t countResult = romx_reader_get_mutable_object_count(
        reader, &count, &err);
    if (countResult != ROMX_OK)
    {
        romx_reader_close(reader);
        beiklive::romx::assignError(
            error, beiklive::romx::errorText(
                "romx_reader_get_mutable_object_count", err, countResult));
        return false;
    }

    for (uint32_t index = 0; index < count; ++index)
    {
        romx_mutable_object_info_t object = ROMX_MUTABLE_OBJECT_INFO_INIT;
        if (romx_reader_get_mutable_object(reader, index, &object, &err) !=
                ROMX_OK ||
            object.object_namespace != ROMX_MUTABLE_NAMESPACE_SAVE)
            continue;
        const std::size_t keySize = std::min<std::size_t>(
            object.key_size, sizeof(object.key) - 1U);
        if (keySize == 0U)
            continue;

        std::string key(object.key, keySize);
        romx_mutable_bundle_t* bundle = nullptr;
        const romx_result_t bundleResult = romx_mutable_bundle_open(
            reader, ROMX_MUTABLE_NAMESPACE_SAVE, key.c_str(), nullptr,
            &bundle, &err);
        if (bundleResult != ROMX_OK)
            continue;
        romx_mutable_save_layout_info_t layout =
            ROMX_MUTABLE_SAVE_LAYOUT_INFO_INIT;
        const romx_result_t layoutResult = romx_mutable_bundle_get_save_layout(
            bundle, &layout, &err);
        romx_mutable_bundle_close(bundle);
        if (layoutResult != ROMX_OK)
        {
            // Keep an unreadable/legacy SAVE object as a write barrier.  If
            // it were ignored, the no-existing-save path could append a new
            // object beside it and recreate the duplicate-save bug.
            ExistingThreeDsSave legacy;
            legacy.key = std::move(key);
            legacy.object = object;
            output->push_back(std::move(legacy));
            continue;
        }

        ExistingThreeDsSave save;
        save.key = std::move(key);
        save.layout = layout;
        save.object = object;
        if (layout.scope == ROMX_SAVE_SCOPE_3DS_EXTDATA &&
            (layout.flags & ROMX_MUTABLE_SAVE_LAYOUT_HAS_EXTDATA_ID) != 0U)
        {
            save.extdataId = normalizedExtdataId(
                layout.extdata_id, sizeof(layout.extdata_id),
                layout.extdata_id_size);
            if (save.extdataId.empty())
                continue;

            auto duplicate = std::find_if(output->begin(), output->end(),
                [&save](const ExistingThreeDsSave& item) {
                    return item.extdataId == save.extdataId;
                });
            if (duplicate == output->end())
            {
                output->push_back(std::move(save));
            }
            else if (isPreferredExistingExtdata(save, *duplicate,
                                                preferredKey))
            {
                duplicate->duplicateKeys.push_back(duplicate->key);
                duplicate->key = std::move(save.key);
                duplicate->layout = save.layout;
                duplicate->object = save.object;
            }
            else
            {
                duplicate->duplicateKeys.push_back(std::move(save.key));
            }
        }
        else if (layout.scope == ROMX_SAVE_SCOPE_3DS_TITLE)
        {
            output->push_back(std::move(save));
        }
        else
        {
            // Generic/legacy SAVE objects are handled only when the caller
            // explicitly selects their key; otherwise they remain a barrier
            // against silently creating a second representation.
            output->push_back(std::move(save));
        }
    }
    romx_reader_close(reader);
    return true;
}

const CatalogCandidate* findCandidateByExtdata(
    const std::vector<CatalogCandidate>& candidates,
    const std::string& extdataId)
{
    const CatalogCandidate* selected = nullptr;
    for (const CatalogCandidate& candidate : candidates)
    {
        const std::string candidateId = normalizedExtdataId(
            candidate.info.extdata_id, sizeof(candidate.info.extdata_id),
            candidate.info.extdata_id_size);
        if (candidate.info.scope != ROMX_SAVE_SCOPE_3DS_EXTDATA ||
            candidateId != extdataId)
            continue;
        if (selected == nullptr || isBetterExtdataCandidate(candidate, *selected))
            selected = &candidate;
    }
    return selected;
}

std::vector<const CatalogCandidate*> uniqueNewCandidates(
    const std::vector<CatalogCandidate>& candidates,
    std::string* error)
{
    std::vector<const CatalogCandidate*> selected;
    std::vector<std::string> extdataIds;
    std::vector<std::string> titleKeys;
    for (const CatalogCandidate& candidate : candidates)
    {
        if (candidate.info.scope == ROMX_SAVE_SCOPE_3DS_EXTDATA)
        {
            const std::string extdataId = normalizedExtdataId(
                candidate.info.extdata_id, sizeof(candidate.info.extdata_id),
                candidate.info.extdata_id_size);
            if (extdataId.empty())
                continue;
            if (std::find(extdataIds.begin(), extdataIds.end(), extdataId) ==
                extdataIds.end())
            {
                extdataIds.push_back(extdataId);
                const CatalogCandidate* found = findCandidateByExtdata(
                    candidates, extdataId);
                if (found != nullptr)
                    selected.push_back(found);
            }
        }
        else if (candidate.info.scope == ROMX_SAVE_SCOPE_3DS_TITLE &&
                 std::find(titleKeys.begin(), titleKeys.end(),
                           candidate.info.key) == titleKeys.end())
        {
            titleKeys.push_back(candidate.info.key);
            selected.push_back(&candidate);
        }
    }

    if (extdataIds.size() > 1U || titleKeys.size() > 1U)
    {
        beiklive::romx::assignError(
            error, "原生3DS存档目录包含多个互不相同的存档，请先指定单个存档目录");
        selected.clear();
    }
    return selected;
}

bool buildThreeDsWritePlan(
    const std::vector<CatalogCandidate>& candidates,
    const fs::path& destination,
    const std::string& preferredKey,
    std::vector<ThreeDsWritePlan>* output,
    std::string* error)
{
    if (output == nullptr)
        return false;
    output->clear();

    std::vector<ExistingThreeDsSave> existing;
    if (!destination.empty() && !listExistingThreeDsSaves(
            destination, preferredKey, &existing, error))
        return false;

    const auto addPlan = [&output](const CatalogCandidate& candidate,
                                   const std::string& objectKey,
                                   const std::vector<std::string>& duplicates) {
        ThreeDsWritePlan plan;
        plan.candidateIndex = candidate.index;
        plan.objectKey = objectKey;
        plan.duplicateKeys = duplicates;
        output->push_back(std::move(plan));
    };

    if (!existing.empty())
    {
        const bool hasExactPreferred = !preferredKey.empty() &&
            std::any_of(existing.begin(), existing.end(),
                [&preferredKey](const ExistingThreeDsSave& save) {
                    return save.key == preferredKey;
                });
        std::vector<uint32_t> usedTitleCandidates;
        for (const ExistingThreeDsSave& save : existing)
        {
            if (hasExactPreferred && save.key != preferredKey)
                continue;

            const CatalogCandidate* candidate = nullptr;
            if (save.layout.scope == ROMX_SAVE_SCOPE_3DS_EXTDATA)
            {
                candidate = findCandidateByExtdata(candidates,
                                                   save.extdataId);
            }
            else
            {
                const CatalogCandidate* fallback = nullptr;
                bool hasMultipleFallbacks = false;
                for (const CatalogCandidate& item : candidates)
                {
                    if (item.info.scope != ROMX_SAVE_SCOPE_3DS_TITLE)
                        continue;
                    if (std::find(usedTitleCandidates.begin(),
                                  usedTitleCandidates.end(), item.index) !=
                        usedTitleCandidates.end())
                        continue;
                    if (item.info.key == save.key)
                    {
                        candidate = &item;
                        break;
                    }
                    if (fallback == nullptr)
                        fallback = &item;
                    else
                        hasMultipleFallbacks = true;
                }
                if (candidate == nullptr && !hasMultipleFallbacks)
                    candidate = fallback;
            }
            if (candidate == nullptr && !preferredKey.empty() &&
                save.key == preferredKey)
            {
                const std::vector<const CatalogCandidate*> genericCandidates =
                    uniqueNewCandidates(candidates, error);
                if (genericCandidates.size() == 1U)
                    candidate = genericCandidates.front();
            }
            if (candidate != nullptr)
            {
                addPlan(*candidate, save.key, save.duplicateKeys);
                if (save.layout.scope == ROMX_SAVE_SCOPE_3DS_TITLE)
                    usedTitleCandidates.push_back(candidate->index);
            }
        }
        if (!output->empty())
            return true;
        beiklive::romx::assignError(
            error, "本地3DS存档与 ROMX 中已有的 SAVE 布局不匹配");
        return false;
    }

    const std::vector<const CatalogCandidate*> newCandidates =
        uniqueNewCandidates(candidates, error);
    if (newCandidates.empty())
        return false;
    if (!preferredKey.empty() && preferredKey != "libretro" &&
        newCandidates.size() != 1U)
    {
        beiklive::romx::assignError(
            error, "指定的3DS存档键无法对应多个本地存档");
        return false;
    }
    for (const CatalogCandidate* candidate : newCandidates)
    {
        if (candidate == nullptr)
            continue;
        const std::string objectKey = !preferredKey.empty() &&
                preferredKey != "libretro"
            ? preferredKey : candidate->info.key;
        addPlan(*candidate, objectKey, {});
    }
    return !output->empty();
}

bool findMutableObject(const beiklive::GameEntry& entry,
                       romx_mutable_namespace_t objectNamespace,
                       const char* key,
                       romx_mutable_object_info_t* foundObject)
{
    if (entry.path.empty() || key == nullptr || *key == '\0')
        return false;

    romx_reader_t* reader = nullptr;
    romx_error_t error{};
    if (romx_reader_open_path(entry.path.c_str(), nullptr, &reader, &error) !=
        ROMX_OK)
        return false;

    uint32_t count = 0;
    bool found = false;
    if (romx_reader_get_mutable_object_count(reader, &count, &error) == ROMX_OK)
    {
        for (uint32_t index = 0; index < count; ++index)
        {
            romx_mutable_object_info_t object = ROMX_MUTABLE_OBJECT_INFO_INIT;
            if (romx_reader_get_mutable_object(reader, index, &object, &error) !=
                    ROMX_OK ||
                object.object_namespace != objectNamespace)
                continue;
            const std::size_t keySize = std::min<std::size_t>(
                object.key_size, sizeof(object.key) - 1U);
            if (keySize != std::strlen(key) ||
                std::memcmp(object.key, key, keySize) != 0)
                continue;
            if (foundObject != nullptr)
                *foundObject = object;
            found = true;
            break;
        }
    }
    romx_reader_close(reader);
    return found;
}
}

namespace beiklive::romx
{
bool isSaveStateArtifact(const fs::path& path)
{
    const std::string name = path.filename().string();
    const std::size_t marker = name.rfind(".ss");
    if (marker != std::string::npos && marker + 3U < name.size())
    {
        bool digits = true;
        for (std::size_t index = marker + 3U; index < name.size(); ++index)
            digits = digits && std::isdigit(
                static_cast<unsigned char>(name[index])) != 0;
        if (digits)
            return true;
    }
    const auto endsWith = [&name](const char* suffix) {
        const std::string value(suffix);
        return name.size() >= value.size() &&
               name.compare(name.size() - value.size(), value.size(), value) == 0;
    };
    return endsWith(".playtime") || endsWith(".playtime.tmp");
}

std::vector<GameEntryAdapter::LocalSaveCandidate> listThreeDsSaveCandidates(
    const GameEntry& entry, const fs::path& source, std::string* error)
{
    std::vector<GameEntryAdapter::LocalSaveCandidate> candidates;
    if (!isThreeDs(entry))
    {
        assignError(error, "SAVE catalog is only available for 3DS entries");
        return candidates;
    }

    romx_save_catalog_t* catalog = nullptr;
    uint32_t count = 0;
    if (!openThreeDsSaveCatalog(source, &catalog, &count, error))
        return candidates;
    if (count == 0U)
    {
        romx_save_catalog_close(catalog);
        assignError(error, "未找到可识别的3DS本地存档: " + source.string());
        return candidates;
    }

    std::vector<CatalogCandidate> catalogCandidates;
    if (!readCatalogCandidates(catalog, count, &catalogCandidates, error))
    {
        romx_save_catalog_close(catalog);
        return candidates;
    }

    std::vector<ThreeDsWritePlan> plans;
    const bool filterForExistingRomx = isRomxPath(entry.path);
    if (filterForExistingRomx && !buildThreeDsWritePlan(
            catalogCandidates, fs::path(entry.path), {}, &plans, error))
    {
        romx_save_catalog_close(catalog);
        return candidates;
    }
    if (!filterForExistingRomx)
    {
        plans.reserve(catalogCandidates.size());
        for (const CatalogCandidate& candidate : catalogCandidates)
        {
            ThreeDsWritePlan plan;
            plan.candidateIndex = candidate.index;
            plan.objectKey = candidateText(candidate.info.key,
                                            sizeof(candidate.info.key),
                                            candidate.info.key_size);
            plans.push_back(std::move(plan));
        }
    }

    candidates.reserve(plans.size());
    for (const ThreeDsWritePlan& plan : plans)
    {
        const auto candidate = std::find_if(catalogCandidates.begin(),
            catalogCandidates.end(),
            [&plan](const CatalogCandidate& item) {
                return item.index == plan.candidateIndex;
            });
        if (candidate == catalogCandidates.end())
            continue;
        const romx_save_candidate_info_t& info = candidate->info;
        GameEntryAdapter::LocalSaveCandidate item;
        item.key = candidateText(info.key, sizeof(info.key), info.key_size);
        item.displayName = candidateText(
            info.display_name, sizeof(info.display_name),
            info.display_name_size);
        if (item.displayName.empty())
            item.displayName = item.key;
        item.titleId = candidateText(info.title_id, sizeof(info.title_id),
                                     info.title_id_size);
        item.sourcePath = candidate->sourcePath;
        item.sourceFormat = info.source_format;
        item.grouping = info.grouping;
        item.scope = info.scope;
        item.extdataId = candidateText(info.extdata_id,
                                       sizeof(info.extdata_id),
                                       info.extdata_id_size);
        item.fileCount = info.file_count;
        item.dataSize = info.data_size;
        item.isDirectory = (info.flags & ROMX_SAVE_CANDIDATE_IS_DIRECTORY) != 0;
        candidates.push_back(std::move(item));
    }
    romx_save_catalog_close(catalog);
    return candidates;
}

bool collectRegularBundleFiles(const fs::path& root,
                               std::vector<std::string>& relativePaths,
                               std::vector<std::string>& sourcePaths)
{
    relativePaths.clear();
    sourcePaths.clear();
    std::error_code ec;
    fs::recursive_directory_iterator iterator(
        root, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    for (; iterator != end; iterator.increment(ec))
    {
        if (ec)
        {
            ec.clear();
            continue;
        }
        const fs::directory_entry& item = *iterator;
        if (item.is_symlink(ec))
        {
            iterator.disable_recursion_pending();
            ec.clear();
            continue;
        }
        if (!item.is_regular_file(ec))
        {
            ec.clear();
            continue;
        }
        if (isSaveStateArtifact(item.path()))
            continue;
        const fs::path relative = fs::relative(item.path(), root, ec);
        if (ec || relative.empty())
        {
            ec.clear();
            continue;
        }
        relativePaths.push_back(relative.generic_string());
        sourcePaths.push_back(item.path().string());
    }
    return !relativePaths.empty() && relativePaths.size() == sourcePaths.size();
}

SyncResult writeBundlePathEntries(
    const GameEntry& entry, romx_mutable_namespace_t objectNamespace,
    const char* key, const std::vector<std::string>& relativePaths,
    const std::vector<std::string>& sourcePaths, std::string* error)
{
    if (key == nullptr || *key == '\0' || relativePaths.empty() ||
        relativePaths.size() != sourcePaths.size() ||
        relativePaths.size() > UINT32_MAX)
    {
        assignError(error, "ROMX mutable export file list is invalid");
        return SyncResult::Failed;
    }

    std::vector<romx_mutable_bundle_path_entry_t> files;
    files.reserve(relativePaths.size());
    for (std::size_t index = 0; index < relativePaths.size(); ++index)
    {
        romx_mutable_bundle_path_entry_t file = ROMX_MUTABLE_BUNDLE_PATH_ENTRY_INIT;
        file.relative_path = relativePaths[index].c_str();
        file.source_path = sourcePaths[index].c_str();
        files.push_back(file);
    }

    uint64_t measuredSize = 0;
    romx_error_t err{};
    const romx_result_t measureResult = romx_mutable_bundle_measure_path_entries(
        objectNamespace, files.data(), static_cast<uint32_t>(files.size()),
        nullptr, &measuredSize, &err);
    if (measureResult != ROMX_OK)
    {
        assignError(error, errorText(
            "romx_mutable_bundle_measure_path_entries", err, measureResult));
        return SyncResult::Failed;
    }

    romx_mutable_write_options_t options = ROMX_MUTABLE_WRITE_OPTIONS_INIT;
    romx_mutable_object_info_t existingObject = ROMX_MUTABLE_OBJECT_INFO_INIT;
    const bool existing = findMutableObject(entry, objectNamespace, key,
                                             &existingObject);
    const bool allowGrowth = !existing && isPsp(entry) &&
        objectNamespace == ROMX_MUTABLE_NAMESPACE_SAVE &&
        relativePaths.size() > 1U;
    options.data_capacity = existing ? 0U :
        expandedMutableBundleCapacity(measuredSize, allowGrowth);
    romx_mutable_object_info_t written = ROMX_MUTABLE_OBJECT_INFO_INIT;
    romx_result_t result = romx_mutable_bundle_write_path_entries(
        entry.path.c_str(), objectNamespace, key, files.data(),
        static_cast<uint32_t>(files.size()), nullptr, &options, &written, &err);
    if (result == ROMX_E_MUTABLE_NO_SPACE && !existing &&
        options.data_capacity != measuredSize)
    {
        options.data_capacity = measuredSize;
        err = romx_error_t{};
        result = romx_mutable_bundle_write_path_entries(
            entry.path.c_str(), objectNamespace, key, files.data(),
            static_cast<uint32_t>(files.size()), nullptr, &options, &written,
            &err);
    }
    if (result != ROMX_OK)
    {
        std::string message = errorText(
            "romx_mutable_bundle_write_path_entries", err, result);
        if (result == ROMX_E_MUTABLE_NO_SPACE)
        {
            message += " (required=" + std::to_string(measuredSize);
            if (existing)
                message += ", existing_capacity=" +
                    std::to_string(existingObject.data_capacity);
            message += ")";
        }
        assignError(error, message);
        return SyncResult::Failed;
    }
    return SyncResult::Success;
}

SyncResult writeThreeDsSaveCatalog(const fs::path& source,
                                   const fs::path& destination,
                                   const std::string& preferredKey,
                                   uint32_t* writtenCount,
                                   std::string* error)
{
    if (writtenCount != nullptr)
        *writtenCount = 0;
    if (source.empty() || destination.empty())
    {
        assignError(error, "3DS SAVE source or ROMX destination is empty");
        return SyncResult::Failed;
    }
    if (!preferredKey.empty() &&
        !GameEntryAdapter::validateSaveSlotKey(preferredKey, error))
        return SyncResult::Failed;

    romx_save_catalog_t* catalog = nullptr;
    uint32_t count = 0;
    if (!openThreeDsSaveCatalog(source, &catalog, &count, error))
        return SyncResult::Failed;
    if (count == 0U)
    {
        romx_save_catalog_close(catalog);
        assignError(error, "未找到可识别的3DS本地存档: " + source.string());
        return SyncResult::Skipped;
    }

    std::vector<CatalogCandidate> catalogCandidates;
    if (!readCatalogCandidates(catalog, count, &catalogCandidates, error))
    {
        romx_save_catalog_close(catalog);
        return SyncResult::Failed;
    }

    std::vector<ThreeDsWritePlan> plans;
    if (!buildThreeDsWritePlan(catalogCandidates, destination, preferredKey,
                               &plans, error))
    {
        romx_save_catalog_close(catalog);
        return SyncResult::Skipped;
    }

    uint32_t succeeded = 0;
    std::string firstError;
    GameEntry destinationEntry;
    destinationEntry.path = destination.string();
    for (const ThreeDsWritePlan& plan : plans)
    {
        if (!GameEntryAdapter::validateSaveSlotKey(plan.objectKey, nullptr))
        {
            if (firstError.empty())
                firstError = "3DS SAVE candidate has an invalid object key";
            continue;
        }

        romx_save_candidate_info_t candidate = ROMX_SAVE_CANDIDATE_INFO_INIT;
        const auto candidateIt = std::find_if(catalogCandidates.begin(),
            catalogCandidates.end(),
            [&plan](const CatalogCandidate& item) {
                return item.index == plan.candidateIndex;
            });
        if (candidateIt == catalogCandidates.end())
        {
            if (firstError.empty())
                firstError = "3DS SAVE plan references a missing candidate";
            continue;
        }
        candidate = candidateIt->info;

        romx_error_t err{};
        uint64_t measuredSize = 0;
        const romx_result_t measureResult = romx_save_catalog_measure_candidate(
            catalog, plan.candidateIndex, nullptr, &measuredSize, &err);
        if (measureResult != ROMX_OK)
        {
            if (firstError.empty())
                firstError = errorText("romx_save_catalog_measure_candidate",
                                       err, measureResult);
            continue;
        }

        romx_mutable_write_options_t writeOptions =
            ROMX_MUTABLE_WRITE_OPTIONS_INIT;
        romx_mutable_object_info_t existingObject = ROMX_MUTABLE_OBJECT_INFO_INIT;
        const bool existing = findMutableObject(
            destinationEntry, ROMX_MUTABLE_NAMESPACE_SAVE,
            plan.objectKey.c_str(), &existingObject);
        const bool allowGrowth = !existing && candidate.file_count > 1U;
        writeOptions.data_capacity = existing ? 0U :
            expandedMutableBundleCapacity(measuredSize, allowGrowth);
        romx_mutable_object_info_t written = ROMX_MUTABLE_OBJECT_INFO_INIT;
        romx_result_t result = romx_save_catalog_write_candidate(
            catalog, plan.candidateIndex, destination.string().c_str(),
            plan.objectKey.c_str(), nullptr, &writeOptions, &written, &err);
        if (result == ROMX_E_MUTABLE_NO_SPACE && !existing &&
            writeOptions.data_capacity != measuredSize)
        {
            writeOptions.data_capacity = measuredSize;
            err = romx_error_t{};
            result = romx_save_catalog_write_candidate(
                catalog, plan.candidateIndex, destination.string().c_str(),
                plan.objectKey.c_str(), nullptr, &writeOptions, &written, &err);
        }
        if (result != ROMX_OK)
        {
            if (firstError.empty())
            {
                firstError = errorText("romx_save_catalog_write_candidate", err,
                                       result);
                if (result == ROMX_E_MUTABLE_NO_SPACE)
                    firstError += " (required=" + std::to_string(measuredSize) +
                        (existing ? ", existing_capacity=" +
                            std::to_string(existingObject.data_capacity) :
                            std::string()) + ")";
            }
            continue;
        }

        ++succeeded;
        for (const std::string& duplicateKey : plan.duplicateKeys)
        {
            err = romx_error_t{};
            const romx_result_t deleteResult = romx_mutable_delete_path(
                destination.string().c_str(), ROMX_MUTABLE_NAMESPACE_SAVE,
                duplicateKey.c_str(), &err);
            if (deleteResult != ROMX_OK && firstError.empty())
            {
                firstError = errorText("romx_mutable_delete_path", err,
                                       deleteResult);
            }
        }
    }
    romx_save_catalog_close(catalog);
    if (writtenCount != nullptr)
        *writtenCount = succeeded;
    if (succeeded == plans.size() && firstError.empty())
        return SyncResult::Success;
    if (succeeded != 0U)
    {
        assignError(error, "仅写入 " + std::to_string(succeeded) + "/" +
                            std::to_string(plans.size()) + " 个3DS存档" +
                            (firstError.empty() ? std::string() :
                                "：" + firstError));
        return SyncResult::Failed;
    }
    assignError(error, firstError.empty() ? "没有3DS存档被写入 ROMX" : firstError);
    return SyncResult::Failed;
}
}
