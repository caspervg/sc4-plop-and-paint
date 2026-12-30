#include <args.hxx>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <spdlog/spdlog.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <fstream>

#include "../shared/entities.hpp"
#include "../shared/index.hpp"
#include "../shared/SeasonalSetDetector.hpp"
#include "PackCatalogBuilder.hpp"
#include "NetworkDiscovery.hpp"
#include "DBPFReader.h"
#include "DbpfIndexService.hpp"
#include "ExemplarParser.hpp"
#include "BuiltinPropFamilyNames.hpp"
#include "Console.hpp"
#include "PathDetection.hpp"
#include "PluginLocator.hpp"
#include "PropertyMapper.hpp"
#include "ScanReport.hpp"
#include "PathText.hpp"
#include "Utils.hpp"

#include <rfl/cbor.hpp>

#include "../dll/common/Utils.hpp"
#include "ThumbnailBinWriter.hpp"

#ifndef SC4_PLOP_AND_PAINT_VERSION
#define SC4_PLOP_AND_PAINT_VERSION "0.0.1"
#endif

namespace fs = std::filesystem;

namespace {
    constexpr uint32_t kTypeIdExemplar = 0x6534284Au;
    constexpr uint32_t kTypeIdCohort = 0x05342861u;
    constexpr uint32_t kMinThumbnailSize = 22;
    constexpr uint32_t kMaxThumbnailSize = 220;
#ifdef _WIN32
    constexpr std::string_view kPathFlagsHint = "";
#else
    constexpr std::string_view kPathFlagsHint = ", or --wine-prefix <dir> for the prefix SimCity 4 runs in";
#endif

    struct RgbaImage {
        std::vector<std::byte> pixels;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    RgbaImage ResizeRgbaImage(const RgbaImage& source, const uint32_t targetWidth, const uint32_t targetHeight) {
        if (source.width == 0 || source.height == 0 || targetWidth == 0 || targetHeight == 0 ||
            source.pixels.size() < static_cast<size_t>(source.width) * source.height * 4) {
            return {};
        }

        if (source.width == targetWidth && source.height == targetHeight) {
            return source;
        }

        RgbaImage resized;
        resized.width = targetWidth;
        resized.height = targetHeight;
        resized.pixels.resize(static_cast<size_t>(targetWidth) * targetHeight * 4);

        const float scaleX = static_cast<float>(source.width) / static_cast<float>(targetWidth);
        const float scaleY = static_cast<float>(source.height) / static_cast<float>(targetHeight);

        for (uint32_t y = 0; y < targetHeight; ++y) {
            const uint32_t srcY = std::min(static_cast<uint32_t>(y * scaleY), source.height - 1);
            for (uint32_t x = 0; x < targetWidth; ++x) {
                const uint32_t srcX = std::min(static_cast<uint32_t>(x * scaleX), source.width - 1);
                const size_t srcIndex = (static_cast<size_t>(srcY) * source.width + srcX) * 4;
                const size_t dstIndex = (static_cast<size_t>(y) * targetWidth + x) * 4;
                for (size_t c = 0; c < 4; ++c) {
                    resized.pixels[dstIndex + c] = source.pixels[srcIndex + c];
                }
            }
        }

        return resized;
    }

    Thumbnail NormalizeThumbnailToSquare(const Thumbnail& thumbnail, const uint32_t targetSize) {
        return rfl::visit(
            [targetSize](const auto& variant) -> Thumbnail {
                using Variant = std::decay_t<decltype(variant)>;

                RgbaImage source;
                source.width = variant.width;
                source.height = variant.height;
                source.pixels.resize(variant.data.size());
                std::memcpy(source.pixels.data(), variant.data.data(), variant.data.size());

                if (source.width == 0 || source.height == 0 ||
                    source.pixels.size() < static_cast<size_t>(source.width) * source.height * 4) {
                    Variant normalized;
                    normalized.width = targetSize;
                    normalized.height = targetSize;
                    normalized.data = rfl::Bytestring(std::vector<std::byte>(static_cast<size_t>(targetSize) * targetSize * 4));
                    return Thumbnail{std::move(normalized)};
                }

                RgbaImage content = source;
                if constexpr (std::is_same_v<Variant, Icon>) {
                    if (source.width != targetSize || source.height != targetSize) {
                        const float scale = std::min(
                            static_cast<float>(targetSize) / static_cast<float>(source.width),
                            static_cast<float>(targetSize) / static_cast<float>(source.height));
                        const uint32_t scaledWidth = std::max(1u, static_cast<uint32_t>(source.width * scale));
                        const uint32_t scaledHeight = std::max(1u, static_cast<uint32_t>(source.height * scale));
                        content = ResizeRgbaImage(source, scaledWidth, scaledHeight);
                    }
                }
                else if (source.width > targetSize || source.height > targetSize) {
                    const float scale = std::min(
                        static_cast<float>(targetSize) / static_cast<float>(source.width),
                        static_cast<float>(targetSize) / static_cast<float>(source.height));
                    const uint32_t scaledWidth = std::max(1u, static_cast<uint32_t>(source.width * scale));
                    const uint32_t scaledHeight = std::max(1u, static_cast<uint32_t>(source.height * scale));
                    content = ResizeRgbaImage(source, scaledWidth, scaledHeight);
                }

                std::vector<std::byte> squarePixels(static_cast<size_t>(targetSize) * targetSize * 4, std::byte{0});
                const uint32_t offsetX = (targetSize - content.width) / 2;
                const uint32_t offsetY = (targetSize - content.height) / 2;

                for (uint32_t y = 0; y < content.height; ++y) {
                    const size_t srcOffset = static_cast<size_t>(y) * content.width * 4;
                    const size_t dstOffset =
                        (static_cast<size_t>(y + offsetY) * targetSize + offsetX) * 4;
                    std::memcpy(squarePixels.data() + dstOffset, content.pixels.data() + srcOffset,
                                static_cast<size_t>(content.width) * 4);
                }

                Variant normalized;
                normalized.width = targetSize;
                normalized.height = targetSize;
                normalized.data = rfl::Bytestring(std::move(squarePixels));
                return Thumbnail{std::move(normalized)};
            },
            thumbnail);
    }

    using EncodedThumbnails = std::vector<std::pair<uint64_t, std::string>>;

