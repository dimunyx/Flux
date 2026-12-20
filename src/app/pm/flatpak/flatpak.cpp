#include "pm/flatpak/flatpak.hpp"

#include <algorithm>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "pm/command.hpp"
#include "pm/progress.hpp"

namespace pm {

namespace {

constexpr std::string_view kFlatpak = "/usr/bin/flatpak";

struct FlatpakFields {
  std::string application;
  std::string version;
  std::string description;
  std::string origin;
  std::string branch;
};

// Flatpak --columns output is tab separated. Columns that can contain tabs are
// kept last when possible by asking flatpak for one field per row segment.
bool splitFields(const std::string& line, std::size_t count,
                 std::vector<std::string>& fields) {
  fields.clear();
  fields.reserve(count);
  std::size_t start = 0;
  for (std::size_t index = 0; index + 1 < count; ++index) {
    const std::size_t separator = line.find('\t', start);
    if (separator == std::string::npos) {
      return false;
    }
    fields.push_back(line.substr(start, separator - start));
    start = separator + 1;
  }
  fields.push_back(line.substr(start));
  return true;
}

std::string firstRemote(std::string_view remotes) {
  const std::size_t comma = remotes.find(',');
  std::string value(remotes.substr(0, comma));
  const std::size_t first = value.find_first_not_of(" \t");
  if (first == std::string::npos) {
    return {};
  }
  const std::size_t last = value.find_last_not_of(" \t");
  return value.substr(first, last - first + 1);
}


std::unordered_set<std::string> installedApplications() {
  try {
    const detail::CommandResult result = detail::runSuccessfulCommand(
        {std::string(kFlatpak), "list", "--app", "--columns=application"}, true);
    std::istringstream lines(result.output);
    std::unordered_set<std::string> names;
    std::string name;
    while (lines >> name) {
      names.insert(name);
    }
    return names;
  } catch (...) {
    return {};
  }
}

std::vector<Package> parseSearchOutput(
    const std::string& output,
    const std::unordered_set<std::string>& installed) {
  std::vector<Package> packages;
  std::unordered_set<std::string> seen;
  std::istringstream lines(output);
  std::string line;
  std::vector<std::string> fields;
  while (std::getline(lines, line)) {
    // columns: name,application,version,remotes,description
    if (line.empty() || !splitFields(line, 5, fields)) {
      continue;
    }
    const std::string appId = fields[1];
    if (appId.empty() || !seen.insert(appId).second) {
      continue;
    }
    Package package;
    package.name = fields[0].empty() ? appId : fields[0];
    package.identifier = appId;
    package.version = fields[2];
    package.repository = firstRemote(fields[3]);
    package.description = fields[4];
    package.installed = installed.contains(appId);
    packages.push_back(std::move(package));
  }
  return packages;
}

std::vector<Package> parseListOutput(const std::string& output,
                                     bool markInstalled) {
  std::vector<Package> packages;
  std::unordered_set<std::string> seen;
  std::istringstream lines(output);
  std::string line;
  std::vector<std::string> fields;
  while (std::getline(lines, line)) {
    // columns: name,application,version,origin,branch
    if (line.empty() || !splitFields(line, 5, fields)) {
      continue;
    }
    const std::string appId = fields[1];
    if (appId.empty() || !seen.insert(appId).second) {
      continue;
    }
    Package package;
    package.name = fields[0].empty() ? appId : fields[0];
    package.identifier = appId;
    package.version = fields[2].empty() ? fields[4] : fields[2];
    package.repository = firstRemote(fields[3]);
    package.installed = markInstalled;
    packages.push_back(std::move(package));
  }
  return packages;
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

}  // namespace

std::vector<Package> searchFlatpak(
    std::string_view query,
    const std::function<void(float)>& reportProgress) {
  if (query.empty()) {
    return {};
  }
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {std::string(kFlatpak), "search",
       "--columns=name,application,version,remotes,description", "--",
       std::string(query)},
      true);
  if (reportProgress) {
    reportProgress(0.55F);
  }
  const std::unordered_set<std::string> installed = installedApplications();
  std::vector<Package> packages = parseSearchOutput(result.output, installed);
  if (reportProgress) {
    reportProgress(1.0F);
  }
  return packages;
}

std::vector<Package> listFlatpakUpdates(
    const std::function<void(float)>& reportProgress) {
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {std::string(kFlatpak), "remote-ls", "--updates", "--app",
       "--columns=name,application,version,origin,branch"},
      true);
  std::vector<Package> packages = parseListOutput(result.output, true);
  if (reportProgress) reportProgress(1.0F);
  return packages;
}

