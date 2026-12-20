#include "pm/aur/aur.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "pm/command.hpp"
#include "pm/pacman/pacman.hpp"
#include "pm/progress.hpp"

namespace pm {

namespace {

constexpr std::array<const char*, 2> kAurHelpers{
    "/usr/bin/paru",
    "/usr/bin/yay",
};

const char* findAurHelper() {
  for (const char* helper : kAurHelpers) {
    if (access(helper, X_OK) == 0) {
      return helper;
    }
  }
  return nullptr;
}

std::string requireAurHelper() {
  const char* helper = findAurHelper();
  if (helper == nullptr) {
    throw std::runtime_error("No AUR helper (paru or yay) is installed");
  }
  return helper;
}

std::string helperName(std::string_view helperPath) {
  const std::size_t separator = helperPath.find_last_of('/');
  return std::string(separator == std::string_view::npos
                         ? helperPath
                         : helperPath.substr(separator + 1));
}

std::function<void(std::string_view)> progressReporter(
    const std::function<void(float)>& reportProgress,
    detail::ProgressTracker& tracker) {
  if (!reportProgress) {
    return {};
  }
  return [&reportProgress, &tracker](std::string_view line) {
    tracker.consume(line);
    reportProgress(tracker.value());
  };
}

std::unordered_set<std::string> installedPackages() {
  const detail::CommandResult result =
      detail::runSuccessfulCommand({"/usr/bin/pacman", "-Q"});
  std::istringstream lines(result.output);
  std::unordered_set<std::string> names;
  std::string name;
  std::string version;
  while (lines >> name >> version) {
    names.insert(name);
  }
  return names;
}

bool parseUpdateLines(const std::string& output,
                      std::vector<Package>& packages) {
  std::istringstream lines(output);
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream fields(line);
    std::string name;
    std::string installedVersion;
    std::string arrow;
    std::string availableVersion;
    if (!(fields >> name >> installedVersion >> arrow >> availableVersion) ||
        arrow != "->") {
      continue;
    }
    Package package;
    package.name = std::move(name);
    package.version = installedVersion + " → " + availableVersion;
    package.repository = "aur";
    package.installed = true;
    packages.push_back(std::move(package));
  }
  return !packages.empty();
}

std::filesystem::path aurCacheDirectory() {
  const std::string helper = requireAurHelper();
  const char* cacheHome = std::getenv("XDG_CACHE_HOME");
  std::filesystem::path base;
  if (cacheHome != nullptr && cacheHome[0] != '\0') {
    base = cacheHome;
  } else {
    const char* home = std::getenv("HOME");
    if (home == nullptr || home[0] == '\0') {
      throw std::runtime_error("Cannot locate the user cache directory");
    }
    base = std::filesystem::path(home) / ".cache";
  }
  return base / helperName(helper);
}

}  // namespace

bool isAurHelperInstalled() {
  return findAurHelper() != nullptr;
}

std::vector<Package> searchAur(
    std::string_view query,
    const std::function<void(float)>& reportProgress) {
  if (query.empty()) {
    return {};
  }
  const std::string helper = requireAurHelper();
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {helper, "-Ss", "--aur", "--", std::string(query)}, true);
  if (reportProgress) {
    reportProgress(0.55F);
  }
  const std::unordered_set<std::string> installed = installedPackages();
  if (reportProgress) {
    reportProgress(0.9F);
  }

  std::vector<Package> packages;
  std::istringstream lines(result.output);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.empty()) {
      continue;
    }
    if (!std::isspace(static_cast<unsigned char>(line.front()))) {
      std::istringstream packageLine(line);
      std::string repositoryAndName;
      Package package;
      if (!(packageLine >> repositoryAndName >> package.version)) {
        continue;
      }
      const std::size_t separator = repositoryAndName.find('/');
      if (separator == std::string::npos ||
          separator + 1 >= repositoryAndName.size()) {
        continue;
      }
      package.repository = repositoryAndName.substr(0, separator);
      package.name = repositoryAndName.substr(separator + 1);
      if (package.repository != "aur") {
        continue;
      }
      package.installed = installed.contains(package.name);
      packages.push_back(std::move(package));
    } else if (!packages.empty()) {
      const std::size_t first = line.find_first_not_of(" \t");
      if (first != std::string::npos) {
        if (!packages.back().description.empty()) {
          packages.back().description += " ";
        }
        packages.back().description += line.substr(first);
      }
    }
  }
  if (reportProgress) {
    reportProgress(1.0F);
  }
  return packages;
}

std::vector<Package> listAurUpdates(
    const std::function<void(float)>& reportProgress) {
  const std::string helper = requireAurHelper();
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {helper, "-Qu", "--aur"}, true);
  std::vector<Package> packages;
  static_cast<void>(parseUpdateLines(result.output, packages));
  if (reportProgress) {
    reportProgress(1.0F);
  }
  return packages;
}

std::vector<Package> listAurInstalled(
    const std::function<void(float)>& reportProgress) {
  std::vector<Package> packages;
  detail::CommandResult result;
  try {
    result = detail::runSuccessfulCommand({"/usr/bin/pacman", "-Qm"}, true);
  } catch (...) {
    if (reportProgress) {
      reportProgress(1.0F);
    }
    return packages;
  }
  if (reportProgress) {
    reportProgress(0.6F);
  }
  std::istringstream lines(result.output);
  std::string name;
  std::string version;
  while (lines >> name >> version) {
    Package package;
    package.name = std::move(name);
    package.version = std::move(version);
    package.repository = "aur";
    package.installed = true;
    packages.push_back(std::move(package));
  }
  std::sort(packages.begin(), packages.end(),
            [](const Package& left, const Package& right) {
              return left.name < right.name;
            });
  if (reportProgress) {
    reportProgress(1.0F);
  }
  return packages;
}