    // Encodes thumbnails on worker threads as soon as they exist. The raw pixels are gone right after,
    // instead of all waiting in memory for the final write, and the encoding overlaps the render loop.
    class ThumbnailEncoder {
    public:
        explicit ThumbnailEncoder(const uint32_t targetSize) : targetSize_(targetSize) {
            // The thread that produces the thumbnails stays busy, so leave a core for it.
            const uint32_t threadCount = std::max(2u, std::thread::hardware_concurrency()) - 1;
            for (uint32_t i = 0; i < threadCount; ++i) {
                workers_.emplace_back([this] { run_(); });
            }
        }

        ~ThumbnailEncoder() { finish(); }

        // size: the square size to store it at, 0 for the encoder's own.
        void submit(EncodedThumbnails& out, const uint64_t key, Thumbnail thumbnail, const uint32_t size = 0) {
            {
                std::scoped_lock lock(mutex_);
                jobs_.push_back(Job{&out, key, std::move(thumbnail), size != 0 ? size : targetSize_});
            }
            wake_.notify_one();
        }

        // Waits for all submitted thumbnails. Nothing can be submitted afterwards.
        void finish() {
            {
                std::scoped_lock lock(mutex_);
                finishing_ = true;
            }
            wake_.notify_all();
            for (auto& worker : workers_) {
                if (worker.joinable()) {
                    worker.join();
                }
            }
        }

    private:
        struct Job {
            EncodedThumbnails* out;
            uint64_t key;
            Thumbnail thumbnail;
            uint32_t size;
        };

        void run_() {
            while (true) {
                std::optional<Job> job;
                {
                    std::unique_lock lock(mutex_);
                    wake_.wait(lock, [this] { return finishing_ || !jobs_.empty(); });
                    if (jobs_.empty()) {
                        return;
                    }
                    job.emplace(std::move(jobs_.front()));
                    jobs_.pop_front();
                }
                try {
                    auto blob = ThumbnailBin::EncodeWebp(NormalizeThumbnailToSquare(job->thumbnail, job->size));
                    std::scoped_lock lock(mutex_);
                    job->out->emplace_back(job->key, std::move(blob));
                }
                catch (const std::exception& error) {
                    spdlog::error("Failed to encode thumbnail 0x{:016X}: {}", job->key, error.what());
                }
            }
        }

        uint32_t targetSize_;
        std::mutex mutex_;
        std::condition_variable wake_;
        std::deque<Job> jobs_;
        std::vector<std::thread> workers_;
        bool finishing_ = false;
    };

    struct ResolvedPluginConfiguration {
        PluginConfiguration config;
        std::string gameRootSource = "not found";
        std::string userPluginsSource = "not found";
        std::optional<fs::path> winePrefix;
    };

    // Command-line paths win; anything not given is auto-detected. Folder names are matched
    // case-insensitively so a native build sees the same files as the game running under Wine.
    ResolvedPluginConfiguration ResolvePluginConfiguration(const std::optional<fs::path>& gameRoot,
                                                           const std::optional<fs::path>& userPluginsRoot,
                                                           const std::optional<fs::path>& localeDir,
                                                           const std::optional<fs::path>& winePrefix) {
        ResolvedPluginConfiguration resolved;
        auto& config = resolved.config;
        config.localeDir = localeDir.value_or("English");

        DetectedPluginPaths detected;
        if (!gameRoot || !userPluginsRoot) {
            detected = DetectPluginPaths(winePrefix);
            resolved.winePrefix = detected.winePrefix;
        }

        if (gameRoot) {
            config.gameRoot = *gameRoot;
            resolved.gameRootSource = "--game";
        }
        else if (detected.gameRoot) {
            config.gameRoot = detected.gameRoot->path;
            resolved.gameRootSource = detected.gameRoot->source;
        }

        if (userPluginsRoot) {
            config.userPluginsRoot = *userPluginsRoot;
            resolved.userPluginsSource = "--plugins";
        }
        else if (detected.userPluginsRoot) {
            config.userPluginsRoot = detected.userPluginsRoot->path;
            resolved.userPluginsSource = detected.userPluginsRoot->source;
        }

        config.gameRoot = NormalizeRootPath(config.gameRoot);
        config.userPluginsRoot = NormalizeRootPath(config.userPluginsRoot);
        if (!config.gameRoot.empty()) {
            config.gameRoot = ResolvePathCaseInsensitive(config.gameRoot);
            config.gamePluginsRoot = ResolvePathCaseInsensitive(config.gameRoot / "Plugins");
            if (config.localeDir.is_relative()) {
                config.localeDir = ResolvePathCaseInsensitive(config.gameRoot / config.localeDir)
                    .lexically_relative(config.gameRoot);
            }
        }
        config.userPluginsRoot = ResolvePathCaseInsensitive(config.userPluginsRoot);

        return resolved;
    }

    void LogPluginConfiguration(spdlog::logger& logger, const ResolvedPluginConfiguration& resolved) {
        const auto& config = resolved.config;
        if (resolved.winePrefix) {
            logger.info("  Wine Prefix: {}", resolved.winePrefix->string());
        }
        logger.info("  Game Root: {} ({})", PathToUtf8(config.gameRoot), resolved.gameRootSource);
        logger.info("  Game Locale: {}", PathToUtf8(config.gameRoot / config.localeDir));
        logger.info("  Game Plugins: {}", PathToUtf8(config.gamePluginsRoot));
        logger.info("  User Plugins: {} ({})", PathToUtf8(config.userPluginsRoot), resolved.userPluginsSource);
    }

    bool IsDirectoryEmpty(const fs::path& directory) {
        if (directory.empty()) {
            return false;
        }

        std::error_code ec;
        if (!fs::exists(directory, ec) || !fs::is_directory(directory, ec)) {
            return false;
        }

        const fs::directory_iterator begin(directory, fs::directory_options::skip_permission_denied, ec);
        if (ec) {
            return false;
        }

        return begin == fs::directory_iterator();
    }