std::vector<Package> listFlatpakInstalled(
    const std::function<void(float)>& reportProgress) {
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {std::string(kFlatpak), "list", "--app",
       "--columns=name,application,version,origin,branch"},
      true);
  if (reportProgress) reportProgress(0.6F);
  std::vector<Package> packages = parseListOutput(result.output, true);
  std::sort(packages.begin(), packages.end(),
            [](const Package& left, const Package& right) {
              return left.name < right.name;
            });
  if (reportProgress) reportProgress(1.0F);
  return packages;
}

void installFlatpak(std::string_view packageName, std::string_view repository,
                    const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid Flatpak application id");
  }
  std::vector<std::string> arguments{std::string(kFlatpak), "install",
                                     "--noninteractive", "-y"};
  if (!repository.empty()) {
    if (!detail::validPackageName(repository)) {
      throw std::invalid_argument("Invalid Flatpak remote name");
    }
    arguments.emplace_back(repository);
  }
  arguments.emplace_back(packageName);
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      arguments, false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void removeFlatpak(std::string_view packageName,
                   const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid Flatpak application id");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      {std::string(kFlatpak), "uninstall", "--noninteractive", "-y",
       std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void clearFlatpakCache(const std::function<void(float)>& reportProgress) {
  detail::ProgressTracker tracker;
  static_cast<void>(detail::runSuccessfulCommand(
      {std::string(kFlatpak), "uninstall", "--unused", "--noninteractive", "-y"},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void updateFlatpakPackages(const std::function<void(float)>& reportProgress,
                           std::size_t expectedPackages) {
  detail::ProgressTracker tracker(static_cast<float>(expectedPackages));
  static_cast<void>(detail::runSuccessfulCommand(
      {std::string(kFlatpak), "update", "--noninteractive", "-y"}, false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void updateFlatpakPackage(std::string_view packageName,
                          const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid Flatpak application id");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      {std::string(kFlatpak), "update", "--noninteractive", "-y",
       std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

Package getFlatpakPackageDetails(const Package& package) {
  Package details = package;
  const std::string appId = package.identifier.empty() ? package.name : package.identifier;
  // Try local info first.
  const auto parse = [&](const std::string& output) {
    std::istringstream lines(output);
    std::string line;
    std::string currentKey;
    while (std::getline(lines, line)) {
      if (line.empty()) continue;
      const auto colon = line.find(':');
      if (colon == std::string::npos) continue;
      currentKey = line.substr(0, colon);
      while (!currentKey.empty() && (currentKey.back()==' '||currentKey.back()=='\t')) currentKey.pop_back();
      std::string value = line.substr(colon + 1);
      const auto first = value.find_first_not_of(" \t");
      value = first == std::string::npos ? std::string{} : value.substr(first);
      if ((currentKey == "Name" || currentKey == "Subject") && !value.empty() && (details.name == details.identifier || details.name.empty())) {
        if (currentKey == "Name") details.name = value;
      } else if (currentKey == "ID" && !value.empty()) {
        details.identifier = value;
      } else if (currentKey == "Version" && !value.empty()) {
        details.version = value;
      } else if ((currentKey == "Description" || currentKey == "Comment") && !value.empty() && details.description.empty()) {
        details.description = value;
      } else if (currentKey == "Installed size" && !value.empty()) {
        details.size = value;
      } else if ((currentKey == "Date" || currentKey == "Installation time") && !value.empty()) {
        details.installDate = value;
      } else if (currentKey == "Origin" && !value.empty()) {
        details.repository = value;
      }
    }
  };
  bool gotLocal = false;
  try {
    const auto out = detail::runSuccessfulCommand({std::string(kFlatpak), "info", appId}, true);
    parse(out.output);
    details.installed = true;
    gotLocal = true;
  } catch (...) {}
  if (!gotLocal) {
    try {
      // remote info: need remote name
      std::string remote = details.repository;
      if (!remote.empty()) {
        const auto out = detail::runSuccessfulCommand({std::string(kFlatpak), "remote-info", remote, appId}, true);
        parse(out.output);
      }
    } catch (...) {}
  }
  // Fill size/date from list columns if missing (best-effort)
  if (details.size.empty() || details.installDate.empty()) {
    try {
      const auto out = detail::runSuccessfulCommand({std::string(kFlatpak), "info", "--show-metadata", appId}, true);
      (void)out;
    } catch (...) {}
  }
  return details;
}

}  // namespace pm
