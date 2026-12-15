#pragma once

#include "pm/pm.hpp"

namespace pm {

std::vector<Package> searchFlatpak(
    std::string_view query,
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listFlatpakUpdates(
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listFlatpakInstalled(
    const std::function<void(float)>& reportProgress = {});
void installFlatpak(std::string_view packageName, std::string_view repository,
                    const std::function<void(float)>& reportProgress = {});
void removeFlatpak(std::string_view packageName,
                   const std::function<void(float)>& reportProgress = {});
void clearFlatpakCache(const std::function<void(float)>& reportProgress = {});
void updateFlatpakPackages(
    const std::function<void(float)>& reportProgress = {},
    std::size_t expectedPackages = 0);
void updateFlatpakPackage(std::string_view packageName,
                          const std::function<void(float)>& reportProgress = {});


Package getFlatpakPackageDetails(const Package& package);
}  // namespace pm