    // Writes next to the file and moves it into place, so a reader never sees half of it.
    template <typename T>
    bool WriteCborAtomic(spdlog::logger& logger, const fs::path& cborPath, const T& data) {
        auto tempPath = cborPath;
        tempPath += ".tmp";
        try {
            {
                std::ofstream file(tempPath, std::ios::binary | std::ios::trunc);
                if (!file) {
                    logger.error("Failed to open file for writing: {}", PathToUtf8(tempPath));
                    return false;
                }
                rfl::cbor::write(data, file);
                file.flush();
                if (!file.good()) {
                    logger.error("Failed to write cache data to {}", PathToUtf8(tempPath));
                    file.close();
                    std::error_code removeEc;
                    fs::remove(tempPath, removeEc);
                    return false;
                }
            }
            std::error_code renameEc;
            fs::rename(tempPath, cborPath, renameEc);
            if (renameEc) {
                logger.error("Failed to move {} into place: {}", PathToUtf8(tempPath), renameEc.message());
                std::error_code removeEc;
                fs::remove(tempPath, removeEc);
                return false;
            }
            return true;
        }
        catch (const std::exception& error) {
            logger.error("Error writing {}: {}", PathToUtf8(cborPath), error.what());
            std::error_code removeEc;
            fs::remove(tempPath, removeEc);
            return false;
        }
    }

    // Fetches the latest pack catalog into packs.cbor. On failure the one there stays.
    bool UpdatePackCatalog(spdlog::logger& logger, const fs::path& pluginsRoot) {
        const auto path = pluginsRoot / "packs.cbor";
        std::optional<PackCatalog> current;
        std::error_code existsEc;
        if (fs::exists(path, existsEc)) {
            // Read through the path itself: rfl::cbor::load takes a narrow string, which cannot hold every
            // Windows path.
            std::ifstream file(path, std::ios::binary);
            const std::vector<char> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            if (auto loaded = rfl::cbor::read<PackCatalog, rfl::DefaultIfMissing>(bytes)) {
                current = std::move(*loaded);
            }
        }
        const auto catalog = PackCatalogBuilder::FetchLatest(pluginsRoot, current ? &*current : nullptr, logger);
        if (!catalog) {
            logger.warn("Keeping the pack catalog that is there, if any");
            return false;
        }
        if (!WriteCborAtomic(logger, path, *catalog)) {
            return false;
        }
        logger.info("Wrote {}", PathToUtf8(path));
        return true;
    }

