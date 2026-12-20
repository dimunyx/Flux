#pragma once

#include "pm/pm.hpp"

namespace pm {

// Returns true when a supported AUR helper (paru or yay) is installed.
bool isAurHelperInstalled();

std::vector<Package> searchAur(
    std::string_view query,
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listAurUpdates(
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listAurInstalled(
    const std::function<void(float)>& reportProgress = {});
void installAur(std::string_view packageName,
                const std::function<void(float)>& reportProgress = {});
void removeAur(std::string_view packageName,
               const std::function<void(float)>& reportProgress = {});
void clearAurCache(const std::function<void(float)>& reportProgress = {});
void updateAurPackages(
    const std::function<void(float)>& reportProgress = {},
    std::size_t expectedPackages = 0);
void updateAurPackage(std::string_view packageName,
                      const std::function<void(float)>& reportProgress = {});

Package getAurPackageDetails(const Package& package);

}  // namespace pm