void installAur(std::string_view packageName,
                const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  const std::string helper = requireAurHelper();
  detail::ProgressTracker tracker(1.0F);
  // AUR helpers build packages with makepkg, which refuses to run as root.
  // Run the helper as the current user; it elevates only the final pacman
  // transaction through sudo/doas.
  static_cast<void>(detail::runSuccessfulCommand(
      {helper, "-S", "--noconfirm", "--needed", "--", std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

void removeAur(std::string_view packageName,
               const std::function<void(float)>& reportProgress) {
  removePacman(packageName, reportProgress);
}

void clearAurCache(const std::function<void(float)>& reportProgress) {
  const std::filesystem::path cacheDirectory = aurCacheDirectory();
  if (reportProgress) {
    reportProgress(0.3F);
  }
  std::error_code error;
  std::filesystem::remove_all(cacheDirectory, error);
  if (error) {
    throw std::runtime_error("Could not clear the AUR helper cache: " +
                             error.message());
  }
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

void updateAurPackages(const std::function<void(float)>& reportProgress,
                       std::size_t expectedPackages) {
  const std::string helper = requireAurHelper();
  detail::ProgressTracker tracker(static_cast<float>(expectedPackages));
  static_cast<void>(detail::runSuccessfulCommand(
      {helper, "-Sua", "--noconfirm"}, false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

void updateAurPackage(std::string_view packageName,
                      const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  const std::string helper = requireAurHelper();
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      {helper, "-S", "--noconfirm", "--needed", "--", std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

Package getAurPackageDetails(const Package& package) {
  Package details = package;
  const std::string name =
      package.identifier.empty() ? package.name : package.identifier;
  auto parse = [&](const std::string& output) {
    std::istringstream lines(output);
    std::string line;
    std::string currentKey;
    while (std::getline(lines, line)) {
      if (line.empty()) continue;
      const auto colon = line.find(':');
      if (colon != std::string::npos) {
        currentKey = line.substr(0, colon);
        while (!currentKey.empty() &&
               (currentKey.back() == ' ' || currentKey.back() == '\t')) {
          currentKey.pop_back();
        }
        std::string value = line.substr(colon + 1);
        const auto first = value.find_first_not_of(" \t");
        value = first == std::string::npos ? std::string{} : value.substr(first);

        const bool keyName =
            (currentKey == "Name" || currentKey == "Название" ||
             currentKey == "Имя");
        const bool keyVersion =
            (currentKey == "Version" || currentKey == "Версия");
        const bool keyDesc =
            (currentKey == "Description" || currentKey == "Описание");
        const bool keyInstalledSize =
            (currentKey == "Installed Size" ||
             currentKey == "Установленный размер");
        const bool keyDownloadSize =
            (currentKey == "Download Size" || currentKey == "Размер загрузки");
        const bool keyInstallDate =
            (currentKey == "Install Date" || currentKey == "Дата установки");
        const bool keyBuildDate =
            (currentKey == "Build Date" || currentKey == "Дата сборки");
        const bool keyLastModified =
            (currentKey == "Last Modified" || currentKey == "Last Updated" ||
             currentKey == "Последнее изменение" ||
             currentKey == "Последнее обновление");
        const bool keyRepo =
            (currentKey == "Repository" || currentKey == "Репозиторий");

        if (keyName && !value.empty()) {
          details.name = value;
        } else if (keyVersion && !value.empty()) {
          details.version = value;
        } else if (keyDesc && !value.empty()) {
          details.description = value;
        } else if (keyInstalledSize && !value.empty()) {
          details.size = value;
        } else if (keyDownloadSize && details.size.empty() && !value.empty()) {
          details.size = value;
        } else if (keyInstallDate && !value.empty() && value != "None") {
          details.installDate = value;
        } else if (keyLastModified && details.installDate.empty() &&
                   !value.empty()) {
          details.installDate = value;
        } else if (keyBuildDate && details.installDate.empty() &&
                   !value.empty()) {
          details.installDate = value;
        } else if (keyRepo && !value.empty() && value != "None") {
          details.repository = value;
        }
      } else if ((currentKey == "Description" || currentKey == "Описание") &&
                 !line.empty() && line[0] == ' ') {
        const auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos) {
          details.description += " " + line.substr(first);
        }
      }
    }
  };

  bool parsedLocal = false;
  if (package.installed) {
    try {
      const auto local = detail::runSuccessfulCommand(
          {"/usr/bin/pacman", "-Qi", "--", name}, true);
      parse(local.output);
      details.installed = true;
      parsedLocal = true;
    } catch (...) {
    }
  }
  if (!parsedLocal) {
    try {
      const std::string helper = requireAurHelper();
      const auto aur = detail::runSuccessfulCommand(
          {helper, "-Si", "--aur", "--", name}, true);
      parse(aur.output);
      details.repository = "aur";
    } catch (...) {
    }
  }
  return details;
}

}  // namespace pm
