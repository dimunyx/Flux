#include "pm/dnf/dnf.hpp"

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

constexpr std::string_view kQuerySeparator = "|";

struct QueryFields {
  std::string name;
  std::string version;
  std::string description;
  std::string repository;
};

// Splits one line of "name|evr|summary|repository" output. The repository
// field is optional so query formats without it still parse.
bool splitQueryLine(const std::string &line, QueryFields &fields) {
  const std::size_t first = line.find(kQuerySeparator);
  if (first == std::string::npos) {
    return false;
  }
  const std::size_t second = line.find(kQuerySeparator, first + 1);
  if (second == std::string::npos) {
    return false;
  }
  const std::size_t third = line.find(kQuerySeparator, second + 1);
  fields.name = line.substr(0, first);
  fields.version = line.substr(first + 1, second - first - 1);
  fields.description =
      line.substr(second + 1, third == std::string::npos
                                  ? std::string::npos
                                  : third - second - 1);
  fields.repository =
      third == std::string::npos ? std::string{} : line.substr(third + 1);
  // Packages installed from the local system have no origin repository.
  if (fields.repository == "@System") {
    fields.repository.clear();
  }
  return !fields.name.empty();
}

std::vector<Package> parseQueryOutput(const std::string &output) {
  std::vector<Package> packages;
  std::istringstream lines(output);
  std::string line;
  while (std::getline(lines, line)) {
    QueryFields fields;
    if (!splitQueryLine(line, fields)) {
      continue;
    }
    Package package;
    package.name = std::move(fields.name);
    package.version = std::move(fields.version);
    package.description = std::move(fields.description);
    package.repository = std::move(fields.repository);
    packages.push_back(std::move(package));
  }
  return packages;
}

std::unordered_set<std::string> installedPackages() {
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {"/usr/bin/rpm", "-qa", "--qf", "%{NAME}\\n"});
  std::istringstream lines(result.output);
  std::unordered_set<std::string> names;
  std::string name;
  while (lines >> name) {
    names.insert(name);
  }
  return names;
}

std::function<void(std::string_view)> progressReporter(
    const std::function<void(float)> &reportProgress,
    detail::ProgressTracker &tracker) {
  if (!reportProgress) {
    return {};
  }
  return [&reportProgress, &tracker](std::string_view line) {
    tracker.consume(line);
    reportProgress(tracker.value());
  };
}

} // namespace

std::vector<Package>
searchDnf(std::string_view query,
          const std::function<void(float)> &reportProgress) {
  if (query.empty()) {
    return {};
  }
  std::string packageSpec = "*" + std::string(query) + "*";
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {"/usr/bin/dnf", "repoquery", "--available", "--latest-limit=1",
       "--queryformat=%{name}|%{evr}|%{summary}|%{repoid}", "--", packageSpec},
      true);
  if (reportProgress) {
    reportProgress(0.55F);
  }
  std::vector<Package> packages = parseQueryOutput(result.output);
  const std::unordered_set<std::string> installed = installedPackages();
  if (reportProgress) {
    reportProgress(0.9F);
  }
  for (Package &package : packages) {
    package.installed = installed.contains(package.name);
  }
  return packages;
}

std::vector<Package> listDnfUpdates(
    const std::function<void(float)> &reportProgress) {
  const std::vector<std::string> arguments{
      "/usr/bin/dnf", "repoquery", "--upgrades", "--latest-limit=1",
      "--queryformat=%{name}|%{evr}|%{summary}|%{repoid}"};
  detail::CommandResult result;
  try {
    // Refresh the metadata first so freshly published updates are visible,
    // matching what `dnf upgrade` would find.
    std::vector<std::string> refreshed = arguments;
    refreshed.insert(refreshed.begin() + 2, "--refresh");
    result = detail::runSuccessfulCommand(refreshed, true);
  } catch (...) {
    // The metadata cache may not be writable without privileges; fall back to
    // the cached copy instead of failing the whole update check.
    result = detail::runSuccessfulCommand(arguments, true);
  }
  std::vector<Package> packages = parseQueryOutput(result.output);
  for (Package &package : packages) {
    package.installed = true;
  }
  if (reportProgress) reportProgress(1.0F);
  return packages;
}

