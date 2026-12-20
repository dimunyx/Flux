#include "pm/apt/apt.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <initializer_list>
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

constexpr std::string_view kAptCache = "/usr/bin/apt-cache";
constexpr std::string_view kAptGet = "/usr/bin/apt-get";
constexpr std::string_view kDpkgQuery = "/usr/bin/dpkg-query";
constexpr std::string_view kPkexec = "/usr/bin/pkexec";
constexpr std::string_view kEnv = "/usr/bin/env";

std::string_view trimWhitespace(std::string_view text) {
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

// APT reports sizes in KiB for installed packages and in bytes for archive
// downloads; both are rendered the same way pacman and DNF sizes are.
std::string humanSize(std::string_view value, bool kibibytes) {
  value = trimWhitespace(value);
  unsigned long long amount = 0;
  const auto parsed =
      std::from_chars(value.data(), value.data() + value.size(), amount);
  if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
    return std::string(value);
  }
  std::ostringstream output;
  if (kibibytes) {
    if (amount >= 1024ULL) {
      output << std::fixed << std::setprecision(1)
             << static_cast<double>(amount) / 1024.0 << " MiB";
    } else {
      output << amount << " KiB";
    }
    return output.str();
  }
  if (amount >= 1024ULL * 1024ULL) {
    output << std::fixed << std::setprecision(1)
           << static_cast<double>(amount) / (1024.0 * 1024.0) << " MiB";
  } else if (amount >= 1024ULL) {
    output << std::fixed << std::setprecision(1)
           << static_cast<double>(amount) / 1024.0 << " KiB";
  } else {
    output << amount << " B";
  }
  return output.str();
}

// apt-cache treats the query as a regular expression. Escaping metacharacters
// turns the user's text into a literal substring match and keeps a stray "["
// or "(" from failing the whole search.
std::string escapeRegex(std::string_view query) {
  constexpr std::string_view kSpecial = R"(\.^$*+?()[]{}|)";
  std::string escaped;
  escaped.reserve(query.size());
  for (const char character : query) {
    if (kSpecial.find(character) != std::string_view::npos) {
      escaped.push_back('\\');
    }
    escaped.push_back(character);
  }
  return escaped;
}

std::unordered_set<std::string> installedPackages() {
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {std::string(kDpkgQuery), "-W", "-f",
       "${Package}\\t${db:Status-Abbrev}\\n"});
  std::istringstream lines(result.output);
  std::string line;
  std::unordered_set<std::string> names;
  while (std::getline(lines, line)) {
    const std::size_t separator = line.find('\t');
    if (separator == std::string::npos) {
      continue;
    }
    const std::string_view status =
        std::string_view(line).substr(separator + 1);
    // "ii" means the package is installed and configured; anything else
    // (config-files, half-installed, not-installed) is not usable.
    if (status.size() < 2 || status[0] != 'i' || status[1] != 'i') {
      continue;
    }
    names.emplace(line.substr(0, separator));
  }
  return names;
}

// apt-cache show reports the description in the active translation as
// "Description-ru" (or "Description-en") instead of plain "Description".
// "Description-md5" is a checksum, not text.
bool isDescriptionKey(std::string_view key) {
  return key == "Description" ||
         (key.starts_with("Description-") && key != "Description-md5");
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

// Every privileged call goes through pkexec and forces a non-interactive
// debconf frontend so maintainer scripts never block on a prompt.
std::vector<std::string> privilegedApt(
    std::initializer_list<std::string_view> arguments) {
  std::vector<std::string> command{std::string(kPkexec), std::string(kEnv),
                                   "DEBIAN_FRONTEND=noninteractive",
                                   std::string(kAptGet)};
  for (const std::string_view argument : arguments) {
    command.emplace_back(argument);
  }
  return command;
}

std::string installDateOf(const std::string& name) {
  namespace fs = std::filesystem;
  std::error_code error;
  const fs::path infoDirectory = "/var/lib/dpkg/info";
  fs::path listPath = infoDirectory / (name + ".list");
  if (!fs::exists(listPath, error)) {
    // Multi-arch packages are tracked as "name:architecture.list".
    listPath.clear();
    error.clear();
    for (fs::directory_iterator iterator(infoDirectory, error), end;
         !error && iterator != end; iterator.increment(error)) {
      const std::string filename = iterator->path().filename().string();
      if (filename.size() > name.size() + 1 &&
          filename.compare(0, name.size() + 1, name + ":") == 0 &&
          filename.ends_with(".list")) {
        listPath = iterator->path();
        break;
      }
    }
  }
  if (listPath.empty()) {
    return {};
  }
  const fs::file_time_type written = fs::last_write_time(listPath, error);
  if (error) {
    return {};
  }
  const auto systemTime =
      std::chrono::time_point_cast<std::chrono::system_clock::duration>(
          written - fs::file_time_type::clock::now() +
          std::chrono::system_clock::now());
  const std::time_t seconds = std::chrono::system_clock::to_time_t(systemTime);
  std::tm local{};
  if (localtime_r(&seconds, &local) == nullptr) {
    return {};
  }
  char buffer[32];
  if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &local) == 0) {
    return {};
  }
  return buffer;
}

