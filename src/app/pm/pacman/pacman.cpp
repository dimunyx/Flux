#include "pm/pacman/pacman.hpp"

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "pm/progress.hpp"

namespace pm {

namespace {

struct CommandResult {
  std::string output;
  int exitCode = 0;
};

CommandResult runCommand(
    const std::vector<std::string>& arguments,
    const std::function<void(std::string_view)>& onOutputLine = {}) {
  if (arguments.empty()) {
    throw std::invalid_argument("Cannot run an empty command");
  }
  if (access(arguments.front().c_str(), X_OK) == -1) {
    throw std::runtime_error("Required command is unavailable: " + arguments.front());
  }

  std::vector<char*> argv;
  argv.reserve(arguments.size() + 1);
  for (const std::string& argument : arguments) {
    argv.push_back(const_cast<char*>(argument.c_str()));
  }
  argv.push_back(nullptr);

  int outputPipe[2];
  if (pipe(outputPipe) == -1) {
    throw std::runtime_error("Failed to create a pipe for the package manager");
  }

  const pid_t child = fork();
  if (child == -1) {
    close(outputPipe[0]);
    close(outputPipe[1]);
    throw std::runtime_error("Failed to start the package manager process");
  }

  if (child == 0) {
    close(outputPipe[0]);
    if (dup2(outputPipe[1], STDOUT_FILENO) == -1 ||
        dup2(outputPipe[1], STDERR_FILENO) == -1) {
      _exit(126);
    }
    close(outputPipe[1]);

    const int nullInput = open("/dev/null", O_RDONLY);
    if (nullInput == -1 || dup2(nullInput, STDIN_FILENO) == -1) {
      _exit(126);
    }
    close(nullInput);

    execv(argv[0], argv.data());
    constexpr char errorMessage[] = "Failed to execute the requested command\n";
    static_cast<void>(write(STDERR_FILENO, errorMessage, sizeof(errorMessage) - 1));
    _exit(127);
  }

  close(outputPipe[1]);
  CommandResult result;
  std::string pendingLine;
  const auto flushLines = [&] {
    if (!onOutputLine) {
      return;
    }
    std::size_t position = 0;
    while ((position = pendingLine.find('\n')) != std::string::npos) {
      onOutputLine(std::string_view(pendingLine).substr(0, position));
      pendingLine.erase(0, position + 1);
    }
  };
  std::array<char, 4096> buffer{};
  while (true) {
    const ssize_t count = read(outputPipe[0], buffer.data(), buffer.size());
    if (count > 0) {
      result.output.append(buffer.data(), static_cast<size_t>(count));
      if (onOutputLine) {
        pendingLine.append(buffer.data(), static_cast<size_t>(count));
        flushLines();
      }
    } else if (count == 0) {
      break;
    } else if (errno != EINTR) {
      close(outputPipe[0]);
      int ignoredStatus = 0;
      static_cast<void>(waitpid(child, &ignoredStatus, 0));
      throw std::runtime_error("Failed to read package manager output");
    }
  }
  if (onOutputLine && !pendingLine.empty()) {
    onOutputLine(pendingLine);
  }
  close(outputPipe[0]);

  int status = 0;
  while (waitpid(child, &status, 0) == -1) {
    if (errno != EINTR) {
      throw std::runtime_error("Failed to wait for the package manager process");
    }
  }

  if (WIFEXITED(status)) {
    result.exitCode = WEXITSTATUS(status);
  } else {
    result.exitCode = 128;
  }
  return result;
}

// Query commands such as `pacman -Qu` and `pacman -Ss` exit with status 1 and
// print nothing when they have no results. That is a normal empty result, not a
// failure, so `allowNoMatches` turns it into a successful empty output.
bool isEmptyQueryResult(const CommandResult& result) {
  return result.exitCode == 1 &&
         std::all_of(result.output.begin(), result.output.end(),
                     [](unsigned char character) { return std::isspace(character); });
}

CommandResult runSuccessfulCommand(
    const std::vector<std::string>& arguments, bool allowNoMatches = false,
    const std::function<void(std::string_view)>& onOutputLine = {}) {
  CommandResult result = runCommand(arguments, onOutputLine);
  if (allowNoMatches && isEmptyQueryResult(result)) {
    result.output.clear();
    result.exitCode = 0;
    return result;
  }
  if (result.exitCode != 0) {
    std::string details = result.output;
    while (!details.empty() && std::isspace(static_cast<unsigned char>(details.back()))) {
      details.pop_back();
    }
    if (details.empty()) {
      details = "process exited with status " + std::to_string(result.exitCode);
    }
    throw std::runtime_error(details);
  }
  return result;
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

bool validPackageName(std::string_view name) {
  if (name.empty() || name.front() == '-') {
    return false;
  }
  return std::all_of(name.begin(), name.end(), [](unsigned char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '@' ||
           character == '.' || character == '_' || character == '+' || character == '-';
  });
}

std::unordered_set<std::string> installedPackages() {
  const CommandResult result = runSuccessfulCommand({"/usr/bin/pacman", "-Q"});
  std::istringstream lines(result.output);
  std::unordered_set<std::string> names;
  std::string name;
  std::string version;
  while (lines >> name >> version) {
    names.insert(name);
  }
  return names;
}

// `pacman -Sl` lists every package in the sync databases as
// "repository name version". Installed packages that are missing from that
// list are foreign (AUR, local builds), so they are reported as "local".
std::unordered_map<std::string, std::string> syncRepositories() {
  std::unordered_map<std::string, std::string> repositories;
  CommandResult result;
  try {
    result = runSuccessfulCommand({"/usr/bin/pacman", "-Sl"}, true);
  } catch (...) {
    // The sync databases may be missing entirely; fall back to no repository
    // information instead of failing the whole listing.
    return repositories;
  }
  std::istringstream lines(result.output);
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream fields(line);
    std::string repository;
    std::string name;
    std::string version;
    if (fields >> repository >> name >> version) {
      repositories.emplace(std::move(name), std::move(repository));
    }
  }
  return repositories;
}

std::string repositoryOf(const std::unordered_map<std::string, std::string>& repositories,
                         const std::string& name) {
  const auto found = repositories.find(name);
  return found == repositories.end() ? std::string("local") : found->second;
}

// checkupdates refreshes the sync databases in a temporary copy, so it sees
// updates that a plain `pacman -Qu` misses while the local databases are stale.
// It exits with status 2 when everything is up to date.
bool parseUpdateLines(const std::string& output, std::vector<Package>& packages) {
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
    package.installed = true;
    packages.push_back(std::move(package));
  }
  return !packages.empty();
}

}  // namespace

