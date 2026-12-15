#pragma once

#include "pm/pm.hpp"

namespace pm {

std::vector<Package> searchPacman(
    std::string_view query,
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listPacmanUpdates(
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listPacmanInstalled(
    const std::function<void(float)>& reportProgress = {});
void installPacman(std::string_view packageName,
                   const std::function<void(float)>& reportProgress = {});
void removePacman(std::string_view packageName,
                  const std::function<void(float)>& reportProgress = {});
void clearPacmanCache(const std::function<void(float)>& reportProgress = {});
void updatePacmanPackages(
    const std::function<void(float)>& reportProgress = {},
    std::size_t expectedPackages = 0);
void updatePacmanPackage(std::string_view packageName,
                         const std::function<void(float)>& reportProgress = {});


Package getPacmanPackageDetails(const Package& package);
}  // namespace pm