// `apt list --upgradable` prints
//   name/repository version architecture [upgradable from: old-version]
// and also writes an unstable-CLI warning to stderr, which is merged into the
// captured output. Lines without a "name/repository" prefix are skipped.
std::vector<Package> parseUpgradableOutput(const std::string& output) {
  std::vector<Package> packages;
  std::istringstream lines(output);
  std::string line;
  while (std::getline(lines, line)) {
    const std::size_t slash = line.find('/');
    if (slash == std::string::npos || slash == 0) {
      continue;
    }
    const std::string name = line.substr(0, slash);
    std::istringstream fields(line.substr(slash + 1));
    std::string repository;
    std::string version;
    std::string architecture;
    if (!(fields >> repository >> version >> architecture)) {
      continue;
    }
    std::string installedVersion;
    std::string rest;
    std::getline(fields, rest);
    constexpr std::string_view kMarker = "upgradable from:";
    const std::size_t position = rest.find(kMarker);
    if (position != std::string::npos) {
      std::string_view value(rest);
      value.remove_prefix(position + kMarker.size());
      const std::size_t close = value.find(']');
      if (close != std::string_view::npos) {
        value = value.substr(0, close);
      }
      installedVersion = std::string(trimWhitespace(value));
    }
    // A package can be offered by several origins ("bookworm,bookworm-updates");
    // keep the first one for display.
    if (const std::size_t comma = repository.find(',');
        comma != std::string::npos) {
      repository.resize(comma);
    }
    Package package;
    package.name = name;
    package.repository = std::move(repository);
    package.version =
        installedVersion.empty() ? version : installedVersion + " → " + version;
    package.installed = true;
    packages.push_back(std::move(package));
  }
  return packages;
}

}  // namespace

std::vector<Package> searchApt(
    std::string_view query,
    const std::function<void(float)>& reportProgress) {
  if (query.empty() || query.front() == '-') {
    return {};
  }
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {std::string(kAptCache), "search", "--", escapeRegex(query)}, true);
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
    // apt-cache search prints one "name - description" line per package.
    const std::size_t separator = line.find(" - ");
    Package package;
    if (separator == std::string::npos) {
      package.name = std::string(trimWhitespace(line));
    } else {
      package.name = std::string(trimWhitespace(
          std::string_view(line).substr(0, separator)));
      package.description =
          std::string(trimWhitespace(std::string_view(line).substr(separator + 3)));
    }
    if (package.name.empty()) {
      continue;
    }
    package.installed = installed.contains(package.name);
    packages.push_back(std::move(package));
  }
  if (reportProgress) {
    reportProgress(1.0F);
  }
  return packages;
}

std::vector<Package> listAptUpdates(
    const std::function<void(float)>& reportProgress) {
  // Refreshing the package lists needs root, so this only reports updates
  // that the most recent `apt-get update` has already discovered.
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {"/usr/bin/apt", "list", "--upgradable"}, true);
  std::vector<Package> packages = parseUpgradableOutput(result.output);
  if (reportProgress) {
    reportProgress(1.0F);
  }
  return packages;
}

