#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pm {

enum class Manager { none, pacman, aur, dnf, apt, flatpak };

struct Package {
  std::string name;
  std::string identifier;  // backend package id (e.g. Flatpak app ID); empty => use name
  std::string version;
  std::string description;
  std::string repository;
  std::string size;
  std::string installDate;
  bool installed = false;
  Manager manager = Manager::none;
};

Package getPackageDetails(Manager manager, const Package& package);

Manager getPM(std::string_view distro, std::string_view idLike = {});
bool isFlatpakAvailable();
bool isAurAvailable();
std::vector<Package> searchPackages(
    Manager manager, std::string_view query,
    const std::function<void(float)>& reportProgress = {});
std::vector<Package> listUpdates(
    Manager manager, const std::function<void(float)>& reportProgress = {});
std::vector<Package> listInstalled(
    Manager manager, const std::function<void(float)>& reportProgress = {});
void installPackage(Manager manager, std::string_view packageName,
                    std::string_view repository = {},
                    const std::function<void(float)>& reportProgress = {});
void removePackage(Manager manager, std::string_view packageName,
                   const std::function<void(float)>& reportProgress = {});
void clearPackageCache(Manager manager,
                       const std::function<void(float)>& reportProgress = {});
void updateAllPackages(
    Manager manager, const std::function<void(float)>& reportProgress = {},
    std::size_t expectedPackages = 0);
void updatePackage(Manager manager, std::string_view packageName,
                   const std::function<void(float)>& reportProgress = {});

}  // namespace pm
