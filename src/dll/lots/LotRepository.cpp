#include "LotRepository.hpp"

#include <unordered_set>
#include <wil/resource.h>
#include <wil/win32_helpers.h>

#include "../common/Utils.hpp"
#include "../utils/Logger.h"
#include "rfl/cbor/load.hpp"

void LotRepository::Load() {
    try {
        const auto pluginsPath = GetPluginsPath_();
        const auto cborPath = pluginsPath / "lots.cbor";

        if (!std::filesystem::exists(cborPath)) {
            LOG_WARN("Lot config CBOR file not found: {}", cborPath.string());
            return;
        }

        buildingThumbnails_.Load(pluginsPath / "lot_thumbnails.bin");

        auto result = rfl::cbor::load<std::vector<Building>>(cborPath.string());
        if (result) {
            buildings_ = std::move(*result);
            buildingsById_ = std::unordered_map<uint64_t, const Building*>(buildings_.size());
            buildingsByLotId_.clear();

            buildingsByInstanceId_.clear();

            std::unordered_set<uint64_t> lotKeys;
            for (const auto& b : buildings_) {
                buildingsById_.emplace(MakeGIKey(b.groupId.value(), b.instanceId.value()), &b);
                buildingsByInstanceId_.emplace(b.instanceId.value(), &b);
                for (const auto& lot : b.lots) {
                    lotKeys.insert(MakeGIKey(lot.groupId.value(), lot.instanceId.value()));
                    buildingsByLotId_.emplace(lot.instanceId.value(), &b);
                }
            }

            LOG_INFO("Loaded {} buildings / {} lots from {}", buildings_.size(), lotKeys.size(), cborPath.string());
        }
        else {
            LOG_ERROR("Failed to load lots from CBOR file: {}", result.error().what());
        }
    }
    catch (const std::exception& e) {
        LOG_ERROR("Error loading lots: {}", e.what());
    }
}

std::filesystem::path LotRepository::GetPluginsPath_() {
    try {
        const auto modulePath = wil::GetModuleFileNameW(wil::GetModuleInstanceHandle());
        return std::filesystem::path(modulePath.get()).parent_path();
    }
    catch (const wil::ResultException& e) {
        LOG_ERROR("LotRepository: Failed to get DLL directory: {}", e.what());
        return {};
    }
}