    bool ScanAndAnalyzeExemplars(const PluginConfiguration& config,
                                 spdlog::logger& logger,
                                 bool renderModelThumbnails,
                                 const uint32_t thumbnailSize,
                                 const fs::path& executableDir) {
        try {
            logger.info("Initializing plugin scanner...");

            if (IsDirectoryEmpty(config.userPluginsRoot)) {
                logger.warn("User Plugins folder is empty: {}", PathToUtf8(config.userPluginsRoot));
            }

            // Create locator to discover plugin files
            PluginLocator locator(config);

            // Create and start the index service immediately for parallel indexing
            DbpfIndexService indexService(locator);
            logger.info("Starting background indexing service...");
            indexService.start();

            // While indexing happens in the background, load the property mapper
            logger.info("Loading property mapper...");
            PropertyMapper propertyMapper;
            auto mapperLoaded = false;

            // Look next to the executable first so launching from another working directory still works
            std::vector<fs::path> mapperLocations;
            if (!executableDir.empty()) {
                mapperLocations.push_back(executableDir / "PropertyMapper.xml");
            }
            mapperLocations.push_back(fs::current_path() / "PropertyMapper.xml");
            mapperLocations.push_back(config.gameRoot / "PropertyMapper.xml");

            for (const auto& loc : mapperLocations) {
                std::error_code existsEc;
                if (fs::exists(loc, existsEc)) {
                    if (propertyMapper.loadFromXml(loc)) {
                        logger.info("Loaded property mapper from: {}", PathToUtf8(loc));
                        mapperLoaded = true;
                        break;
                    }
                }
            }

            if (!mapperLoaded) {
                logger.error("Could not load PropertyMapper XML - aborting scan, exemplars cannot be "
                             "classified without property definitions");
                for (const auto& loc : mapperLocations) {
                    logger.error("  Looked for: {}", PathToUtf8(loc));
                }
                indexService.shutdown();
                return false;
            }

            // Wait for indexing to complete, logging progress periodically
            logger.info("Waiting for indexing to complete...");
            using namespace std::chrono_literals;
            auto logIntervalCount = 0;
            while (true) {
                auto progress = indexService.snapshot();

                // Check if done
                if (progress.done) {
                    break;
                }

                std::this_thread::sleep_for(100ms);

                // Log progress every 2 seconds
                if (++logIntervalCount % 20 == 0) {
                    logger.info("  Indexing progress: {}/{} files processed, {} entries indexed",
                                progress.processedFiles, progress.totalFiles, progress.entriesIndexed);
                }
            }

            // Log final indexing results
            auto finalProgress = indexService.snapshot();
            logger.info("Indexing complete: {}/{} files processed, {} entries indexed, {} errors",
                        finalProgress.processedFiles, finalProgress.totalFiles, finalProgress.entriesIndexed,
                        finalProgress.errorCount);
            if (finalProgress.processedFiles < finalProgress.totalFiles) {
                logger.warn("Indexing stopped before the end: {} plugin files were not read",
                            finalProgress.totalFiles - finalProgress.processedFiles);
            }

            uint32_t buildingsFound = 0;
            uint32_t lotsFound = 0;
            uint32_t parseErrors = 0;
            std::set<uint32_t> missingBuildingIds;

            ExemplarParser parser(propertyMapper, &indexService, renderModelThumbnails, thumbnailSize);
            std::vector<Building> allBuildings;
            std::vector<Prop> allProps;
            std::vector<size_t> propSourceFiles;  // parallel to allProps; load-order file index
            std::vector<Flora> allFlora;
            std::unordered_map<uint32_t, std::string> propFamilyNamesById;
            std::unordered_map<uint32_t, ParsedBuildingExemplar> buildingMap;
            std::unordered_map<uint32_t, Building> builtBuildings;
            std::unordered_set<uint64_t> seenLotKeys;
            std::unordered_set<uint64_t> seenPropKeys;
            std::unordered_set<uint64_t> seenFloraKeys;

            // Declared before the encoder: its workers write to these until it is destroyed.
            EncodedThumbnails buildingThumbnails;
            EncodedThumbnails propThumbnails;
            EncodedThumbnails floraThumbnails;
            EncodedThumbnails networkThumbnails;
            const uint32_t networkThumbnailSize = thumbnailSize * 2;
            ThumbnailEncoder thumbnailEncoder(thumbnailSize);
            const auto encodeThumbnail = [&thumbnailEncoder](auto& item, EncodedThumbnails& out) {
                if (item.thumbnail.has_value()) {
                    thumbnailEncoder.submit(out, MakeGIKey(item.groupId.value(), item.instanceId.value()),
                                            std::move(*item.thumbnail));
                    item.thumbnail.reset();
                }
            };

            // The override networks of the NAM. This comes first: RUL2 is some 50 MB, and after the exemplar
            // scan the 32-bit address space has no room for it. Their pictures are rendered after the scan.
            NetworksCache networksCache;
            bool networksRead = false;
            try {
                networksCache = NetworkDiscovery::Discover(indexService);
                networksRead = true;
            }
            catch (const std::exception& error) {
                logger.error("The Networks tab stays as it was, because a network rule file could not be read. "
                             "Check your network mods. ({})", error.what());
            }

            // Use the index service to get exemplars and cohorts across all files.
            logger.info("Processing exemplar/cohort records using type index...");

            // Group record TGIs by file, keyed by load-order position so both the winning
            // file per TGI and the processing order across files are deterministic.
            const auto& filesInLoadOrder = indexService.dbpfFiles();
            std::unordered_map<fs::path, size_t> loadOrderIndices;
            loadOrderIndices.reserve(filesInLoadOrder.size());
            for (size_t i = 0; i < filesInLoadOrder.size(); ++i) {
                loadOrderIndices.emplace(filesInLoadOrder[i], i);
            }

            std::map<size_t, std::vector<DBPF::Tgi>> fileToExemplarTgis;
            {
                auto exemplarTgis = indexService.typeIndex(kTypeIdExemplar);
                auto cohortTgis = indexService.typeIndex(kTypeIdCohort);

                logger.info("Found {} exemplars and {} cohorts to process",
                            exemplarTgis.size(), cohortTgis.size());

                std::vector<DBPF::Tgi> recordTgis;
                recordTgis.reserve(exemplarTgis.size() + cohortTgis.size());
                recordTgis.insert(recordTgis.end(), exemplarTgis.begin(), exemplarTgis.end());
                recordTgis.insert(recordTgis.end(), cohortTgis.begin(), cohortTgis.end());

                // The type index holds one entry per file containing a TGI; only process each TGI once.
                std::unordered_set<DBPF::Tgi, DBPF::TgiHash> seenRecordTgis;
                seenRecordTgis.reserve(recordTgis.size());

                for (const auto& tgi : recordTgis) {
                    if (!seenRecordTgis.insert(tgi).second) {
                        continue;
                    }
                    auto files = indexService.lookupFiles(tgi);
                    if (files.empty()) {
                        continue;
                    }
                    // The last file in load order wins, matching the game's override rules.
                    const auto indexIt = loadOrderIndices.find(files.back());
                    if (indexIt == loadOrderIndices.end()) {
                        logger.warn("Indexed file {} missing from load order list", PathToUtf8(files.back()));
                        continue;
                    }
                    fileToExemplarTgis[indexIt->second].push_back(tgi);
                }
            }

            size_t filesProcessed = 0;
            size_t unreadableRecords = 0;
            std::unordered_map<fs::path, FileItemCounts> itemCountsByFile; // for the scanned files report

            struct LoadedRecord {
                Exemplar::Record record;
                fs::path file;
            };
            // Loads a record from the file that wins in load order. When that copy cannot be read, an
            // earlier copy is used instead, since an older version of an item is better than none.
            const auto loadRecord = [&](const fs::path& winningFile, const DBPF::Reader& winningReader,
                                        const DBPF::Tgi& tgi) -> std::optional<LoadedRecord> {
                auto result = winningReader.LoadExemplar(tgi);
                if (result.has_value()) {
                    return LoadedRecord{std::move(*result), winningFile};
                }
                logger.warn("Could not read {} from {}: {}", tgi.ToString(), PathToUtf8(winningFile),
                            result.error().message);

                const auto files = indexService.lookupFiles(tgi);
                for (auto it = files.rbegin(); it != files.rend(); ++it) {
                    if (*it == winningFile) {
                        continue;
                    }
                    const auto* reader = indexService.getReader(*it);
                    if (!reader) {
                        continue;
                    }
                    if (auto earlier = reader->LoadExemplar(tgi); earlier.has_value()) {
                        logger.warn("  Using the earlier copy of {} from {}", tgi.ToString(), PathToUtf8(*it));
                        return LoadedRecord{std::move(*earlier), *it};
                    }
                }
                ++unreadableRecords;
                ++itemCountsByFile[winningFile].unreadableRecords;
                return std::nullopt;
            };

            // Store lot config TGIs for second pass
            std::vector<std::pair<fs::path, DBPF::Tgi>> lotConfigTgis;

            for (const auto& [fileOrderIndex, tgis] : fileToExemplarTgis) {
                const auto& filePath = filesInLoadOrder[fileOrderIndex];
                try {
                    // Get cached reader from index service
                    auto* reader = indexService.getReader(filePath);
                    if (!reader) {
                        logger.warn("Failed to get reader for file: {}", PathToUtf8(filePath));
                        continue;
                    }

                    logger.debug("Processing {} exemplars from {}", tgis.size(), PathToUtf8(filePath.filename()));

                    // Process all exemplars in this file
                    for (const auto& tgi : tgis) {
                        try {
                            auto loaded = loadRecord(filePath, *reader, tgi);
                            if (!loaded) {
                                continue;
                            }
                            const auto& exemplar = loaded->record;

                            if (tgi.type == kTypeIdCohort) {
                                if (auto parsedFamily = parser.parsePropFamilyFromCohort(exemplar)) {
                                    const uint32_t familyId = parsedFamily->familyId.value();
                                    auto [it, inserted] = propFamilyNamesById.try_emplace(
                                        familyId, parsedFamily->displayName);
                                    if (!inserted && it->second != parsedFamily->displayName) {
                                        // Later cohorts override earlier ones, like the game does.
                                        spdlog::debug(
                                            "Duplicate prop family name for 0x{:08X}: '{}' replaces '{}'",
                                            familyId, parsedFamily->displayName, it->second);
                                        it->second = parsedFamily->displayName;
                                    }
                                }
                                continue;
                            }

                            auto exemplarType = parser.getExemplarType(exemplar);
                            if (!exemplarType) {
                                continue;
                            }

                            if (tgi.type != kTypeIdExemplar) {
                                continue;
                            }

                            if (*exemplarType == ExemplarType::Building) {
                                auto building = parser.parseBuilding(exemplar, tgi);
                                if (building) {
                                    if (const auto existing = buildingMap.find(tgi.instance);
                                        existing != buildingMap.end()) {
                                        logger.warn("Building instance 0x{:08X} redefined by later plugin "
                                                    "(group 0x{:08X} replaces 0x{:08X})",
                                                    tgi.instance, tgi.group, existing->second.tgi.group);
                                    }
                                    buildingMap.insert_or_assign(tgi.instance, *building);
                                    Building built = parser.buildingFromParsed(*building);
                                    encodeThumbnail(built, buildingThumbnails);
                                    builtBuildings.insert_or_assign(tgi.instance, std::move(built));
                                    buildingsFound++;
                                    ++itemCountsByFile[loaded->file].buildings;
                                    logger.trace("  Building: {} (0x{:08X})", building->name, tgi.instance);
                                }
                            }
                            else if (*exemplarType == ExemplarType::LotConfig) {
                                // Queue for second pass
                                lotConfigTgis.emplace_back(loaded->file, tgi);
                            }
                            else if (*exemplarType == ExemplarType::Prop) {
                                if (seenPropKeys.contains(MakeGIKey(tgi.group, tgi.instance))) {
                                    logger.warn("Duplicate prop skipped: (group=0x{:08X}, instance=0x{:08X})",
                                                tgi.group, tgi.instance);
                                    continue;
                                }
                                if (auto prop = parser.parseProp(exemplar, tgi)) {
                                    logger.trace("  Prop: {} (0x{:08X})", prop->visibleName, tgi.instance);
                                    allProps.emplace_back(
                                        parser.propFromParsed(*prop)
                                    );
                                    encodeThumbnail(allProps.back(), propThumbnails);
                                    propSourceFiles.push_back(fileOrderIndex);
                                    seenPropKeys.insert(MakeGIKey(tgi.group, tgi.instance));
                                    ++itemCountsByFile[loaded->file].props;
                                }
                            }
                            else if (*exemplarType == ExemplarType::Flora) {
                                if (seenFloraKeys.contains(MakeGIKey(tgi.group, tgi.instance))) {
                                    logger.warn("Duplicate flora skipped: (group=0x{:08X}, instance=0x{:08X})",
                                                tgi.group, tgi.instance);
                                    continue;
                                }
                                if (auto flora = parser.parseFlora(exemplar, tgi)) {
                                    logger.trace("  Flora: {} (0x{:08X})", flora->visibleName, tgi.instance);
                                    allFlora.emplace_back(parser.floraFromParsed(*flora));
                                    encodeThumbnail(allFlora.back(), floraThumbnails);
                                    seenFloraKeys.insert(MakeGIKey(tgi.group, tgi.instance));
                                    ++itemCountsByFile[loaded->file].flora;
                                }
                            }
                        }
                        catch (const std::exception& error) {
                            logger.debug("Error processing TGI {}/{}/{}: {}",
                                         tgi.type, tgi.group, tgi.instance, error.what());
                            parseErrors++;
                        }
                    }

                    filesProcessed++;

                    // Log progress periodically
                    if (filesProcessed % 100 == 0) {
                        logger.info("  Processed {}/{} files ({} buildings found so far)",
                                    filesProcessed, fileToExemplarTgis.size(), buildingsFound);
                    }
                }
                catch (const std::exception& error) {
                    logger.warn("Error processing file {}: {}", PathToUtf8(filePath.filename()), error.what());
                }
            }

            fileToExemplarTgis.clear();
            seenPropKeys.clear();

            // Build family-to-buildings map for resolving growable lot references
            std::unordered_map<uint32_t, std::vector<uint32_t>> familyToBuildingsMap;
            for (const auto& [instanceId, building] : buildingMap) {
                for (uint32_t familyId : building.familyIds) {
                    familyToBuildingsMap[familyId].push_back(instanceId);
                }
            }
            // buildingMap iteration order is unspecified; sort so the representative
            // building picked for a family lot is deterministic.
            for (auto& buildings : familyToBuildingsMap | std::views::values) {
                std::sort(buildings.begin(), buildings.end());
            }

            for (const auto& [filePath, tgi] : lotConfigTgis) {
                try {
                    auto* reader = indexService.getReader(filePath);
                    if (!reader) {
                        continue;
                    }

                    auto exemplarResult = reader->LoadExemplar(tgi);
                    if (!exemplarResult.has_value()) {
                        logger.warn("Could not read lot {} from {}: {}", tgi.ToString(), PathToUtf8(filePath),
                                    exemplarResult.error().message);
                        ++unreadableRecords;
                        ++itemCountsByFile[filePath].unreadableRecords;
                        continue;
                    }

                    if (auto parsedLot = parser.
                        parseLotConfig(*exemplarResult, tgi, buildingMap, familyToBuildingsMap)) {
                        // A family lot can grow any building of its family, so each of them lists it.
                        const std::vector direct{parsedLot->buildingInstanceId};
                        const auto& members = parsedLot->isFamilyReference
                                                  ? familyToBuildingsMap.at(parsedLot->buildingFamilyId)
                                                  : direct;
                        std::vector<Building*> owners;
                        for (const uint32_t member : members) {
                            if (const auto it = builtBuildings.find(member); it != builtBuildings.end()) {
                                owners.push_back(&it->second);
                            }
                        }

                        if (!owners.empty()) {
                            const Lot lot = parser.lotFromParsed(*parsedLot);
                            if (parsedLot->isFamilyReference) {
                                logger.trace("  Lot: {} (0x{:08X}) [family 0x{:08X}, {} buildings]", lot.name,
                                             lot.instanceId.get(), parsedLot->buildingFamilyId, owners.size());
                            }
                            else {
                                logger.trace("  Lot: {} (0x{:08X})", lot.name, lot.instanceId.get());
                            }
                            const uint64_t lotKey = (static_cast<uint64_t>(lot.groupId.value()) << 32) |
                                static_cast<uint64_t>(lot.instanceId.value());
                            if (seenLotKeys.insert(lotKey).second) {
                                for (Building* owner : owners) {
                                    owner->lots.push_back(lot);
                                }
                                lotsFound++;
                                ++itemCountsByFile[filePath].lots;
                            }
                            else {
                                logger.warn("Duplicate lot skipped: {} (group=0x{:08X}, instance=0x{:08X})",
                                            lot.name, lot.groupId.value(), lot.instanceId.value());
                            }
                        }
                        else {
                            if (parsedLot->isFamilyReference) {
                                logger.warn("  Lot {} references family 0x{:08X} but none of its buildings was read",
                                            parsedLot->name, parsedLot->buildingFamilyId);
                            }
                            else {
                                logger.warn("  Lot {} references unknown building 0x{:08X}",
                                            parsedLot->name, parsedLot->buildingInstanceId);
                            }
                            missingBuildingIds.insert(parsedLot->buildingInstanceId);
                        }
                    }
                }
                catch (const std::exception& error) {
                    logger.debug("Error processing lot config TGI {}/{}/{}: {}",
                                 tgi.type, tgi.group, tgi.instance, error.what());
                    parseErrors++;
                }
            }

            buildingMap.clear();

            if (!missingBuildingIds.empty()) {
                logger.warn("Missing building references for {} lots:", missingBuildingIds.size());
            }

            // Collect buildings that actually have lots
            for (auto& [instanceId, building] : builtBuildings) {
                if (!building.lots.empty()) {
                    allBuildings.push_back(std::move(building));
                }
            }

            builtBuildings.clear();

            // Keep the cache byte-stable across runs.
            std::sort(allBuildings.begin(), allBuildings.end(), [](const Building& a, const Building& b) {
                return MakeGIKey(a.groupId.value(), a.instanceId.value()) <
                       MakeGIKey(b.groupId.value(), b.instanceId.value());
            });

            logger.info("Scan complete: {} buildings with lots, {} lots, {} parse errors, {} unreadable records",
                        allBuildings.size(), lotsFound, parseErrors, unreadableRecords);

            SanitizeStrings(allBuildings, allProps);

            for (const auto& prop : allProps) {
                for (const auto& familyIdHex : prop.familyIds) {
                    const uint32_t familyId = familyIdHex.value();
                    if (familyId == 0) {
                        continue;
                    }

                    if (propFamilyNamesById.contains(familyId)) {
                        continue;
                    }

                    std::string displayName;
                    if (const auto it = kBuiltinPropFamilyNames.find(familyId); it != kBuiltinPropFamilyNames.end()) {
                        displayName = std::string(it->second);
                    }
                    else {
                        char buf[32];
                        std::snprintf(buf, sizeof(buf), "Family 0x%08X", familyId);
                        displayName = buf;
                    }

                    propFamilyNamesById.emplace(familyId, std::move(displayName));
                }
            }

            std::vector<PropFamilyInfo> propFamilies;
            propFamilies.reserve(propFamilyNamesById.size());
            for (auto& [familyId, displayName] : propFamilyNamesById) {
                propFamilies.push_back(PropFamilyInfo{
                    rfl::Hex<uint32_t>(familyId),
                    std::move(displayName)
                });
            }
            std::sort(propFamilies.begin(), propFamilies.end(), [](const PropFamilyInfo& a, const PropFamilyInfo& b) {
                return a.familyId.value() < b.familyId.value();
            });

            {
                std::error_code dirEc;
                fs::create_directories(config.userPluginsRoot, dirEc);
                if (dirEc) {
                    logger.error("Failed to create output directory {}: {}",
                                 PathToUtf8(config.userPluginsRoot), dirEc.message());
                }
            }

            {
                // Lets users check which files were read and what each one added to the cache.
                const auto reportPath = config.userPluginsRoot / "SC4PlopAndPaint_scanned_files.txt";
                if (WriteScanReport(reportPath, SC4_PLOP_AND_PAINT_VERSION, filesInLoadOrder,
                                    indexService.fileResults(), indexService.scanReport(), itemCountsByFile)) {
                    logger.info("Wrote the list of scanned files to {}", PathToUtf8(reportPath));
                }
                else {
                    logger.warn("Could not write the list of scanned files to {}", PathToUtf8(reportPath));
                }
            }

            const auto writeThumbnailBin = [&logger, thumbnailSize](const fs::path& binPath,
                                                                    EncodedThumbnails entries,
                                                                    const std::string_view label,
                                                                    const uint32_t storedSize = 0) {
                const auto count = entries.size();
                try {
                    const auto size = static_cast<uint16_t>(storedSize != 0 ? storedSize : thumbnailSize);
                    if (ThumbnailBin::WriteEncoded(binPath, std::move(entries), size, size)) {
                        logger.info("Exported {} {} thumbnails to {}", count, label, PathToUtf8(binPath));
                    }
                    else {
                        logger.error("Failed to write {} thumbnails to {}", label, PathToUtf8(binPath));
                    }
                }
                catch (const std::exception& error) {
                    logger.error("Error writing {} thumbnails to {}: {}", label, PathToUtf8(binPath), error.what());
                }
            };

            const auto writeCborAtomic = [&logger](const fs::path& cborPath, const auto& data) {
                return WriteCborAtomic(logger, cborPath, data);
            };

            {
                // Pictures of the preview models: key group 0 for a network's starter piece, 1 for a piece.
                // Key group 2 holds the Item Icons of the menu buttons and of the game's own drag tools.
                // They are twice the size of the other thumbnails, in a file of their own: network pieces
                // are full of thin lines that a small picture blurs, and their tooltips show them large.
                constexpr uint32_t kS3DType = 0x5AD0E817;
                constexpr uint32_t kPreviewModelGroup = 0xBADB57F1;
                // Returns false when neither model renders.
                const auto render = [&](const uint32_t keyGroup, const uint32_t id, const uint32_t model,
                                        const uint32_t fallbackModel) {
                    auto thumbnail = parser.renderModelThumbnail({kS3DType, kPreviewModelGroup, model}, networkThumbnailSize);
                    if (!thumbnail && fallbackModel != 0) {
                        thumbnail = parser.renderModelThumbnail({kS3DType, kPreviewModelGroup, fallbackModel},
                                                                networkThumbnailSize);
                    }
                    if (thumbnail) {
                        thumbnailEncoder.submit(networkThumbnails, MakeGIKey(keyGroup, id), std::move(*thumbnail),
                                                networkThumbnailSize);
                    }
                    return thumbnail.has_value();
                };
                for (const auto& network : networksCache.networks) {
                    render(0, network.starterPiece, network.previewModel, network.fallbackModel);
                }
                // A piece, or another piece of its row that Home and End reach.
                const auto renderPiece = [&](const uint32_t id, const uint32_t model, const uint32_t fallbackModel,
                                             const std::vector<std::vector<uint32_t>>& layout) {
                    if (render(1, id, model, fallbackModel) || !parser.rendersThumbnails()) {
                        return;
                    }
                    // Last choice: a diagram of the piece's cells, which every piece has.
                    if (auto pixels = NetworkDiscovery::LayoutPicture(layout, networkThumbnailSize); !pixels.empty()) {
                        PreRendered diagram;
                        diagram.data = rfl::Bytestring(std::move(pixels));
                        diagram.width = networkThumbnailSize;
                        diagram.height = networkThumbnailSize;
                        thumbnailEncoder.submit(networkThumbnails, MakeGIKey(1, id), Thumbnail{std::move(diagram)},
                                                networkThumbnailSize);
                    }
                };
                for (const auto& button : networksCache.buttons) {
                    for (const auto& piece : button.pieces) {
                        renderPiece(piece.id, piece.previewModel, piece.fallbackModel, piece.layout);
                        for (const auto& variant : piece.variants) {
                            renderPiece(variant.id, variant.previewModel, variant.fallbackModel, variant.layout);
                        }
                    }
                }
                // The icons are PNGs, so they need no renderer. Buttons often share one.
                std::unordered_set<uint32_t> icons;
                for (const auto& button : networksCache.buttons) {
                    icons.insert(button.icon);
                }
                for (const auto& tool : networksCache.baseTools) {
                    icons.insert(tool.icon);
                }
                icons.erase(0);
                for (const uint32_t icon : icons) {
                    if (auto thumbnail = parser.loadItemIcon(icon)) {
                        thumbnailEncoder.submit(networkThumbnails, MakeGIKey(2, icon), std::move(*thumbnail),
                                                networkThumbnailSize);
                    }
                }
            }

            thumbnailEncoder.finish();

            // Buildings without lots and those replaced by a later plugin are not exported.
            {
                std::unordered_set<uint64_t> exportedBuildings;
                exportedBuildings.reserve(allBuildings.size());
                for (const auto& b : allBuildings) {
                    exportedBuildings.insert(MakeGIKey(b.groupId.value(), b.instanceId.value()));
                }
                std::erase_if(buildingThumbnails, [&exportedBuildings](const auto& entry) {
                    return !exportedBuildings.contains(entry.first);
                });
                if (!buildingThumbnails.empty()) {
                    writeThumbnailBin(config.userPluginsRoot / "lot_thumbnails.bin",
                                      std::move(buildingThumbnails), "building");
                }
            }

            // Export grouped building/lot data to CBOR file in user plugins directory
            if (!allBuildings.empty()) {
                const auto cborPath = config.userPluginsRoot / "lots.cbor";
                logger.info("Exporting {} buildings ({} lots) to {}", allBuildings.size(), lotsFound,
                            PathToUtf8(cborPath));
                if (writeCborAtomic(cborPath, allBuildings)) {
                    logger.info("Successfully exported lot configs");
                }
            }

            if (!propThumbnails.empty()) {
                writeThumbnailBin(config.userPluginsRoot / "prop_thumbnails.bin",
                                  std::move(propThumbnails), "prop");
            }

            if (!allProps.empty() || !propFamilies.empty()) {
                const auto cborPath = config.userPluginsRoot / "props.cbor";

                PropsCache propsCache;
                propsCache.props = std::move(allProps);
                propsCache.propFamilies = std::move(propFamilies);
                propsCache.seasonalSets = seasonal::DetectSeasonalSets(propsCache.props, propSourceFiles);

                std::unordered_map<uint32_t, const Prop*> propsByInstance;
                propsByInstance.reserve(propsCache.props.size());
                for (const auto& prop : propsCache.props) {
                    propsByInstance.try_emplace(prop.instanceId.value(), &prop);
                }
                for (const auto& set : propsCache.seasonalSets) {
                    std::string memberSummary;
                    for (const auto& member : set.members) {
                        if (!memberSummary.empty()) {
                            memberSummary += ", ";
                        }
                        const auto it = propsByInstance.find(member.value());
                        if (it != propsByInstance.end()) {
                            memberSummary += it->second->exemplarName;
                        }
                        else {
                            char buffer[16];
                            std::snprintf(buffer, sizeof(buffer), "0x%08X", member.value());
                            memberSummary += buffer;
                        }
                    }
                    logger.debug("Seasonal set '{}' ({}, {} members): {}",
                                 set.name, set.confidence == 1 ? "fuzzy" : "stem", set.members.size(),
                                 memberSummary);
                }

                logger.info("Exporting {} props, {} prop families and {} seasonal sets to {}",
                            propsCache.props.size(), propsCache.propFamilies.size(),
                            propsCache.seasonalSets.size(), PathToUtf8(cborPath));
                if (writeCborAtomic(cborPath, propsCache)) {
                    logger.info("Successfully exported props");
                }
            }

            if (!floraThumbnails.empty()) {
                writeThumbnailBin(config.userPluginsRoot / "flora_thumbnails.bin",
                                  std::move(floraThumbnails), "flora");
            }

            if (!allFlora.empty()) {
                const auto cborPath = config.userPluginsRoot / "flora.cbor";

                FloraCache floraCache;
                floraCache.floraItems = std::move(allFlora);

                logger.info("Exporting {} flora items to {}", floraCache.floraItems.size(), PathToUtf8(cborPath));
                if (writeCborAtomic(cborPath, floraCache)) {
                    logger.info("Successfully exported flora");
                }
            }

            if (!networksCache.networks.empty() || !networksCache.buttons.empty()) {
                const auto cborPath = config.userPluginsRoot / "networks.cbor";
                logger.info("Exporting {} override networks and {} menu buttons with pieces to {}",
                            networksCache.networks.size(), networksCache.buttons.size(), PathToUtf8(cborPath));
                writeCborAtomic(cborPath, networksCache);
                if (!networkThumbnails.empty()) {
                    writeThumbnailBin(config.userPluginsRoot / "network_thumbnails.bin",
                                      std::move(networkThumbnails), "network", networkThumbnailSize);
                }
            }
            else if (networksRead) {
                std::error_code ignored;
                std::filesystem::remove(config.userPluginsRoot / "networks.cbor", ignored);
                std::filesystem::remove(config.userPluginsRoot / "network_thumbnails.bin", ignored);
            }

            // Shutdown the indexing service
            indexService.shutdown();
            return true;
        }
        catch (const std::exception& error) {
            logger.error("Error during exemplar scan: {}", error.what());
            return false;
        }
    }
} // namespace

int main(int argc, char* argv[]) {
    try {
        UseUtf8Console();
        auto logger = spdlog::stdout_color_mt("lotplop-cli");
        spdlog::set_default_logger(logger);
        logger->set_level(spdlog::level::debug);
        spdlog::set_pattern("[%H:%M:%S] [%^%l%$] %v");
        logger->info("SC4PlopAndPaint CLI {}", SC4_PLOP_AND_PAINT_VERSION);

        args::ArgumentParser parser("SC4PlopAndPaint CLI",
                                    "Inspect and extract Lot and Building exemplars from SimCity 4 plugins.");
        args::HelpFlag helpFlag(parser, "help", "Show this help message", {'h', "help"});
        args::Flag versionFlag(parser, "version", "Print version", {"version"});
        args::Flag scanFlag(parser, "scan",
                            "Scan plugins and extract exemplars, then fetch the SC4 Prop Texture Catalog into "
                            "packs.cbor (see --no-packs)",
                            {"scan"});
        args::ValueFlag<std::string> gameFlag(
            parser, "path",
            "Game root directory containing Apps, auto-detected when omitted (plugins will be in {path}/Plugins)",
            {"game"});
        args::ValueFlag<std::string> pluginsFlag(
            parser, "path", "User plugins directory the cache is written to, auto-detected when omitted", {"plugins"});
        args::ValueFlag<std::string> localeFlag(parser, "path", "Locale directory under game root (e.g., English)",
                                                {"locale"});
#ifndef _WIN32
        args::ValueFlag<std::string> winePrefixFlag(
            parser, "path",
            "Wine prefix SimCity 4 runs in, used to detect --game and --plugins "
            "(default: $WINEPREFIX, else ~/.wine or a Steam Proton prefix)",
            {"wine-prefix"});
#endif
        args::Flag updatePacksFlag(parser, "update-packs",
                                   "Only fetch the latest SC4 Prop Texture Catalog into packs.cbor", {"update-packs"});
        args::Flag noPacksFlag(parser, "no-packs",
                               "With --scan, do not fetch the SC4 Prop Texture Catalog: no network access",
                               {"no-packs"});
        args::Flag renderThumbnailsFlag(parser, "render-thumbnails", "Render 3D thumbnails for buildings without icons",
                                        {"render-thumbnails"});
        args::ValueFlag<uint32_t> thumbnailSizeFlag(
            parser,
            "px",
            "Square thumbnail size in pixels stored in the cache (22-220, default 132). The plugin scales them down to its ThumbnailDisplaySize",
            {"thumbnail-size"});

        try {
            parser.ParseCLI(argc, argv);
        }
        catch (const args::Completion& e) {
            std::cout << e.what();
        }
        catch (const args::Help&) {
            std::cout << parser.Help() << std::endl;
            return 0;
        }
        catch (const args::ParseError& error) {
            std::cerr << error.what() << std::endl;
            std::cerr << parser.Help() << std::endl;
            return 1;
        }

        if (versionFlag) {
            logger->info("Version: {}", SC4_PLOP_AND_PAINT_VERSION);
            return 0;
        }

        const auto optionalPath = [](args::ValueFlag<std::string>& flag) -> std::optional<fs::path> {
            return flag ? std::optional<fs::path>(args::get(flag)) : std::nullopt;
        };
        std::optional<fs::path> winePrefix;
#ifndef _WIN32
        winePrefix = optionalPath(winePrefixFlag);
#endif
        const auto resolved = ResolvePluginConfiguration(optionalPath(gameFlag), optionalPath(pluginsFlag),
                                                         optionalPath(localeFlag), winePrefix);
        const auto& config = resolved.config;
        if (winePrefix && !resolved.winePrefix && (!gameFlag || !pluginsFlag)) {
            logger->warn("No SimCity 4 installation or Documents folder found in Wine prefix {}",
                         winePrefix->string());
        }

        if (scanFlag) {
            uint32_t thumbnailSize = kDefaultThumbnailSize;

            if (thumbnailSizeFlag) {
                thumbnailSize = args::get(thumbnailSizeFlag);
                if (thumbnailSize < kMinThumbnailSize || thumbnailSize > kMaxThumbnailSize) {
                    logger->error("Invalid --thumbnail-size {}. Expected a value between {} and {}.",
                                  thumbnailSize, kMinThumbnailSize, kMaxThumbnailSize);
                    return 1;
                }
            }

            logger->info("Using plugin configuration:");
            LogPluginConfiguration(*logger, resolved);
            logger->info("  Thumbnail Size: {} px", thumbnailSize);

            std::error_code gameRootEc;
            if (config.gameRoot.empty() || !fs::is_directory(config.gameRoot, gameRootEc)) {
                logger->error("SimCity 4 game root not found. Pass --game <dir> (the folder that contains Apps){}.",
                              kPathFlagsHint);
                return 1;
            }
            if (config.userPluginsRoot.empty()) {
                logger->error("User Plugins directory not found. Pass --plugins <dir> "
                              "(usually Documents/SimCity 4/Plugins){}.", kPathFlagsHint);
                return 1;
            }

            if (renderThumbnailsFlag) {
                logger->info("3D thumbnail rendering enabled");
            }
            const auto executableDir = GetExecutableDirectory(argc > 0 ? argv[0] : nullptr);
            if (!ScanAndAnalyzeExemplars(config, *logger, renderThumbnailsFlag, thumbnailSize, executableDir)) {
                return 1;
            }
            // Pack names are a nicety: the scan succeeded even when the catalog cannot be fetched.
            if (!noPacksFlag) {
                UpdatePackCatalog(*logger, config.userPluginsRoot);
            }
            return 0;
        }

        if (updatePacksFlag) {
            if (config.userPluginsRoot.empty()) {
                logger->error("User Plugins directory not found. Pass --plugins <dir>{}.", kPathFlagsHint);
                return 1;
            }
            return UpdatePackCatalog(*logger, config.userPluginsRoot) ? 0 : 1;
        }

        // Default behavior - show plugin paths
        logger->info("Plugin directories:");
        LogPluginConfiguration(*logger, resolved);
        logger->info("Use --scan to scan and extract exemplars");

        if (argc == 1 && OwnsConsole()) {
            std::cout << "\nThis program builds the cache of SC4 Plop and Paint, but it did nothing now.\n"
                         "To build the cache, run Rebuild-Cache.cmd in Documents\\SimCity 4\\SC4PlopAndPaint.\n"
                         "The installer puts it there.\n\n"
                         "Press Enter to close this window."
                      << std::flush;
            std::cin.get();
        }
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << "Fatal error: " << error.what() << std::endl;
        return 1;
    }
}
