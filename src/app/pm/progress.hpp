#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace pm::detail {

// Turns package manager output into monotonically increasing progress. Pacman
// prints "(n/m)" transaction markers, DNF may print "[n/m]" ones; other lines
// only hint at the current phase. The value never goes backwards and stops at
// 99% until the command succeeds.
class ProgressTracker {
 public:
  explicit ProgressTracker(float totalHint = 0.0F)
      : total_(std::max(0.0F, totalHint)) {}

  void consume(std::string_view line) {
    if (const auto counter = parseCounter(line, '(', ')')) {
      advanceTo(counterValue(counter->first, counter->second));
      return;
    }
    if (const auto counter = parseCounter(line, '[' , ']')) {
      advanceTo(counterValue(counter->first, counter->second));
      return;
    }
    if (const float phase = phaseValue(line); phase > 0.0F) {
      advanceTo(phase);
      return;
    }
    if (isTransactionStep(line)) {
      ++steps_;
      const float total = total_ > 0.0F ? total_ : static_cast<float>(steps_ + 1);
      advanceTo(0.1F + 0.85F * std::min(1.0F, static_cast<float>(steps_) / total));
    }
  }

  float value() const { return value_; }

 private:
  static std::optional<std::pair<int, int>> parseCounter(std::string_view line,
                                                         char open, char close) {
    const std::size_t start = line.find(open);
    if (start == std::string_view::npos) {
      return std::nullopt;
    }
    std::size_t index = start + 1;
    const auto readNumber = [&line, &index]() -> std::optional<int> {
      int value = 0;
      bool any = false;
      while (index < line.size() &&
             std::isdigit(static_cast<unsigned char>(line[index])) != 0) {
        value = value * 10 + (line[index] - '0');
        ++index;
        any = true;
      }
      return any ? std::optional<int>(value) : std::nullopt;
    };
    const std::optional<int> current = readNumber();
    if (!current || index >= line.size() || line[index] != '/') {
      return std::nullopt;
    }
    ++index;
    const std::optional<int> total = readNumber();
    if (!total || *total <= 0 || index >= line.size() ||
        line[index] != close) {
      return std::nullopt;
    }
    return std::make_pair(*current, *total);
  }

  static float counterValue(int current, int total) {
    return 0.12F +
           0.86F * std::clamp(static_cast<float>(current) /
                                  static_cast<float>(total),
                              0.0F, 1.0F);
  }

  static float phaseValue(std::string_view line) {
    std::string lower;
    lower.reserve(line.size());
    for (const char character : line) {
      lower.push_back(static_cast<char>(
          std::tolower(static_cast<unsigned char>(character))));
    }
    if (lower.find("synchronizing package databases") != std::string::npos ||
        lower.find("updating and loading repositories") != std::string::npos ||
        lower.find("reading package lists") != std::string::npos) {
      return 0.02F;
    }
    // APT transactions: metadata parsing, then the dpkg steps below.
    if (lower.find("building dependency tree") != std::string::npos) {
      return 0.04F;
    }
    if (lower.find("reading state information") != std::string::npos) {
      return 0.05F;
    }
    if (lower.find("calculating upgrade") != std::string::npos) {
      return 0.06F;
    }
    if (lower.find("the following packages will be") != std::string::npos) {
      return 0.07F;
    }
    if (lower.starts_with("get:") || lower.starts_with("hit:") ||
        lower.starts_with("ign:")) {
      return 0.11F;
    }
    if (lower.find("resolving dependencies") != std::string::npos) {
      return 0.05F;
    }
    if (lower.find("looking for conflicting") != std::string::npos) {
      return 0.07F;
    }
    if (lower.find("checking keys") != std::string::npos) {
      return 0.09F;
    }
    if (lower.find("transaction summary") != std::string::npos) {
      return 0.05F;
    }
    if (lower.find("running transaction") != std::string::npos) {
      return 0.1F;
    }
    if (lower.find("downloading") != std::string::npos) {
      return 0.11F;
    }
    if (lower.find("complete!") != std::string::npos) {
      return 0.99F;
    }
    return 0.0F;
  }

  static bool isTransactionStep(std::string_view line) {
    return line.find("Installing") != std::string_view::npos ||
           line.find("Upgrading") != std::string_view::npos ||
           line.find("Updating:") != std::string_view::npos ||
           line.find("Removing") != std::string_view::npos ||
           line.find("Downgrading") != std::string_view::npos ||
           line.find("Reinstalling") != std::string_view::npos ||
           line.find("Replacing") != std::string_view::npos ||
           // APT/dpkg package steps.
           line.find("Unpacking ") != std::string_view::npos ||
           line.find("Setting up ") != std::string_view::npos;
  }

  void advanceTo(float next) {
    value_ = std::clamp(std::max(value_, next), 0.0F, 0.99F);
  }

  float total_ = 0.0F;
  float value_ = 0.0F;
  int steps_ = 0;
};

}  // namespace pm::detail