std::vector<Package> searchPacman(
    std::string_view query,
    const std::function<void(float)>& reportProgress) {
  if (query.empty()) {
    return {};
  }

  const CommandResult result =
      runSuccessfulCommand({"/usr/bin/pacman", "-Ss", "--", std::string(query)}, true);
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
      const size_t separator = repositoryAndName.find('/');
      if (separator == std::string::npos || separator + 1 >= repositoryAndName.size()) {
        continue;
      }
      package.repository = repositoryAndName.substr(0, separator);
      package.name = repositoryAndName.substr(separator + 1);
      package.installed = installed.contains(package.name);
      packages.push_back(std::move(package));
    } else if (!packages.empty()) {
      const size_t first = line.find_first_not_of(" \t");
      if (first != std::string::npos) {
        packages.back().description = line.substr(first);
      }
    }
  }
  return packages;
}

std::vector<Package> listPacmanUpdates(
    const std::function<void(float)>& reportProgress) {
  std::vector<Package> packages;
  bool refreshed = false;
  if (access("/usr/bin/checkupdates", X_OK) == 0) {
    const CommandResult result = runCommand({"/usr/bin/checkupdates"});
    // checkupdates returns 0 when updates are available and 2 when the system
    // is up to date; any other status means the refresh failed.
    if (result.exitCode == 0) {
      refreshed = parseUpdateLines(result.output, packages);
    } else if (result.exitCode == 2) {
      packages.clear();
      refreshed = true;
    }
  }
  if (!refreshed) {
    const CommandResult result =
        runSuccessfulCommand({"/usr/bin/pacman", "-Qu"}, true);
    static_cast<void>(parseUpdateLines(result.output, packages));
  }
  if (!packages.empty()) {
    const std::unordered_map<std::string, std::string> repositories =
        syncRepositories();
    for (Package& package : packages) {
      package.repository = repositoryOf(repositories, package.name);
    }
  }
  if (reportProgress) reportProgress(1.0F);
  return packages;
}

std::vector<Package> listPacmanInstalled(
    const std::function<void(float)>& reportProgress) {
  const CommandResult result = runSuccessfulCommand({"/usr/bin/pacman", "-Q"});
  if (reportProgress) reportProgress(0.5F);
  const std::unordered_map<std::string, std::string> repositories =
      syncRepositories();
  if (reportProgress) reportProgress(0.9F);
  std::vector<Package> packages;
  std::istringstream lines(result.output);
  std::string name;
  std::string version;
  while (lines >> name >> version) {
    Package package;
    package.name = std::move(name);
    package.version = std::move(version);
    package.repository = repositoryOf(repositories, package.name);
    package.installed = true;
    packages.push_back(std::move(package));
  }
  std::sort(packages.begin(), packages.end(),
            [](const Package& left, const Package& right) {
              return left.name < right.name;
            });
  if (reportProgress) reportProgress(1.0F);
  return packages;
}

