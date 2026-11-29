#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pm {

enum class Manager { none, pacman, dnf };

struct Package {
  std::string name;
  std::string version;
  std::string description;
  std::string repository;
  bool installed = false;
};

Manager getPM(std::string_view distro, std::string_view idLike = {});
std::vector<Package> searchPackages(
    Manager manager, std::string_view query,
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listUpdates(
    Manager manager, const std::function<void(float)>& reportProgress = {});
std::vector<Package> listInstalled(
    Manager manager, const std::function<void(float)>& reportProgress = {});
void installPackage(Manager manager, std::string_view packageName);
void removePackage(Manager manager, std::string_view packageName);
void clearPackageCache(Manager manager);
void updateAllPackages(Manager manager);
void updatePackage(Manager manager, std::string_view packageName);

}  // namespace pm
