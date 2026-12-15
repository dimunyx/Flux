#pragma once

#include "pm/pm.hpp"

namespace pm {

std::vector<Package>
searchDnf(std::string_view query,
          const std::function<void(float)> &reportProgress = {});
std::vector<Package> listDnfUpdates(
    const std::function<void(float)> &reportProgress = {});
std::vector<Package> listDnfInstalled(
    const std::function<void(float)> &reportProgress = {});
void installDnf(std::string_view packageName,
                const std::function<void(float)> &reportProgress = {});
void removeDnf(std::string_view packageName,
               const std::function<void(float)> &reportProgress = {});
void clearDnfCache(const std::function<void(float)> &reportProgress = {});
void updateDnfPackages(const std::function<void(float)> &reportProgress = {},
                       std::size_t expectedPackages = 0);
void updateDnfPackage(std::string_view packageName,
                      const std::function<void(float)> &reportProgress = {});
Package getDnfPackageDetails(const Package& package);

} // namespace pm