void installPacman(std::string_view packageName,
                   const std::function<void(float)>& reportProgress) {
  if (!validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/pacman", "--sync", "--noconfirm", "--needed", "--",
       std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void removePacman(std::string_view packageName,
                  const std::function<void(float)>& reportProgress) {
  if (!validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/pacman", "--remove", "--noconfirm", "--",
       std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void clearPacmanCache(const std::function<void(float)>& reportProgress) {
  detail::ProgressTracker tracker;
  static_cast<void>(runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/find", "/var/cache/pacman/pkg", "-mindepth", "1",
       "-maxdepth", "1", "-exec", "/usr/bin/rm", "-rf", "--", "{}", "+"},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void updatePacmanPackages(const std::function<void(float)>& reportProgress,
                          std::size_t expectedPackages) {
  detail::ProgressTracker tracker(static_cast<float>(expectedPackages));
  static_cast<void>(runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/pacman", "--sync", "--refresh", "--sysupgrade",
       "--noconfirm"},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

void updatePacmanPackage(std::string_view packageName,
                         const std::function<void(float)>& reportProgress) {
  if (!validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(runSuccessfulCommand(
      {"/usr/bin/pkexec", "/usr/bin/pacman", "--sync", "--noconfirm",
       "--needed", "--", std::string(packageName)},
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) reportProgress(1.0F);
}

Package getPacmanPackageDetails(const Package& package) {
  Package details = package;
  const std::string name = package.identifier.empty() ? package.name : package.identifier;
  auto parse = [&](const std::string& output) {
    std::istringstream lines(output);
    std::string line;
    std::string currentKey;
    while (std::getline(lines, line)) {
      if (line.empty()) continue;
      const auto colon = line.find(':');
      if (colon != std::string::npos) {
        currentKey = line.substr(0, colon);
        while (!currentKey.empty() && (currentKey.back()==' ' || currentKey.back()=='\t')) currentKey.pop_back();
        std::string value = line.substr(colon + 1);
        const auto first = value.find_first_not_of(" \t");
        value = first == std::string::npos ? std::string{} : value.substr(first);

        const bool keyName = (currentKey == "Name" || currentKey == "Имя");
        const bool keyVersion = (currentKey == "Version" || currentKey == "Версия");
        const bool keyDesc = (currentKey == "Description" || currentKey == "Описание");
        const bool keyInstalledSize = (currentKey == "Installed Size" || currentKey == "Установленный размер");
        const bool keyDownloadSize = (currentKey == "Download Size" || currentKey == "Размер загрузки");
        const bool keyInstallDate = (currentKey == "Install Date" || currentKey == "Дата установки");
        const bool keyBuildDate = (currentKey == "Build Date" || currentKey == "Дата сборки");
        const bool keyRepo = (currentKey == "Repository" || currentKey == "Репозиторий");

        if (keyName && !value.empty()) {
          details.name = value;
        } else if (keyVersion && !value.empty()) {
          details.version = value;
        } else if (keyDesc && !value.empty()) {
          details.description = value;
        } else if (keyInstalledSize && !value.empty()) {
          details.size = value; // prefer installed size
        } else if (keyDownloadSize && details.size.empty() && !value.empty()) {
          details.size = value;
        } else if (keyInstallDate && !value.empty() && value != "None") {
          details.installDate = value; // prefer install date
        } else if (keyBuildDate && details.installDate.empty() && !value.empty()) {
          details.installDate = value;
        } else if (keyRepo && !value.empty() && value != "None") {
          details.repository = value;
        }
      } else if ((currentKey == "Description" || currentKey == "Описание") &&
                 !line.empty() && line[0] == ' ') {
        const auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos) details.description += " " + line.substr(first);
      }
    }
  };
  try {
    const auto local = runSuccessfulCommand({"/usr/bin/pacman", "-Qi", "--", name}, true);
    parse(local.output);
    details.installed = true;
  } catch (...) {
    try {
      const auto sync = runSuccessfulCommand({"/usr/bin/pacman", "-Si", name}, true);
      parse(sync.output);
    } catch (...) {}
  }
  return details;
}

}  // namespace pm