std::vector<Package> listDnfInstalled(
    const std::function<void(float)> &reportProgress) {
  std::vector<Package> packages;
  bool parsed = false;
  try {
    const detail::CommandResult result = detail::runSuccessfulCommand(
        {"/usr/bin/dnf", "repoquery", "--installed",
         "--queryformat=%{name}|%{evr}|%{summary}|%{from_repo}"},
        true);
    packages = parseQueryOutput(result.output);
    parsed = true;
  } catch (...) {
    parsed = false;
  }
  if (!parsed) {
    const detail::CommandResult result = detail::runSuccessfulCommand(
        {"/usr/bin/rpm", "-qa", "--qf", "%{NAME}|%{EVR}|%{SUMMARY}\n"});
    packages = parseQueryOutput(result.output);
  }
  if (reportProgress) reportProgress(0.6F);
  for (Package &package : packages) {
    package.installed = true;
  }
  std::sort(packages.begin(), packages.end(),
            [](const Package &left, const Package &right) {
              return left.name < right.name;
            });
  if (reportProgress) reportProgress(1.0F);
  return packages;
}

void installDnf(std::string_view packageName,
                const std::function<void(float)> &reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/dnf", "install", "-y", "--",
       std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void removeDnf(std::string_view packageName,
               const std::function<void(float)> &reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/dnf", "remove", "-y", "--",
       std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void clearDnfCache(const std::function<void(float)> &reportProgress) {
  detail::ProgressTracker tracker;
  static_cast<void>(detail::runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/dnf", "clean", "all"}, false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void updateDnfPackages(const std::function<void(float)> &reportProgress,
                       std::size_t expectedPackages) {
  detail::ProgressTracker tracker(static_cast<float>(expectedPackages));
  static_cast<void>(detail::runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/dnf", "upgrade", "-y"}, false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void updateDnfPackage(std::string_view packageName,
                      const std::function<void(float)> &reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/dnf", "upgrade", "-y", "--",
       std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

Package getDnfPackageDetails(const Package& package) {
  Package details = package;
  const std::string name = package.identifier.empty() ? package.name : package.identifier;
  auto parse = [&](const std::string& output) {
    std::istringstream lines(output);
    std::string line;
    std::string currentKey;
    while (std::getline(lines, line)) {
      if (line.empty()) continue;
      const auto colon = line.find(':');
      if (colon != std::string::npos && (line.empty() || line[0] != ' ' || currentKey.empty() || line.find(" : ") != std::string::npos)) {
        currentKey = line.substr(0, colon);
        while (!currentKey.empty() && (currentKey.back()==' '||currentKey.back()=='\t')) currentKey.pop_back();
        std::string value = line.substr(colon + 1);
        const auto first = value.find_first_not_of(" \t");
        value = first == std::string::npos ? std::string{} : value.substr(first);
        if (currentKey == "Name" && !value.empty()) details.name = value;
        else if ((currentKey == "Version" || currentKey == "Version      " ) && !value.empty()) details.version = value;
        else if (currentKey == "Description" && !value.empty()) details.description = value;
        else if (currentKey == "Summary" && details.description.empty() && !value.empty()) details.description = value;
        else if ((currentKey == "Installed Size" || currentKey == "Size" || currentKey == "Download size") && details.size.empty() && !value.empty()) details.size = value;
        else if ((currentKey == "Install Date" || currentKey == "Install Date  " ) && !value.empty()) details.installDate = value;
        else if (currentKey == "Repository" && !value.empty() && value != "@System") details.repository = value;
        else if (currentKey == "From repo" && !value.empty()) details.repository = value;
      } else if (currentKey == "Description" && !line.empty() && line[0] == ' ') {
        const auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos) details.description += " " + line.substr(first);
      }
    }
  };
  try {
    const auto out = detail::runSuccessfulCommand({"/usr/bin/dnf","info","-y","--",name}, true);
    parse(out.output);
  } catch (...) {
    try {
      const auto out = detail::runSuccessfulCommand({"/usr/bin/dnf","repoquery","--info","--",name}, true);
      parse(out.output);
    } catch (...) {}
  }
  // normalize version with release if only version captured
  return details;
}

} // namespace pm
