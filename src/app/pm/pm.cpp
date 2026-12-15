#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <unordered_set>

#include "pm/dnf.hpp"
#include "pm/flatpak.hpp"
#include "pm/pacman.hpp"
#include "pm.hpp"

namespace pm {

namespace {

bool isExecutable(const char* path) {
  return access(path, X_OK) == 0;
}

std::vector<Package> withManager(std::vector<Package> packages,
                                 Manager manager) {
  for (Package& package : packages) {
    package.manager = manager;
  }
  return packages;
}

}  // namespace

bool isFlatpakAvailable() {
  return isExecutable("/usr/bin/flatpak");
}

Manager getPM(std::string_view distro, std::string_view idLike) {
  if (distro == "arch") {
    return Manager::pacman;
  }
  std::unordered_set<std::string> family;
  std::istringstream ids{std::string(idLike)};
  std::string id;
  while (ids >> id) {
    family.insert(id);
  }
  constexpr std::string_view dnfDistros[] = {
      "fedora", "rhel", "centos", "rocky", "almalinux", "ol", "amzn",
      "nobara", "bazzite"};
  for (const std::string_view supported : dnfDistros) {
    if (distro == supported || family.contains(std::string(supported))) {
      return Manager::dnf;
    }
  }
  return Manager::none;
}

std::vector<Package> searchPackages(
    Manager manager, std::string_view query,
    const std::function<void(float)>& reportProgress) {
  switch (manager) {
    case Manager::pacman:
      return withManager(searchPacman(query, reportProgress), manager);
    case Manager::dnf:
      return withManager(searchDnf(query, reportProgress), manager);
    case Manager::flatpak:
      return withManager(searchFlatpak(query, reportProgress), manager);
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

std::vector<Package> listUpdates(
    Manager manager, const std::function<void(float)>& reportProgress) {
  switch (manager) {
    case Manager::pacman:
      return withManager(listPacmanUpdates(reportProgress), manager);
    case Manager::dnf:
      return withManager(listDnfUpdates(reportProgress), manager);
    case Manager::flatpak:
      return withManager(listFlatpakUpdates(reportProgress), manager);
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

std::vector<Package> listInstalled(
    Manager manager, const std::function<void(float)>& reportProgress) {
  switch (manager) {
    case Manager::pacman:
      return withManager(listPacmanInstalled(reportProgress), manager);
    case Manager::dnf:
      return withManager(listDnfInstalled(reportProgress), manager);
    case Manager::flatpak:
      return withManager(listFlatpakInstalled(reportProgress), manager);
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

void installPackage(Manager manager, std::string_view packageName,
                    std::string_view repository,
                    const std::function<void(float)>& reportProgress) {
  switch (manager) {
    case Manager::pacman:
      installPacman(packageName, reportProgress);
      return;
    case Manager::dnf:
      installDnf(packageName, reportProgress);
      return;
    case Manager::flatpak:
      installFlatpak(packageName, repository, reportProgress);
      return;
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

void removePackage(Manager manager, std::string_view packageName,
                   const std::function<void(float)>& reportProgress) {
  switch (manager) {
    case Manager::pacman:
      removePacman(packageName, reportProgress);
      return;
    case Manager::dnf:
      removeDnf(packageName, reportProgress);
      return;
    case Manager::flatpak:
      removeFlatpak(packageName, reportProgress);
      return;
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

void clearPackageCache(Manager manager,
                       const std::function<void(float)>& reportProgress) {
  switch (manager) {
    case Manager::pacman:
      clearPacmanCache(reportProgress);
      return;
    case Manager::dnf:
      clearDnfCache(reportProgress);
      return;
    case Manager::flatpak:
      clearFlatpakCache(reportProgress);
      return;
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

void updateAllPackages(
    Manager manager, const std::function<void(float)>& reportProgress,
    std::size_t expectedPackages) {
  switch (manager) {
    case Manager::pacman:
      updatePacmanPackages(reportProgress, expectedPackages);
      return;
    case Manager::dnf:
      updateDnfPackages(reportProgress, expectedPackages);
      return;
    case Manager::flatpak:
      updateFlatpakPackages(reportProgress, expectedPackages);
      return;
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

void updatePackage(Manager manager, std::string_view packageName,
                   const std::function<void(float)>& reportProgress) {
  switch (manager) {
    case Manager::pacman:
      updatePacmanPackage(packageName, reportProgress);
      return;
    case Manager::dnf:
      updateDnfPackage(packageName, reportProgress);
      return;
    case Manager::flatpak:
      updateFlatpakPackage(packageName, reportProgress);
      return;
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

Package getPackageDetails(Manager manager, const Package& package) {
  switch (manager) {
    case Manager::pacman:
      return getPacmanPackageDetails(package);
    case Manager::dnf:
      return getDnfPackageDetails(package);
    case Manager::flatpak:
      return getFlatpakPackageDetails(package);
    case Manager::none:
      break;
  }
  throw std::invalid_argument("No supported package manager is selected");
}

}  // namespace pm