std::vector<Package> listAptInstalled(
    const std::function<void(float)>& reportProgress) {
  const detail::CommandResult result = detail::runSuccessfulCommand(
      {std::string(kDpkgQuery), "-W", "-f",
       "${Package}\\t${Version}\\t${Installed-Size}\\t${db:Status-Abbrev}\\t"
       "${binary:Summary}\\n"});
  if (reportProgress) {
    reportProgress(0.6F);
  }
  std::vector<Package> packages;
  std::istringstream lines(result.output);
  std::string line;
  while (std::getline(lines, line)) {
    // The first four fields are tab separated; the summary keeps the rest of
    // the line so tabs inside it cannot shift the other columns.
    std::string_view remaining(line);
    std::string_view fields[4];
    bool complete = true;
    for (std::string_view& field : fields) {
      const std::size_t separator = remaining.find('\t');
      if (separator == std::string_view::npos) {
        complete = false;
        break;
      }
      field = remaining.substr(0, separator);
      remaining.remove_prefix(separator + 1);
    }
    if (!complete) {
      continue;
    }
    if (fields[3].size() < 2 || fields[3][0] != 'i' || fields[3][1] != 'i') {
      continue;
    }
    Package package;
    package.name = std::string(fields[0]);
    package.version = std::string(fields[1]);
    if (!fields[2].empty()) {
      package.size = humanSize(fields[2], true);
    }
    package.description = std::string(remaining);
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

void installApt(std::string_view packageName,
                const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      privilegedApt({"install", "-y", std::string(packageName)}), false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

void removeApt(std::string_view packageName,
               const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      privilegedApt({"remove", "-y", std::string(packageName)}), false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

void clearAptCache(const std::function<void(float)>& reportProgress) {
  detail::ProgressTracker tracker;
  static_cast<void>(detail::runSuccessfulCommand(
      privilegedApt({"clean"}), false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

void updateAptPackages(const std::function<void(float)>& reportProgress,
                       std::size_t expectedPackages) {
  detail::ProgressTracker tracker(static_cast<float>(expectedPackages));
  static_cast<void>(detail::runSuccessfulCommand(
      privilegedApt({"update"}), false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    // Refreshing the lists is only the first half of an upgrade; keep the bar
    // moving forward without letting it jump backwards.
    reportProgress(std::max(tracker.value(), 0.5F));
  }
  static_cast<void>(detail::runSuccessfulCommand(
      privilegedApt({"upgrade", "-y"}), false,
      progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

void updateAptPackage(std::string_view packageName,
                      const std::function<void(float)>& reportProgress) {
  if (!detail::validPackageName(packageName)) {
    throw std::invalid_argument("Invalid package name");
  }
  detail::ProgressTracker tracker(1.0F);
  static_cast<void>(detail::runSuccessfulCommand(
      privilegedApt(
          {"install", "--only-upgrade", "-y", std::string(packageName)}),
      false, progressReporter(reportProgress, tracker)));
  if (reportProgress) {
    reportProgress(1.0F);
  }
}

Package getAptPackageDetails(const Package& package) {
  Package details = package;
  const std::string name =
      package.identifier.empty() ? package.name : package.identifier;
  if (name.empty() || name.front() == '-') {
    return details;
  }
  const auto parse = [&](const std::string& output) {
    std::istringstream lines(output);
    std::string line;
    std::string currentKey;
    bool sawVersion = false;
    bool sawDescription = false;
    while (std::getline(lines, line)) {
      if (line.empty()) {
        // `apt-cache show` prints one stanza per available version; only the
        // first (the candidate) is relevant here.
        if (sawVersion) {
          break;
        }
        continue;
      }
      if (line.front() == ' ' || line.front() == '\t') {
        if (isDescriptionKey(currentKey) && sawDescription) {
          const std::string_view value = trimWhitespace(line);
          // A lone "." marks a paragraph break inside the long description.
          if (!value.empty() && value != ".") {
            details.description += " ";
            details.description += value;
          }
        }
        continue;
      }
      const std::size_t colon = line.find(':');
      if (colon == std::string::npos) {
        continue;
      }
      currentKey = line.substr(0, colon);
      const std::string_view value = trimWhitespace(
          std::string_view(line).substr(colon + 1));
      if (currentKey == "Package" && !value.empty()) {
        details.name = value;
      } else if (currentKey == "Version" && !value.empty()) {
        details.version = value;
        sawVersion = true;
      } else if (currentKey == "Installed-Size" && !value.empty() &&
                 details.size.empty()) {
        details.size = humanSize(value, true);
      } else if (currentKey == "Size" && !value.empty() &&
                 details.size.empty()) {
        details.size = humanSize(value, false);
      } else if (isDescriptionKey(currentKey) && !value.empty()) {
        if (sawDescription) {
          details.description += " ";
          details.description += value;
        } else {
          details.description = value;
          sawDescription = true;
        }
      } else if (currentKey == "Status" &&
                 value.find("installed") != std::string_view::npos) {
        details.installed = true;
      }
    }
  };
  try {
    // Installed packages carry their real installed size and status here.
    const detail::CommandResult local =
        detail::runSuccessfulCommand({std::string(kDpkgQuery), "-s", name},
                                     true);
    parse(local.output);
  } catch (...) {
  }
  if (!details.installed) {
    // Not installed (or only residual config files): describe the candidate
    // that `apt-get install` would pull in.
    try {
      const detail::CommandResult available = detail::runSuccessfulCommand(
          {std::string(kAptCache), "show", name}, true);
      parse(available.output);
    } catch (...) {
    }
  }
  if (details.installed) {
    details.installDate = installDateOf(name);
  }
  return details;
}

}  // namespace pm
