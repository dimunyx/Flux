#pragma once

#include "pm/pm.hpp"

namespace pm {

std::vector<Package> searchApt(
    std::string_view query,
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listAptUpdates(
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listAptInstalled(
    const std::function<void(float)>& reportProgress = {});
void installApt(std::string_view packageName,
                const std::function<void(float)>& reportProgress = {});
void removeApt(std::string_view packageName,
               const std::function<void(float)>& reportProgress = {});
void clearAptCache(const std::function<void(float)>& reportProgress = {});
void updateAptPackages(
    const std::function<void(float)>& reportProgress = {},
    std::size_t expectedPackages = 0);
void updateAptPackage(std::string_view packageName,
                      const std::function<void(float)>& reportProgress = {});

Package getAptPackageDetails(const Package& package);

}  // namespace pm
