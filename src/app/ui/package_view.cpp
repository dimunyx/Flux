#include "ui/package_view.hpp"

#include "core/window.hpp"
#include "i18n/catalog.hpp"
#include "pm/pm.hpp"
#include "render/renderer.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iterator>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ui {

namespace {

constexpr int kMinimumFontSize = 14;
constexpr int kMaximumFontSize = 30;
constexpr int kDefaultFontSize = 18;
constexpr std::size_t kMaximumQueryBytes = 256;
enum class ThemeMode { system, light, dark };
enum class SettingsCategory { appearance, behavior, themes, system };

std::string managerDisplayName(pm::Manager manager) {
  switch (manager) {
    case pm::Manager::pacman:
      return "Pacman";
    case pm::Manager::aur:
      return "AUR";
    case pm::Manager::dnf:
      return "DNF";
    case pm::Manager::apt:
      return "APT";
    case pm::Manager::flatpak:
      return "Flatpak";
    case pm::Manager::none:
      break;
  }
  return {};
}

struct UserSettings {
  int fontSize = kDefaultFontSize;
  std::string fontPath;
  std::string language = "system";
  ThemeMode themeMode = ThemeMode::system;
  bool flatpakSource = false;
  bool aurSource = false;
  bool compactList = false;
  bool animations = true;
  bool smoothScroll = true;
  bool clickSparks = true;
  bool showPackageDescriptions = true;
  bool restoreLastSearch = false;
  std::string lastSearch;
  float cornerRadius = 16.0F;
  float borderSize = 1.5F;
  float iconScale = 1.0F;
  std::string customTheme;
};

struct Bounds {
  float x;
  float y;
  float width;
  float height;
};

struct Palette {
  std::array<float, 3> background;
  std::array<float, 3> header;
  std::array<float, 3> surface;
  std::array<float, 3> elevated;
  std::array<float, 3> outline;
  std::array<float, 3> primary;
  std::array<float, 3> primaryContainer;
  std::array<float, 3> text;
  std::array<float, 3> secondaryText;
  std::array<float, 3> selection;
  std::array<float, 3> onPrimary;
};

constexpr std::array<float, 3> rgb(unsigned int value) {
  return {static_cast<float>((value >> 16U) & 0xFFU) / 255.0F,
          static_cast<float>((value >> 8U) & 0xFFU) / 255.0F,
          static_cast<float>(value & 0xFFU) / 255.0F};
}

constexpr Palette kDarkPalette{
    rgb(0x111318), rgb(0x191C22), rgb(0x1D2027), rgb(0x272B33),
    rgb(0x8D9199), rgb(0xB3C5FF), rgb(0x334A75), rgb(0xE2E2E9),
    rgb(0xC2C6D3), rgb(0x434D63), rgb(0x1C2F5A)};
constexpr Palette kLightPalette{
    rgb(0xF7F8FC), rgb(0xEFF1F8), rgb(0xF0F2F8), rgb(0xE8EAF1),
    rgb(0x747984), rgb(0x465E91), rgb(0xD9E2FF), rgb(0x191B20),
    rgb(0x44474F), rgb(0xD9E2FF), rgb(0xFFFFFF)};

struct CustomTheme {
  std::string path;
  std::string name;
  Palette palette;
  bool light = false;
};

std::string jsonStringValue(std::string_view document, std::string_view key,
                            std::string fallback);
bool jsonBoolValue(std::string_view document, std::string_view key, bool fallback);
std::filesystem::path configDirectory();

std::array<float, 3> jsonColorValue(std::string_view document,
                                   std::string_view key,
                                   std::array<float, 3> fallback) {
  const std::string value = jsonStringValue(document, key, {});
  if (value.size() != 7 || value.front() != '#') return fallback;
  try {
    return {static_cast<float>(std::stoul(value.substr(1, 2), nullptr, 16)) / 255.0F,
            static_cast<float>(std::stoul(value.substr(3, 2), nullptr, 16)) / 255.0F,
            static_cast<float>(std::stoul(value.substr(5, 2), nullptr, 16)) / 255.0F};
  } catch (...) {
    return fallback;
  }
}

std::vector<CustomTheme> loadCustomThemes() {
  std::vector<CustomTheme> themes;
  const std::filesystem::path baseDirectory = configDirectory();
  if (baseDirectory.empty()) return themes;
  const std::filesystem::path directory = baseDirectory / "themes";
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (!error) {
    const std::filesystem::path defaultTheme = directory / "default.json";
    if (!std::filesystem::exists(defaultTheme, error) && !error) {
      const std::array<std::filesystem::path, 2> templates{
          std::filesystem::path(FLUX_ASSET_DIR) / "themes" / "default.json",
          std::filesystem::path(FLUX_INSTALL_ASSET_DIR) / "themes" / "default.json"};
      for (const auto& source : templates) {
        if (!std::filesystem::is_regular_file(source, error)) {
          error.clear();
          continue;
        }
        std::filesystem::copy_file(source, defaultTheme,
                                   std::filesystem::copy_options::skip_existing,
                                   error);
        break;
      }
    }
  }
  error.clear();
  if (!std::filesystem::is_directory(directory, error)) return themes;
  for (std::filesystem::directory_iterator iterator(directory, error), end;
       !error && iterator != end; iterator.increment(error)) {
    if (!iterator->is_regular_file(error) || iterator->path().extension() != ".json") {
      continue;
    }
    std::ifstream input(iterator->path(), std::ios::binary);
    if (!input) continue;
    const std::string document((std::istreambuf_iterator<char>(input)),
                               std::istreambuf_iterator<char>());
    Palette palette = kDarkPalette;
    palette.background = jsonColorValue(document, "background", palette.background);
    palette.header = jsonColorValue(document, "header", palette.header);
    palette.surface = jsonColorValue(document, "surface", palette.surface);
    palette.elevated = jsonColorValue(document, "elevated", palette.elevated);
    palette.outline = jsonColorValue(document, "outline", palette.outline);
    palette.primary = jsonColorValue(document, "primary", palette.primary);
    palette.primaryContainer = jsonColorValue(document, "primary_container", palette.primaryContainer);
    palette.text = jsonColorValue(document, "text", palette.text);
    palette.secondaryText = jsonColorValue(document, "secondary_text", palette.secondaryText);
    palette.selection = jsonColorValue(document, "selection", palette.selection);
    palette.onPrimary = jsonColorValue(document, "on_primary", palette.onPrimary);
    const std::string name = jsonStringValue(document, "name", iterator->path().stem().string());
    themes.push_back({iterator->path().string(), name, palette,
                      jsonBoolValue(document, "light", false)});
  }
  std::sort(themes.begin(), themes.end(), [](const CustomTheme& left,
                                             const CustomTheme& right) {
    return left.name < right.name;
  });
  return themes;
}

struct DecodedCodepoint {
  char32_t value;
  std::size_t length;
};

DecodedCodepoint decodeCodepoint(std::string_view text, std::size_t offset) {
  const auto first = static_cast<unsigned char>(text[offset]);
  if (first < 0x80) {
    return {first, 1};
  }
  std::size_t length = 0;
  char32_t value = 0;
  if ((first & 0xE0) == 0xC0) {
    length = 2;
    value = first & 0x1F;
  } else if ((first & 0xF0) == 0xE0) {
    length = 3;
    value = first & 0x0F;
  } else if ((first & 0xF8) == 0xF0) {
    length = 4;
    value = first & 0x07;
  } else {
    return {U'\uFFFD', 1};
  }
  if (offset + length > text.size()) {
    return {U'\uFFFD', 1};
  }
  for (std::size_t index = 1; index < length; ++index) {
    const auto continuation = static_cast<unsigned char>(text[offset + index]);
    if ((continuation & 0xC0) != 0x80) {
      return {U'\uFFFD', 1};
    }
    value = (value << 6) | (continuation & 0x3F);
  }
  if ((length == 2 && value < 0x80) || (length == 3 && value < 0x800) ||
      (length == 4 && value < 0x10000) || value > 0x10FFFF ||
      (value >= 0xD800 && value <= 0xDFFF)) {
    return {U'\uFFFD', 1};
  }
  return {value, length};
}

std::string encodeCodepoint(char32_t codepoint) {
  std::string encoded;
  if (codepoint <= 0x7F) {
    encoded.push_back(static_cast<char>(codepoint));
  } else if (codepoint <= 0x7FF) {
    encoded.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
    encoded.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else if (codepoint <= 0xFFFF && !(codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
    encoded.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
    encoded.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    encoded.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else if (codepoint <= 0x10FFFF) {
    encoded.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
    encoded.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
    encoded.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    encoded.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  }
  return encoded;
}

std::size_t previousCodepointPosition(std::string_view text, std::size_t position) {
  if (position == 0) {
    return 0;
  }
  --position;
  while (position > 0 &&
         (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80) {
    --position;
  }
  return position;
}

std::size_t nextCodepointPosition(std::string_view text, std::size_t position) {
  if (position >= text.size()) {
    return text.size();
  }
  return std::min(text.size(), position + decodeCodepoint(text, position).length);
}

bool equalsIgnoreCase(char left, char right) {
  return std::tolower(static_cast<unsigned char>(left)) ==
         std::tolower(static_cast<unsigned char>(right));
}

bool containsIgnoreCase(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  return std::search(haystack.begin(), haystack.end(), needle.begin(),
                     needle.end(), equalsIgnoreCase) != haystack.end();
}

bool packageMatchesInstalledQuery(const pm::Package& package,
                                  std::string_view query) {
  return query.empty() || containsIgnoreCase(package.name, query) ||
         containsIgnoreCase(package.identifier, query) ||
         containsIgnoreCase(package.description, query);
}

struct Layout {
  Bounds packagesButton;
  Bounds packagesCloseButton;
  Bounds installedButton;
  Bounds updatesButton;
  Bounds settingsButton;
  Bounds searchCard;
  Bounds searchField;
  Bounds clearQueryButton;
  Bounds searchButton;
  Bounds reloadButton;
  Bounds progressTrack;
  Bounds resultsPanel;
  Bounds packageScrollbarTrack;
  Bounds settingsPanel;
  Bounds appearanceTab;
  Bounds behaviorTab;
  Bounds themesTab;
  Bounds systemTab;
  Bounds fontSizeSlider;
  Bounds iconSizeSlider;
  Bounds cornerRadiusSlider;
  Bounds borderSizeSlider;
  Bounds themeButton;
  Bounds languageButton;
  Bounds densityButton;
  Bounds descriptionsButton;
  Bounds restoreSearchButton;
  Bounds animationButton;
  Bounds smoothScrollButton;
  Bounds sparkButton;
  Bounds fontFamilyButton;
  Bounds fontStyleButton;
  Bounds clearCacheButton;
  Bounds resetSettingsButton;
  Bounds closeSettingsButton;
  Bounds settingsHeaderCloseButton;
  Bounds cacheConfirmPanel;
  Bounds cancelCacheButton;
  Bounds confirmCacheButton;
  Bounds updateDialogPanel;
  Bounds cancelUpdateButton;
  Bounds confirmUpdateButton;
  Bounds infoDialogPanel;
  Bounds infoDialogCloseButton;
  Bounds infoDialogContent;
  float headerHeight;
  float horizontalMargin;
  float queryTextX;
  float queryTextBaseline;
  float queryTextWidth;
  float statusBaseline;
  float rowContentX;
  float helpButtonX;
  float helpButtonWidth;
  float actionButtonX;
  float actionButtonWidth;
  float actionButtonHeight;
  float appearanceValueCenterX;
  float firstRowY;
  float rowHeight;
  float settingsScale;
  float settingsContentOffset;
  float confirmScale;
  float confirmButtonWidth;
  float confirmButtonHeight;
  int visibleRows;
  int drawableRows;
  bool showClearQueryButton;
};

enum class DropdownKind { none, fontFamily, fontStyle, theme, language, source };

struct DropdownGeometry {
  Bounds panel{};
  float rowHeight = 0.0F;
  int visibleRows = 0;
};

std::vector<std::string> splitCodepoints(std::string_view text) {
  std::vector<std::string> result;
  for (std::size_t offset = 0; offset < text.size();) {
    const std::size_t next = nextCodepointPosition(text, offset);
    result.emplace_back(text.substr(offset, next - offset));
    offset = next;
  }
  return result;
}

std::filesystem::path configDirectory() {
  if (const char* configHome = std::getenv("XDG_CONFIG_HOME");
      configHome != nullptr && configHome[0] != '\0') {
    return std::filesystem::path(configHome) / "flux";
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
    return std::filesystem::path(home) / ".config" / "flux";
  }
  return {};
}

std::filesystem::path settingsPath() {
  const std::filesystem::path directory = configDirectory();
  return directory.empty() ? std::filesystem::path{} : directory / "config.json";
}

std::filesystem::path legacySettingsPath() {
  const std::filesystem::path directory = configDirectory();
  return directory.empty() ? std::filesystem::path{} : directory / "settings";
}

std::string jsonStringValue(std::string_view document, std::string_view key,
                            std::string fallback = {}) {
  const std::string token = "\"" + std::string(key) + "\"";
  std::size_t position = document.find(token);
  if (position == std::string_view::npos) return fallback;
  position = document.find(':', position + token.size());
  if (position == std::string_view::npos) return fallback;
  ++position;
  while (position < document.size() &&
         std::isspace(static_cast<unsigned char>(document[position]))) ++position;
  if (position >= document.size() || document[position] != '"') return fallback;
  ++position;
  std::string value;
  bool escaped = false;
  for (; position < document.size(); ++position) {
    const char character = document[position];
    if (escaped) {
      switch (character) {
        case 'n': value.push_back('\n'); break;
        case 'r': value.push_back('\r'); break;
        case 't': value.push_back('\t'); break;
        default: value.push_back(character); break;
      }
      escaped = false;
    } else if (character == '\\') {
      escaped = true;
    } else if (character == '"') {
      return value;
    } else {
      value.push_back(character);
    }
  }
  return fallback;
}

double jsonNumberValue(std::string_view document, std::string_view key,
                       double fallback) {
  const std::string token = "\"" + std::string(key) + "\"";
  std::size_t position = document.find(token);
  if (position == std::string_view::npos) return fallback;
  position = document.find(':', position + token.size());
  if (position == std::string_view::npos) return fallback;
  ++position;
  while (position < document.size() &&
         std::isspace(static_cast<unsigned char>(document[position]))) ++position;
  double value = fallback;
  const char* begin = document.data() + position;
  const char* end = document.data() + document.size();
  const auto parsed = std::from_chars(begin, end, value);
  return parsed.ec == std::errc{} ? value : fallback;
}

bool jsonBoolValue(std::string_view document, std::string_view key, bool fallback) {
  const std::string token = "\"" + std::string(key) + "\"";
  std::size_t position = document.find(token);
  if (position == std::string_view::npos) return fallback;
  position = document.find(':', position + token.size());
  if (position == std::string_view::npos) return fallback;
  const std::string_view value = document.substr(position + 1);
  const std::size_t truth = value.find("true");
  const std::size_t falsity = value.find("false");
  if (truth == std::string_view::npos && falsity == std::string_view::npos) return fallback;
  return truth != std::string_view::npos &&
         (falsity == std::string_view::npos || truth < falsity);
}

std::string jsonEscape(std::string_view value) {
  std::string escaped;
  for (const char character : value) {
    if (character == '"' || character == '\\') escaped.push_back('\\');
    if (character == '\n') { escaped += "\\n"; continue; }
    if (character == '\r') { escaped += "\\r"; continue; }
    if (character == '\t') { escaped += "\\t"; continue; }
    escaped.push_back(character);
  }
  return escaped;
}

std::optional<bool> systemPreferredLightTheme() {
  if (const char* gtkTheme = std::getenv("GTK_THEME");
      gtkTheme != nullptr && gtkTheme[0] != '\0') {
    std::string theme(gtkTheme);
    std::transform(theme.begin(), theme.end(), theme.begin(),
                   [](unsigned char character) {
                     return static_cast<char>(std::tolower(character));
                   });
    if (theme.find("dark") != std::string::npos) {
      return false;
    }
    if (theme.find("light") != std::string::npos) {
      return true;
    }
  }

  if (FILE* command =
          popen("gsettings get org.gnome.desktop.interface color-scheme 2>/dev/null",
                "r");
      command != nullptr) {
    std::array<char, 128> buffer{};
    std::string preference;
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), command) !=
           nullptr) {
      preference += buffer.data();
    }
    static_cast<void>(pclose(command));
    if (preference.find("prefer-light") != std::string::npos) {
      return true;
    }
    if (preference.find("prefer-dark") != std::string::npos) {
      return false;
    }
  }

  const std::filesystem::path userSettings = settingsPath();
  if (!userSettings.empty()) {
    const std::filesystem::path configFile =
        userSettings.parent_path().parent_path() / "kdeglobals";
    std::ifstream config(configFile);
    std::string line;
    bool inGeneralSection = false;
    while (std::getline(config, line)) {
      if (!line.empty() && line.front() == '[') {
        inGeneralSection = line == "[General]";
      } else if (inGeneralSection && line.starts_with("ColorScheme=")) {
        std::string scheme = line.substr(std::string("ColorScheme=").size());
        std::transform(scheme.begin(), scheme.end(), scheme.begin(),
                       [](unsigned char character) {
                         return static_cast<char>(std::tolower(character));
                       });
        if (scheme.find("dark") != std::string::npos) {
          return false;
        }
        if (scheme.find("light") != std::string::npos ||
            scheme.find("breeze") != std::string::npos) {
          return true;
        }
      }
    }
  }

  if (const char* colorForegroundBackground = std::getenv("COLORFGBG");
      colorForegroundBackground != nullptr) {
    const std::string value(colorForegroundBackground);
    const std::size_t separator = value.rfind(';');
    if (separator != std::string::npos) {
      std::istringstream background(value.substr(separator + 1));
      int color = 0;
      if (background >> color) {
        return color >= 7;
      }
    }
  }
  return std::nullopt;
}

std::string_view themeModeName(ThemeMode mode) {
  switch (mode) {
    case ThemeMode::light:
      return "light";
    case ThemeMode::dark:
      return "dark";
    case ThemeMode::system:
      return "system";
  }
  return "system";
}

std::string themeModeLabel(ThemeMode mode, const i18n::Catalog& catalog) {
  switch (mode) {
    case ThemeMode::light:
      return catalog.text("theme.light");
    case ThemeMode::dark:
      return catalog.text("theme.dark");
    case ThemeMode::system:
      return catalog.text("theme.system");
  }
  return catalog.text("theme.system");
}

UserSettings loadSettings() {
  UserSettings settings;
  const std::filesystem::path path = settingsPath();
  std::ifstream jsonInput(path, std::ios::binary);
  if (jsonInput) {
    const std::string document((std::istreambuf_iterator<char>(jsonInput)),
                               std::istreambuf_iterator<char>());
    settings.fontSize = std::clamp(
        static_cast<int>(jsonNumberValue(document, "font_size", settings.fontSize)),
        kMinimumFontSize, kMaximumFontSize);
    settings.fontPath = jsonStringValue(document, "font_path");
    settings.language = jsonStringValue(document, "language", "system");
    if (settings.language != "system" && settings.language != "en" &&
        settings.language != "ru" && settings.language != "ro" &&
        settings.language != "uk") {
      settings.language = "system";
    }
    settings.restoreLastSearch = jsonBoolValue(document, "restore_last_search", false);
    settings.lastSearch = jsonStringValue(document, "last_search");
    settings.cornerRadius = static_cast<float>(std::clamp(
        jsonNumberValue(document, "corner_radius",
                        static_cast<double>(settings.cornerRadius)), 0.0, 32.0));
    settings.borderSize = static_cast<float>(std::clamp(
        jsonNumberValue(document, "border_size",
                        static_cast<double>(settings.borderSize)), 0.0, 6.0));
    settings.iconScale = static_cast<float>(std::clamp(
        jsonNumberValue(document, "icon_scale",
                        static_cast<double>(settings.iconScale)), 0.6, 1.8));
    settings.customTheme = jsonStringValue(document, "custom_theme", "");
    const std::string theme = jsonStringValue(document, "theme", "system");
    if (theme == "light") settings.themeMode = ThemeMode::light;
    else if (theme == "dark") settings.themeMode = ThemeMode::dark;
    settings.compactList = jsonBoolValue(document, "compact_list", settings.compactList);
    settings.flatpakSource =
        jsonBoolValue(document, "flatpak_source", settings.flatpakSource);
    settings.aurSource = jsonBoolValue(document, "aur_source", settings.aurSource);
    settings.animations = jsonBoolValue(document, "animations", settings.animations);
    settings.smoothScroll = jsonBoolValue(document, "smooth_scroll", settings.smoothScroll);
    settings.clickSparks = jsonBoolValue(document, "click_sparks", settings.clickSparks);
    settings.showPackageDescriptions = jsonBoolValue(
        document, "show_package_descriptions", settings.showPackageDescriptions);
    return settings;
  }

  // Read the previous line-based config so upgrades preserve existing settings.
  std::ifstream input(legacySettingsPath());
  std::string line;
  while (std::getline(input, line)) {
    const std::size_t separator = line.find('=');
    if (separator == std::string::npos) {
      std::istringstream legacyValue(line);
      int size = 0;
      if (legacyValue >> size && size >= kMinimumFontSize &&
          size <= kMaximumFontSize) {
        settings.fontSize = size;
      }
      continue;
    }

    const std::string key = line.substr(0, separator);
    const std::string value = line.substr(separator + 1);
    if (key == "font_size") {
      std::istringstream parsed(value);
      int size = 0;
      if (parsed >> size && size >= kMinimumFontSize &&
          size <= kMaximumFontSize) {
        settings.fontSize = size;
      }
    } else if (key == "font_path") {
      settings.fontPath = value;
    } else if (key == "language" &&
               (value == "system" || value == "en" || value == "ru" ||
                value == "ro" || value == "uk")) {
      settings.language = value;
    } else if (key == "theme") {
      if (value == "light") {
        settings.themeMode = ThemeMode::light;
      } else if (value == "dark") {
        settings.themeMode = ThemeMode::dark;
      } else {
        settings.themeMode = ThemeMode::system;
      }
    } else if (key == "flatpak_source") {
      settings.flatpakSource = value == "true";
    } else if (key == "aur_source") {
      settings.aurSource = value == "true";
    } else if (key == "compact_list") {
      settings.compactList = value == "true";
    } else if (key == "animations") {
      settings.animations = value != "false";
    } else if (key == "smooth_scroll") {
      settings.smoothScroll = value != "false";
    } else if (key == "click_sparks") {
      settings.clickSparks = value != "false";
    } else if (key == "show_package_descriptions") {
      settings.showPackageDescriptions = value != "false";
    } else if (key == "restore_last_search") {
      settings.restoreLastSearch = value == "true";
    } else if (key == "last_search") {
      settings.lastSearch = value;
    } else if (key == "corner_radius") {
      std::istringstream parsed(value);
      parsed >> settings.cornerRadius;
      settings.cornerRadius = std::clamp(settings.cornerRadius, 0.0F, 32.0F);
    } else if (key == "border_size") {
      std::istringstream parsed(value);
      parsed >> settings.borderSize;
      settings.borderSize = std::clamp(settings.borderSize, 0.0F, 6.0F);
    } else if (key == "icon_scale") {
      std::istringstream parsed(value);
      parsed >> settings.iconScale;
      settings.iconScale = std::clamp(settings.iconScale, 0.6F, 1.8F);
    }
  }
  return settings;
}

void saveSettings(const UserSettings& settings) {
  const std::filesystem::path path = settingsPath();
  if (path.empty()) {
    throw std::runtime_error("No configuration directory is available");
  }

  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) {
    throw std::system_error(error, "Could not create the Flux settings directory");
  }

  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    throw std::runtime_error("Could not write the Flux settings file");
  }
  output << "{\n"
         << "  \"font_size\": " << settings.fontSize << ",\n"
         << "  \"font_path\": \"" << jsonEscape(settings.fontPath) << "\",\n"
         << "  \"language\": \"" << jsonEscape(settings.language) << "\",\n"
         << "  \"theme\": \"" << themeModeName(settings.themeMode) << "\",\n"
         << "  \"flatpak_source\": "
         << (settings.flatpakSource ? "true" : "false") << ",\n"
         << "  \"aur_source\": " << (settings.aurSource ? "true" : "false")
         << ",\n"
         << "  \"compact_list\": " << (settings.compactList ? "true" : "false") << ",\n"
         << "  \"animations\": " << (settings.animations ? "true" : "false") << ",\n"
         << "  \"smooth_scroll\": " << (settings.smoothScroll ? "true" : "false") << ",\n"
         << "  \"click_sparks\": " << (settings.clickSparks ? "true" : "false") << ",\n"
         << "  \"show_package_descriptions\": "
         << (settings.showPackageDescriptions ? "true" : "false") << ",\n"
         << "  \"restore_last_search\": "
         << (settings.restoreLastSearch ? "true" : "false") << ",\n"
         << "  \"last_search\": \""
         << jsonEscape(settings.restoreLastSearch ? settings.lastSearch : "") << "\",\n"
         << "  \"corner_radius\": " << settings.cornerRadius << ",\n"
         << "  \"border_size\": " << settings.borderSize << ",\n"
         << "  \"icon_scale\": " << settings.iconScale << ",\n"
         << "  \"custom_theme\": \"" << jsonEscape(settings.customTheme) << "\"\n"
         << "}\n";
  if (!output) {
    throw std::runtime_error("Could not save the settings");
  }
}

Layout makeLayout(int width, int height, const render::Renderer& renderer,
                  bool compactList, bool showReloadButton = false,
                  bool showSourceSelector = false) {
  const float windowWidth = std::max(0.0F, static_cast<float>(width));
  const float windowHeight = std::max(0.0F, static_cast<float>(height));
  const float textSize = static_cast<float>(renderer.fontSize());
  const float margin = std::clamp(windowWidth * 0.025F, 12.0F, 32.0F);
  const float headerHeight = std::clamp(windowHeight * 0.09F, 48.0F, 64.0F);
  const float packageNavWidth = 42.0F;
  const float installedNavWidth = 42.0F;
  const float updateNavWidth = 42.0F;
  const float settingsNavWidth = 42.0F;
  const float searchCardHeight = std::clamp(windowHeight * 0.11F, 68.0F, 82.0F);
  const float searchCardY = headerHeight + 12.0F;
  const Bounds searchCard{margin, searchCardY,
                          std::max(0.0F, windowWidth - margin * 2.0F),
                          searchCardHeight};

  const float settingsWidth =
      std::min(640.0F, std::max(200.0F, windowWidth - 24.0F));
  const float settingsHeight =
      std::min(560.0F, std::max(180.0F, windowHeight - 24.0F));
  const float settingsScale = settingsHeight / 560.0F;
  const float confirmWidth =
      std::min(460.0F, std::max(220.0F, windowWidth - 24.0F));
  const float confirmHeight =
      std::min(240.0F, std::max(180.0F, windowHeight - 24.0F));
  const float confirmScale = confirmHeight / 240.0F;
  const float confirmButtonWidth = std::min(
      std::max(96.0F, textSize * 6.0F), (confirmWidth - 40.0F) / 2.0F - 6.0F);
  const float confirmButtonHeight = std::min(38.0F, confirmScale * 38.0F);

  const float searchButtonWidth = std::min(
      std::max(92.0F, textSize * 6.4F),
      std::max(92.0F, (searchCard.width - 32.0F) * 0.42F));
  const float searchButtonHeight =
      std::min(48.0F, std::max(36.0F, searchCardHeight - 20.0F));
  const float searchButtonX =
      searchCard.x + searchCard.width - 16.0F - searchButtonWidth;
  const float reloadButtonSize = searchButtonHeight;
  const float reloadButtonX = searchButtonX - 8.0F - reloadButtonSize;
  const float searchFieldRight = showReloadButton ? reloadButtonX : searchButtonX;
  const float searchFieldHeight = std::min(48.0F, searchCardHeight - 16.0F);
  const float searchFieldY = searchCard.y + (searchCardHeight - searchFieldHeight) / 2.0F;
  const float sourceLeft = searchCard.x + 16.0F;
  // Source switching is a dropdown opened from the Packages tab (right-click).
  (void)showSourceSelector;
  const float searchFieldX = sourceLeft;
  const float searchFieldWidth =
      std::max(0.0F, searchFieldRight - 12.0F - searchFieldX);
  const bool showClearQueryButton = searchFieldWidth >= 96.0F;
  const float queryTextWidth =
      std::max(0.0F, searchFieldWidth - (showClearQueryButton ? 64.0F : 32.0F));

  const float resultsY = searchCard.y + searchCard.height + 22.0F;
  const float statusBaseline = searchCard.y + searchCard.height + 36.0F;
  const float firstRowY = std::max(
      resultsY + 34.0F, statusBaseline + textSize + 10.0F);
  const float bottomMargin = std::max(12.0F, margin);
  const float remainingRowHeight =
      std::max(48.0F, (windowHeight - firstRowY - bottomMargin) / 2.5F);
  const float requestedRowHeight =
      compactList ? std::max(54.0F, textSize * 2.2F)
                  : std::max(72.0F, textSize * 2.8F);
  const float rowHeight = std::min(requestedRowHeight, remainingRowHeight);
  const float actionButtonWidth = std::min(
      std::max(96.0F, textSize * 6.0F), windowWidth * 0.30F);
  const float actionButtonHeight = std::min(40.0F, rowHeight - 8.0F);
  const float actionButtonX = windowWidth - margin - 20.0F - actionButtonWidth;
  const float helpButtonWidth = std::min(36.0F, actionButtonHeight);
  const float helpButtonX = actionButtonX - helpButtonWidth - 8.0F;

  const float panelX = (windowWidth - settingsWidth) / 2.0F;
  const float panelY = (windowHeight - settingsHeight) / 2.0F;
  const float confirmX = (windowWidth - confirmWidth) / 2.0F;
  const float confirmY = (windowHeight - confirmHeight) / 2.0F;
  const float infoWidth = std::min(720.0F, std::max(280.0F, windowWidth - 24.0F));
  const float infoHeight = std::min(520.0F, std::max(260.0F, windowHeight - 24.0F));
  const float infoX = (windowWidth - infoWidth) / 2.0F;
  const float infoY = (windowHeight - infoHeight) / 2.0F;
  const float infoCloseSize = 32.0F;
  float appearanceRow1Y = panelY + 100.0F * settingsScale;
  float appearanceRow2Y = panelY + 148.0F * settingsScale;
  float appearanceRow3Y = panelY + 196.0F * settingsScale;
  float appearanceRow4Y = panelY + 244.0F * settingsScale;
  float appearanceRow5Y = panelY + 292.0F * settingsScale;
  float appearanceRow6Y = panelY + 340.0F * settingsScale;
  float appearanceRow7Y = panelY + 388.0F * settingsScale;
  const float closeWidth =
      std::min(std::max(100.0F, textSize * 5.4F), settingsWidth - 40.0F);
  const float closeHeight =
      std::min(std::max(24.0F, 36.0F * settingsScale), 52.0F * settingsScale);
  const float headerCloseSize = 32.0F;
  const float settingsControlWidth =
      std::min(260.0F, std::max(92.0F, settingsWidth * 0.46F));
  const float settingsTabGap = 6.0F * settingsScale;
  const bool compactSettingsTabs = settingsWidth < 520.0F || textSize > 18.0F;
  const float settingsTabWidth = compactSettingsTabs
      ? (settingsWidth - 40.0F * settingsScale - settingsTabGap) * 0.5F
      : (settingsWidth - 40.0F * settingsScale - settingsTabGap * 3.0F) * 0.25F;
  const float settingsTabY = panelY + 52.0F * settingsScale;
  const float settingsTabHeight =
      std::max(32.0F * settingsScale, textSize + 10.0F);
  const float secondSettingsTabY = settingsTabY + settingsTabHeight + settingsTabGap;
  const float settingsTabBottom = compactSettingsTabs
      ? secondSettingsTabY + settingsTabHeight
      : settingsTabY + settingsTabHeight;
  const float settingsContentOffset = std::max(
      0.0F, settingsTabBottom + 14.0F - appearanceRow1Y);
  const float settingsControlHeight =
      std::max(38.0F * settingsScale, textSize + 4.0F);
  appearanceRow1Y += settingsContentOffset;
  appearanceRow2Y += settingsContentOffset;
  appearanceRow3Y += settingsContentOffset;
  appearanceRow4Y += settingsContentOffset;
  appearanceRow5Y += settingsContentOffset;
  appearanceRow6Y += settingsContentOffset;
  appearanceRow7Y += settingsContentOffset;
  const float firstSettingsTabX = panelX + 20.0F * settingsScale;
  const float scrollbarHeight =
      std::max(0.0F, windowHeight - firstRowY - bottomMargin);
  const float appearanceControlX =
      panelX + settingsWidth - settingsControlWidth - 20.0F;
  const float appearanceValueWidth = std::max(48.0F, textSize * 3.2F);
  const float appearanceSliderWidth =
      std::max(60.0F, settingsControlWidth - appearanceValueWidth - 12.0F);
  const float appearanceValueCenterX =
      appearanceControlX + appearanceSliderWidth + 6.0F +
      appearanceValueWidth * 0.5F;
  const float confirmButtonsY =
      confirmY + confirmHeight - 18.0F - confirmButtonHeight;
  const float queryTextX = searchFieldX + 16.0F;
  const float queryBaseline =
      renderer.baselineForCenter(searchFieldY + searchFieldHeight / 2.0F);
  return {
      .packagesButton = {windowWidth - margin - packageNavWidth - installedNavWidth -
                             updateNavWidth - settingsNavWidth - 18.0F,
                         (headerHeight - 36.0F) / 2.0F,
                         packageNavWidth, 36.0F},
      .packagesCloseButton = {windowWidth - margin - packageNavWidth - installedNavWidth -
                                 updateNavWidth - settingsNavWidth - 18.0F + packageNavWidth - 14.0F,
                             (headerHeight - 36.0F) / 2.0F - 4.0F,
                             18.0F, 18.0F},
      .installedButton = {windowWidth - margin - installedNavWidth - updateNavWidth -
                              settingsNavWidth - 12.0F,
                          (headerHeight - 36.0F) / 2.0F,
                          installedNavWidth, 36.0F},
      .updatesButton = {windowWidth - margin - updateNavWidth - settingsNavWidth - 6.0F,
                        (headerHeight - 36.0F) / 2.0F,
                        updateNavWidth, 36.0F},
      .settingsButton = {windowWidth - margin - settingsNavWidth,
                         (headerHeight - 36.0F) / 2.0F,
                         settingsNavWidth, 36.0F},
      .searchCard = searchCard,
      .searchField = {searchFieldX, searchFieldY, searchFieldWidth,
                      searchFieldHeight},
      .clearQueryButton = {searchFieldX + searchFieldWidth - 38.0F,
                           searchFieldY + (searchFieldHeight - 32.0F) / 2.0F,
                           32.0F, 32.0F},
      .searchButton = {searchButtonX,
                       searchCard.y + (searchCardHeight - searchButtonHeight) / 2.0F,
                       searchButtonWidth, searchButtonHeight},
      .reloadButton =
          showReloadButton
              ? Bounds{reloadButtonX,
                       searchCard.y + (searchCardHeight - reloadButtonSize) / 2.0F,
                       reloadButtonSize, reloadButtonSize}
              : Bounds{0.0F, 0.0F, 0.0F, 0.0F},
      .progressTrack = {searchCard.x + 16.0F, searchCard.y + searchCard.height + 4.0F,
                        std::max(0.0F, searchCard.width - 32.0F), 6.0F},
      .resultsPanel = {margin, resultsY, std::max(0.0F, windowWidth - margin * 2.0F),
                       std::max(0.0F, windowHeight - resultsY - bottomMargin)},
      .packageScrollbarTrack = {windowWidth - margin - 7.0F, firstRowY, 5.0F,
                                scrollbarHeight},
      .settingsPanel = {panelX, panelY, settingsWidth, settingsHeight},
      .appearanceTab = {firstSettingsTabX, settingsTabY,
                        settingsTabWidth, settingsTabHeight},
      .behaviorTab = {firstSettingsTabX + settingsTabWidth + settingsTabGap,
                      settingsTabY, settingsTabWidth, settingsTabHeight},
      .themesTab = {
          firstSettingsTabX + (compactSettingsTabs ? 0.0F
                                                   : (settingsTabWidth + settingsTabGap) * 2.0F),
          compactSettingsTabs ? secondSettingsTabY : settingsTabY,
          settingsTabWidth, settingsTabHeight},
      .systemTab = {
          firstSettingsTabX + (compactSettingsTabs
                                   ? settingsTabWidth + settingsTabGap
                                   : (settingsTabWidth + settingsTabGap) * 3.0F),
          compactSettingsTabs ? secondSettingsTabY : settingsTabY,
          settingsTabWidth, settingsTabHeight},
      .fontSizeSlider = {appearanceControlX, appearanceRow1Y,
                         appearanceSliderWidth, settingsControlHeight},
      .iconSizeSlider = {appearanceControlX, appearanceRow5Y,
                         appearanceSliderWidth, settingsControlHeight},
      .cornerRadiusSlider = {appearanceControlX, appearanceRow6Y,
                             appearanceSliderWidth, settingsControlHeight},
      .borderSizeSlider = {appearanceControlX, appearanceRow7Y,
                           appearanceSliderWidth, settingsControlHeight},
      .themeButton = {appearanceControlX, appearanceRow1Y,
                      settingsControlWidth, settingsControlHeight},
      .languageButton = {appearanceControlX, appearanceRow4Y,
                         settingsControlWidth, settingsControlHeight},
      .densityButton = {panelX + settingsWidth - settingsControlWidth - 20.0F,
                        panelY + 110.0F * settingsScale + settingsContentOffset,
                        settingsControlWidth, settingsControlHeight},
      .descriptionsButton = {
          panelX + settingsWidth - settingsControlWidth - 20.0F,
          panelY + 334.0F * settingsScale + settingsContentOffset, settingsControlWidth,
          settingsControlHeight},
      .restoreSearchButton = {
          panelX + settingsWidth - settingsControlWidth - 20.0F,
          panelY + 388.0F * settingsScale + settingsContentOffset, settingsControlWidth,
          settingsControlHeight},
      .animationButton = {panelX + settingsWidth - settingsControlWidth - 20.0F,
                          panelY + 278.0F * settingsScale + settingsContentOffset,
                          settingsControlWidth, settingsControlHeight},
      .smoothScrollButton = {
          panelX + settingsWidth - settingsControlWidth - 20.0F,
          panelY + 166.0F * settingsScale + settingsContentOffset, settingsControlWidth,
          settingsControlHeight},
      .sparkButton = {panelX + settingsWidth - settingsControlWidth - 20.0F,
                      panelY + 222.0F * settingsScale + settingsContentOffset, settingsControlWidth,
                      settingsControlHeight},
      .fontFamilyButton = {panelX + settingsWidth - settingsControlWidth - 20.0F,
                           appearanceRow2Y,
                           settingsControlWidth, settingsControlHeight},
      .fontStyleButton = {panelX + settingsWidth - settingsControlWidth - 20.0F,
                          appearanceRow3Y,
                          settingsControlWidth, settingsControlHeight},
      .clearCacheButton = {panelX + 20.0F,
                           appearanceRow3Y,
                           settingsWidth - 40.0F,
                           settingsControlHeight},
      .resetSettingsButton = {panelX + 20.0F,
                              appearanceRow5Y,
                              settingsWidth - 40.0F,
                              settingsControlHeight},
      .closeSettingsButton = {panelX + settingsWidth - closeWidth - 20.0F,
                              panelY + settingsHeight - 52.0F * settingsScale,
                              closeWidth, closeHeight},
      .settingsHeaderCloseButton = {
          panelX + settingsWidth - headerCloseSize - 20.0F,
          panelY + 12.0F * settingsScale, headerCloseSize, headerCloseSize},
      .cacheConfirmPanel = {confirmX, confirmY, confirmWidth, confirmHeight},
      .cancelCacheButton = {
          confirmX + confirmWidth - confirmButtonWidth * 2.0F - 28.0F,
          confirmButtonsY, confirmButtonWidth, confirmButtonHeight},
      .confirmCacheButton = {
          confirmX + confirmWidth - confirmButtonWidth - 16.0F,
          confirmButtonsY, confirmButtonWidth, confirmButtonHeight},
      .updateDialogPanel = {confirmX, confirmY, confirmWidth, confirmHeight},
      .cancelUpdateButton = {
          confirmX + confirmWidth - confirmButtonWidth * 2.0F - 28.0F,
          confirmButtonsY, confirmButtonWidth, confirmButtonHeight},
      .confirmUpdateButton = {
          confirmX + confirmWidth - confirmButtonWidth - 16.0F,
          confirmButtonsY, confirmButtonWidth, confirmButtonHeight},
      .infoDialogPanel = {infoX, infoY, infoWidth, infoHeight},
      .infoDialogCloseButton = {
          infoX + infoWidth - infoCloseSize - 16.0F, infoY + 12.0F,
          infoCloseSize, infoCloseSize},
      .infoDialogContent = {infoX + 24.0F, infoY + 222.0F,
                            std::max(0.0F, infoWidth - 48.0F),
                            std::max(0.0F, infoHeight - 242.0F)},
      .headerHeight = headerHeight,
      .horizontalMargin = margin,
      .queryTextX = queryTextX,
      .queryTextBaseline = queryBaseline,
      .queryTextWidth = queryTextWidth,
      .statusBaseline = statusBaseline,
      .rowContentX = margin + 20.0F,
      .helpButtonX = helpButtonX,
      .helpButtonWidth = helpButtonWidth,
      .actionButtonX = actionButtonX,
      .actionButtonWidth = actionButtonWidth,
      .actionButtonHeight = actionButtonHeight,
      .appearanceValueCenterX = appearanceValueCenterX,
      .firstRowY = firstRowY,
      .rowHeight = rowHeight,
      .settingsScale = settingsScale,
      .settingsContentOffset = settingsContentOffset,
      .confirmScale = confirmScale,
      .confirmButtonWidth = confirmButtonWidth,
      .confirmButtonHeight = confirmButtonHeight,
      .visibleRows = std::max(
          0, static_cast<int>((windowHeight - firstRowY - bottomMargin) / rowHeight)),
      .drawableRows = std::max(
          0, static_cast<int>(std::ceil(
                 (windowHeight - firstRowY - bottomMargin) / rowHeight))),
      .showClearQueryButton = showClearQueryButton};
}

bool contains(const Bounds& bounds, double x, double y) {
  const double left = static_cast<double>(bounds.x);
  const double top = static_cast<double>(bounds.y);
  const double right = left + static_cast<double>(bounds.width);
  const double bottom = top + static_cast<double>(bounds.height);
  return x >= left && x <= right && y >= top && y <= bottom;
}

std::string iconPath(std::string_view filename) {
  const std::string relative = "icons/" + std::string(filename);
  const std::string sourcePath = std::string(FLUX_ASSET_DIR) + "/" + relative;
  if (std::filesystem::exists(sourcePath)) {
    return sourcePath;
  }
  return std::string(FLUX_INSTALL_ASSET_DIR) + "/" + relative;
}

std::string lowercaseAscii(std::string_view value) {
  std::string result(value);
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char character) {
                   return static_cast<char>(std::tolower(character));
                 });
  return result;
}

std::string desktopExecutableName(std::string_view command) {
  while (!command.empty() &&
         std::isspace(static_cast<unsigned char>(command.front()))) {
    command.remove_prefix(1);
  }
  if (command.empty()) {
    return {};
  }
  std::string token;
  if (command.front() == '"') {
    const std::size_t end = command.find('"', 1);
    token = std::string(command.substr(
        1, end == std::string_view::npos ? command.size() - 1 : end - 1));
  } else {
    const std::size_t end = command.find_first_of(" \t\r\n");
    token = std::string(command.substr(0, end));
  }
  const std::size_t slash = token.find_last_of('/');
  return slash == std::string::npos ? token : token.substr(slash + 1);
}

void addDesktopTokens(const std::string& stem,
                      std::unordered_map<std::string, std::string>& aliases,
                      const std::string& icon) {
  std::string token;
  const auto flush = [&] {
    if (token.size() >= 4 && token != "org" && token != "com" &&
        token != "net" && token != "io" && token != "github" &&
        token != "desktop" && token != "electron" && token != "gtk") {
      aliases.emplace(token, icon);
    }
    token.clear();
  };
  for (const char character : stem) {
    if (std::isalnum(static_cast<unsigned char>(character)) != 0) {
      token.push_back(static_cast<char>(
          std::tolower(static_cast<unsigned char>(character))));
    } else {
      flush();
    }
  }
  flush();
}

int iconPathScore(const std::filesystem::path& path) {
  const std::string lower = lowercaseAscii(path.string());
  int score = path.extension() == ".svg" ? 1200 : 0;
  if (lower.find("symbolic") != std::string::npos) {
    score -= 2000;
  }
  if (lower.find("@2x") != std::string::npos) {
    score += 32;
  }
  for (const auto& part : path) {
    const std::string component = part.string();
    const std::size_t separator = component.find('x');
    if (separator == std::string::npos || separator == 0 ||
        separator + 1 >= component.size()) {
      continue;
    }
    bool numeric = true;
    for (std::size_t index = 0; index < component.size(); ++index) {
      if (index == separator) {
        continue;
      }
      if (std::isdigit(static_cast<unsigned char>(component[index])) == 0) {
        numeric = false;
        break;
      }
    }
    if (numeric) {
      score += std::atoi(component.substr(0, separator).c_str());
      break;
    }
  }
  return score;
}

class ApplicationIconResolver {
 public:
  std::string resolve(const pm::Package& package) const {
    build();
    const std::string cacheKey = package.identifier + "\x1f" + package.name;
    const auto cached = packageCache.find(cacheKey);
    if (cached != packageCache.end()) {
      return cached->second;
    }

    std::string icon = lookupIconFor(package.identifier);
    if (icon.empty()) {
      icon = lookupIconFor(package.name);
    }
    packageCache.emplace(cacheKey, icon);
    return icon;
  }

 private:
  std::string lookupIconFor(const std::string& key) const {
    if (key.empty()) {
      return {};
    }
    const std::string lower = lowercaseAscii(key);
    const auto exact = exactDesktopIcons.find(lower);
    if (exact != exactDesktopIcons.end()) {
      const std::string icon = resolveIconReference(exact->second);
      if (!icon.empty()) {
        return icon;
      }
    }
    const auto alias = aliasDesktopIcons.find(lower);
    if (alias != aliasDesktopIcons.end()) {
      const std::string icon = resolveIconReference(alias->second);
      if (!icon.empty()) {
        return icon;
      }
    }
    return resolveIconReference(key);
  }

  std::string resolveIconReference(const std::string& reference) const {
    if (reference.empty()) {
      return {};
    }
    const std::filesystem::path direct(reference);
    if (direct.is_absolute()) {
      std::error_code error;
      if (std::filesystem::is_regular_file(direct, error)) {
        const std::string extension =
            lowercaseAscii(direct.extension().string());
        if (extension == ".png" || extension == ".svg") {
          return direct.string();
        }
      }
    }
    const std::string lower = lowercaseAscii(reference);
    const auto cached = iconFiles.find(lower);
    if (cached != iconFiles.end()) {
      return cached->second;
    }

    std::string bestPath;
    int bestScore = -1000000;
    std::array<std::string, 2> names{reference};
    std::size_t nameCount = 1;
    if (lower != reference) {
      names[nameCount++] = lower;
    }
    for (const std::filesystem::path& directory : iconDirectories) {
      for (std::size_t index = 0; index < nameCount; ++index) {
        for (const char* extension : {".svg", ".png"}) {
          const std::filesystem::path candidate =
              directory / (names[index] + extension);
          std::error_code error;
          if (!std::filesystem::is_regular_file(candidate, error)) {
            continue;
          }
          const int score = iconPathScore(candidate);
          if (score > bestScore) {
            bestScore = score;
            bestPath = candidate.string();
          }
        }
      }
    }
    iconFiles.emplace(lower, bestPath);
    return bestPath;
  }

  void addDesktopFile(const std::filesystem::path& path) const {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
      return;
    }
    std::string line;
    bool inDesktopEntry = false;
    bool sawSection = false;
    std::string icon;
    std::string exec;
    std::string tryExec;
    while (std::getline(input, line)) {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      if (!line.empty() && line.front() == '[') {
        sawSection = true;
        inDesktopEntry = line == "[Desktop Entry]";
        continue;
      }
      if (sawSection && !inDesktopEntry) {
        continue;
      }
      if (line.starts_with("Icon=")) {
        icon = line.substr(5);
      } else if (line.starts_with("Exec=")) {
        exec = line.substr(5);
      } else if (line.starts_with("TryExec=")) {
        tryExec = line.substr(8);
      }
    }
    if (icon.empty()) {
      return;
    }
    const std::string stem = path.stem().string();
    const std::string lowerStem = lowercaseAscii(stem);
    exactDesktopIcons.emplace(lowerStem, icon);
    if (!exec.empty()) {
      exactDesktopIcons.emplace(lowercaseAscii(desktopExecutableName(exec)),
                                icon);
    }
    if (!tryExec.empty()) {
      exactDesktopIcons.emplace(lowercaseAscii(desktopExecutableName(tryExec)),
                                icon);
    }
    addDesktopTokens(stem, aliasDesktopIcons, icon);
  }

  void collectIconDirectory(const std::filesystem::path& directory) const {
    std::error_code error;
    if (std::filesystem::is_directory(directory, error)) {
      iconDirectories.push_back(directory);
    }
  }

  void indexIconThemeRoot(const std::filesystem::path& root) const {
    std::error_code error;
    if (!std::filesystem::is_directory(root, error)) {
      return;
    }
    collectIconDirectory(root);
    collectIconDirectory(root / "apps");
    collectIconDirectory(root / "pixmaps");
    std::filesystem::directory_iterator iterator(
        root, std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::directory_iterator end;
    for (; !error && iterator != end; iterator.increment(error)) {
      std::error_code entryError;
      if (!iterator->is_directory(entryError)) {
        continue;
      }
      const std::filesystem::path theme = iterator->path();
      collectIconDirectory(theme / "apps");
      std::error_code sizeError;
      std::filesystem::directory_iterator sizes(
          theme, std::filesystem::directory_options::skip_permission_denied,
          sizeError);
      const std::filesystem::directory_iterator sizesEnd;
      for (; !sizeError && sizes != sizesEnd; sizes.increment(sizeError)) {
        std::error_code subError;
        if (sizes->is_directory(subError)) {
          collectIconDirectory(sizes->path() / "apps");
        }
      }
    }
  }

  void build() const {
    if (built) {
      return;
    }
    built = true;
    const auto homePath = []() -> std::filesystem::path {
      const char* home = std::getenv("HOME");
      return home != nullptr && home[0] != '\0' ? std::filesystem::path(home)
                                                 : std::filesystem::path{};
    };
    std::vector<std::filesystem::path> dataDirectories;
    if (const char* xdgDataHome = std::getenv("XDG_DATA_HOME");
        xdgDataHome != nullptr && xdgDataHome[0] != '\0') {
      dataDirectories.emplace_back(xdgDataHome);
    } else if (!homePath().empty()) {
      dataDirectories.push_back(homePath() / ".local" / "share");
    }
    if (const char* xdgDataDirs = std::getenv("XDG_DATA_DIRS");
        xdgDataDirs != nullptr && xdgDataDirs[0] != '\0') {
      std::istringstream stream(xdgDataDirs);
      std::string entry;
      while (std::getline(stream, entry, ':')) {
        if (!entry.empty()) {
          dataDirectories.emplace_back(entry);
        }
      }
    } else {
      dataDirectories.emplace_back("/usr/local/share");
      dataDirectories.emplace_back("/usr/share");
    }
    dataDirectories.emplace_back("/var/lib/flatpak/exports/share");
    if (!homePath().empty()) {
      dataDirectories.push_back(homePath() / ".local" / "share" /
                                "flatpak" / "exports" / "share");
    }

    for (const std::filesystem::path& directory : dataDirectories) {
      const std::filesystem::path applications = directory / "applications";
      std::error_code error;
      if (!std::filesystem::is_directory(applications, error)) {
        continue;
      }
      std::filesystem::directory_iterator iterator(
          applications,
          std::filesystem::directory_options::skip_permission_denied, error);
      const std::filesystem::directory_iterator end;
      for (; !error && iterator != end; iterator.increment(error)) {
        std::error_code entryError;
        if (!iterator->is_regular_file(entryError) ||
            iterator->path().extension() != ".desktop") {
          continue;
        }
        addDesktopFile(iterator->path());
      }
    }

    std::vector<std::filesystem::path> iconRoots;
    for (const std::filesystem::path& directory : dataDirectories) {
      iconRoots.push_back(directory / "icons");
    }
    iconRoots.emplace_back("/usr/share/pixmaps");
    if (!homePath().empty()) {
      iconRoots.push_back(homePath() / ".icons");
    }
    for (const std::filesystem::path& root : iconRoots) {
      indexIconThemeRoot(root);
    }
  }

  mutable bool built = false;
  mutable std::unordered_map<std::string, std::string> exactDesktopIcons;
  mutable std::unordered_map<std::string, std::string> aliasDesktopIcons;
  mutable std::unordered_map<std::string, std::string> iconFiles;
  mutable std::vector<std::filesystem::path> iconDirectories;
  mutable std::unordered_map<std::string, std::string> packageCache;
};

void addRoundedRect(std::vector<render::RectItem>& rectangles, const Bounds& bounds,
                    std::array<float, 3> color, float radius,
                    float opacity = 1.0F) {
  if (bounds.width <= 0.0F || bounds.height <= 0.0F) {
    return;
  }
  radius = std::min({radius, bounds.width / 2.0F, bounds.height / 2.0F});
  rectangles.push_back(
      {bounds.x, bounds.y, bounds.width, bounds.height, color, radius, opacity});
}

void addButtonSurface(std::vector<render::RectItem>& rectangles,
                      const Bounds& bounds, std::array<float, 3> fill,
                      std::array<float, 3> border, float hoverAmount,
                      float pressAmount) {
  addRoundedRect(rectangles, bounds, border, 12.0F);
  const float inset = 1.0F;
  const std::array<float, 3> hoverFill{
      std::min(1.0F, fill[0] + 0.08F),
      std::min(1.0F, fill[1] + 0.08F),
      std::min(1.0F, fill[2] + 0.08F)};
  const std::array<float, 3> animatedFill{
      std::clamp(fill[0] + (hoverFill[0] - fill[0]) * hoverAmount +
                     (border[0] - fill[0]) * pressAmount * 0.18F,
                 0.0F, 1.0F),
      std::clamp(fill[1] + (hoverFill[1] - fill[1]) * hoverAmount +
                     (border[1] - fill[1]) * pressAmount * 0.18F,
                 0.0F, 1.0F),
      std::clamp(fill[2] + (hoverFill[2] - fill[2]) * hoverAmount +
                     (border[2] - fill[2]) * pressAmount * 0.18F,
                 0.0F, 1.0F)};
  addRoundedRect(rectangles,
                 {bounds.x + inset, bounds.y + inset,
                  bounds.width - inset * 2.0F, bounds.height - inset * 2.0F},
                 animatedFill, 10.0F);
}

}  // namespace

struct PackageView::Impl {
  struct AnimatedGlyph {
    std::string text;
    std::chrono::steady_clock::time_point started;
    bool entering = false;
  };

  struct DisappearingGlyph {
    std::string text;
    float xOffset = 0.0F;
    std::chrono::steady_clock::time_point started;
    float initialOpacity = 1.0F;
  };

  struct ButtonPress {
    double x = 0.0;
    double y = 0.0;
    std::chrono::steady_clock::time_point started;
  };

  struct SparkParticle {
    float x;
    float y;
    float velocityX;
    float velocityY;
    float age;
    float lifetime;
    float size;
    std::array<float, 3> color;
  };

  struct PackageAppearance {
    std::chrono::steady_clock::time_point started;
    float duration = 0.1F;
  };

  enum class ViewMode { packages, installed, updates };

  enum class ContextAction { none, details, install, remove, update, copyName };

  enum class SliderKind { none, fontSize, iconSize, cornerRadius, borderSize };

  struct ContextMenuItem {
    std::string label;
    std::string icon;
    ContextAction action = ContextAction::none;
  };

  struct ContextMenuState {
    bool open = false;
    std::size_t packageIndex = 0;
    float x = 0.0F;
    float y = 0.0F;
  };

  struct ContextMenuGeometry {
    Bounds panel{};
    float rowHeight = 0.0F;
    int rowCount = 0;
  };

  GLFWwindow* window;
  render::Renderer& renderer;
  pm::Manager packageManager;
  bool flatpakAvailable = false;
  bool aurAvailable = false;
  bool useFlatpak = false;
  bool useAur = false;
  i18n::Catalog catalog;
  bool searchFocused = true;
  bool settingsOpen = false;
  ViewMode view = ViewMode::packages;
  bool cacheConfirmOpen = false;
  bool updatesOpen = false;
  bool packageInfoOpen = false;
  bool cacheClearTask = false;
  bool updateTask = false;
  bool systemUpdateRows = false;
  ViewMode pendingView = ViewMode::packages;
  bool mouseWasDown = false;
  bool rightMouseWasDown = false;
  ContextMenuState contextMenu;
  float contextMenuTransition = 0.0F;
  float infoTransition = 0.0F;
  float categoryTransition = 1.0F;
  float infoScrollOffset = 0.0F;
  bool draggingSearchSelection = false;
  bool draggingPackageScrollbar = false;
  SliderKind activeSlider = SliderKind::none;
  Bounds activeSliderBounds{};
  bool dropdownOpen = false;
  DropdownKind dropdownKind = DropdownKind::none;
  SettingsCategory settingsCategory = SettingsCategory::appearance;
  bool sourceMenuOpen = false;
  bool sourceSubmenuOpen = false;
  mutable float sourceSelectionVisual = 0.0F;
  mutable float sourceSubmenuTransition = 0.0F;
  float sourceSubmenuSelectionVisual = 0.0F;
  bool showPackagesClose = false;
  bool systemLightTheme = false;
  GLFWcursor* pointerCursor = nullptr;
  GLFWcursor* textCursor = nullptr;
  mutable double cursorX = 0.0;
  mutable double cursorY = 0.0;
  mutable float scrollOffset = 0.0F;
  mutable float scrollPosition = 0.0F;
  mutable float packageScrollbarHover = 0.0F;
  bool packageListExiting = false;
  float packageListTransition = 1.0F;
  float settingsTransition = 0.0F;
  float dropdownTransition = 0.0F;
  float reloadSpinAngle = 0.0F;
  float reloadSpinMinimum = 0.0F;
  float clearQueryButtonTransition = 0.0F;
  float fontSizeTransition = 1.0F;
  double dropdownScrollRemainder = 0.0;
  mutable float lastQueryViewStartWidth = 0.0F;
  int dropdownScroll = 0;
  int dropdownHighlightedIndex = 0;
  int previousFontSize = kDefaultFontSize;
  std::size_t queryCursor = 0;
  std::size_t selectionAnchor = std::string::npos;
  std::string query;
  std::string status;
  std::string settingsStatus;
  pm::Package infoPackage;
  UserSettings settings;
  std::chrono::steady_clock::time_point animationEpoch =
      std::chrono::steady_clock::now();
  std::chrono::steady_clock::time_point lastCaretActivity =
      std::chrono::steady_clock::now();
  std::chrono::steady_clock::time_point lastUpdateTime =
      std::chrono::steady_clock::now();
  std::chrono::steady_clock::time_point nextSystemThemeCheck =
      std::chrono::steady_clock::now();
  float frameDeltaSeconds = 0.0F;
  mutable float cornerScale = 1.0F;
  mutable std::unordered_map<std::string, float> hoverAmounts;
  mutable std::unordered_map<std::string, ButtonPress> buttonPressTimes;
  mutable std::unordered_map<std::string, float> switchPositions;
  mutable std::unordered_map<std::string, PackageAppearance>
      packageAppearanceStarts;
  mutable bool hoverInputEnabled = true;
  std::vector<pm::Package> packages;
  std::vector<pm::Package> installedPackages;
  std::vector<pm::Package> updatePackages;
  std::vector<pm::Package> savedPackages;
  std::string savedPackagesQuery;
  mutable ApplicationIconResolver applicationIcons;
  std::vector<render::FontFace> fontFaces;
  std::vector<std::string> fontFamilies;
  std::vector<render::FontFace> dropdownChoices;
  std::vector<std::string> dropdownThemeChoices;
  std::vector<CustomTheme> customThemes;
  std::vector<std::string> dropdownLanguageChoices;
  std::vector<SparkParticle> sparkParticles;
  std::mt19937 sparkRandom{std::random_device{}()};
  std::vector<AnimatedGlyph> queryGlyphs;
  std::vector<DisappearingGlyph> disappearingGlyphs;
  std::string activeActionPackage;
  std::atomic<float> searchProgress{0.0F};
  std::atomic<float> actionProgress{0.0F};
  std::future<std::vector<pm::Package>> searchTask;
  std::future<void> actionTask;
  struct PendingPackageDetails {
    std::uint64_t requestId = 0;
    std::future<pm::Package> future;
  };
  std::uint64_t detailsRequestId = 0;
  std::vector<PendingPackageDetails> detailsTasks;

  Impl(core::Window& owner, render::Renderer& rendererRef,
       pm::Manager selectedManager, bool flatpakEnabled, bool aurEnabled)
      : window(owner.nativeHandle()),
        renderer(rendererRef),
        packageManager(selectedManager),
        flatpakAvailable(flatpakEnabled),
        aurAvailable(aurEnabled && selectedManager == pm::Manager::pacman),
        catalog(i18n::Catalog::fromSystemLocale()) {
    settings = loadSettings();
    useFlatpak = flatpakAvailable &&
                 (packageManager == pm::Manager::none ||
                  settings.flatpakSource);
    useAur = aurAvailable && settings.aurSource;
    sourceSubmenuSelectionVisual = useAur ? 1.0F : 0.0F;
    customThemes = loadCustomThemes();
    if (!settings.customTheme.empty() &&
        std::none_of(customThemes.begin(), customThemes.end(), [this](const CustomTheme& theme) {
          return theme.path == settings.customTheme;
        })) {
      settings.customTheme.clear();
    }
    catalog = i18n::Catalog::fromLanguage(
        settings.language == "system" ? std::string_view{} : settings.language);
    status = catalog.text("status.initial");
    if (!settingsPath().empty() && !std::filesystem::exists(settingsPath()) &&
        std::filesystem::exists(legacySettingsPath())) {
      try { saveSettings(settings); } catch (...) { }
    }
    if (settings.restoreLastSearch) {
      query = settings.lastSearch;
      queryCursor = query.size();
    }
    renderer.setFontSize(settings.fontSize);
    previousFontSize = settings.fontSize;
    systemLightTheme = systemPreferredLightTheme().value_or(false);
    nextSystemThemeCheck =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    pointerCursor = glfwCreateStandardCursor(GLFW_HAND_CURSOR);
    textCursor = glfwCreateStandardCursor(GLFW_IBEAM_CURSOR);
    fontFaces = renderer.fontFaces();
    if (!settings.fontPath.empty()) {
      try {
        renderer.setFontFace(settings.fontPath);
      } catch (const std::exception& error) {
        settingsStatus = catalog.format(
            "settings.error.loadFont", {{"error", error.what()}});
        // Fall back to the system font instead of pinning a replacement path.
        settings.fontPath.clear();
      }
    }
    if (std::none_of(fontFaces.begin(), fontFaces.end(),
                     [this](const render::FontFace& font) {
                       return font.path == renderer.fontFacePath();
                     })) {
      fontFaces.push_back({renderer.fontFacePath(), renderer.fontFamily(),
                           renderer.fontStyle()});
      std::sort(fontFaces.begin(), fontFaces.end(),
                [](const render::FontFace& left, const render::FontFace& right) {
                  if (left.family != right.family) {
                    return left.family < right.family;
                  }
                  if (left.style != right.style) {
                    return left.style < right.style;
                  }
                  return left.path < right.path;
                });
    }
    for (const render::FontFace& font : fontFaces) {
      if (fontFamilies.empty() || fontFamilies.back() != font.family) {
        fontFamilies.push_back(font.family);
      }
    }
    if (packageManager == pm::Manager::none && !useFlatpak) {
      status = catalog.text("status.unsupported");
    }
    syncQueryGlyphs();
    glfwSetWindowUserPointer(window, this);
    glfwSetCharCallback(window, onCharacter);
    glfwSetKeyCallback(window, onKey);
    glfwSetScrollCallback(window, onScroll);
  }

  ~Impl() {
    glfwSetCharCallback(window, nullptr);
    glfwSetKeyCallback(window, nullptr);
    glfwSetScrollCallback(window, nullptr);
    glfwSetWindowUserPointer(window, nullptr);
    glfwSetCursor(window, nullptr);
    if (pointerCursor != nullptr) {
      glfwDestroyCursor(pointerCursor);
    }
    if (textCursor != nullptr) {
      glfwDestroyCursor(textCursor);
    }
  }

  bool themeIsLight() const {
    if (!settings.customTheme.empty()) {
      const auto selected = std::find_if(
          customThemes.begin(), customThemes.end(), [this](const CustomTheme& theme) {
            return theme.path == settings.customTheme;
          });
      if (selected != customThemes.end()) return selected->light;
    }
    return settings.themeMode == ThemeMode::light ||
           (settings.themeMode == ThemeMode::system && systemLightTheme);
  }

  const Palette& currentPalette() const {
    if (!settings.customTheme.empty()) {
      const auto selected = std::find_if(
          customThemes.begin(), customThemes.end(), [this](const CustomTheme& theme) {
            return theme.path == settings.customTheme;
          });
      if (selected != customThemes.end()) return selected->palette;
    }
    return themeIsLight() ? kLightPalette : kDarkPalette;
  }

  std::string currentThemeName() const {
    if (!settings.customTheme.empty()) {
      const auto selected = std::find_if(
          customThemes.begin(), customThemes.end(), [this](const CustomTheme& theme) {
            return theme.path == settings.customTheme;
          });
      if (selected != customThemes.end()) return selected->name;
    }
    return themeModeLabel(settings.themeMode, catalog);
  }

  void updateCursor(const Layout& layout, int width, int height) const {
    // Keep hover/focus state in sync with the real cursor position.
    double mouseX = 0.0;
    double mouseY = 0.0;
    int windowWidth = 0;
    int windowHeight = 0;
    glfwGetCursorPos(window, &mouseX, &mouseY);
    glfwGetWindowSize(window, &windowWidth, &windowHeight);
    if (windowWidth > 0 && windowHeight > 0 && width > 0 && height > 0) {
      cursorX = mouseX * static_cast<double>(width) / static_cast<double>(windowWidth);
      cursorY = mouseY * static_cast<double>(height) / static_cast<double>(windowHeight);
    }
    bool pointer = false;
    bool text = false;
    if (contextMenu.open) {
      const ContextMenuGeometry geometry = contextMenuGeometry(width, height);
      pointer = contains(geometry.panel, cursorX, cursorY);
      glfwSetCursor(window,
                    pointer && pointerCursor != nullptr ? pointerCursor : nullptr);
      return;
    }
    if ((dropdownOpen || dropdownTransition > 0.005F) &&
        dropdownKind == DropdownKind::source && !settingsOpen) {
      const DropdownGeometry geometry = dropdownGeometry(layout);
      pointer = contains(geometry.panel, cursorX, cursorY);
      if (sourceSubmenuOpen) {
        pointer = pointer ||
                  contains(sourceSubmenuGeometry(layout).panel, cursorX, cursorY);
      }
      if (showPackagesClose) {
        pointer = pointer || contains(layout.packagesCloseButton, cursorX, cursorY);
      }
      pointer = pointer || contains(layout.packagesButton, cursorX, cursorY);
      glfwSetCursor(window,
                    pointer && pointerCursor != nullptr ? pointerCursor : nullptr);
      return;
    }
    if (packageInfoOpen || infoTransition > 0.005F) {
      pointer = contains(layout.infoDialogCloseButton, cursorX, cursorY);
    } else if (updatesOpen) {
      pointer = contains(layout.cancelUpdateButton, cursorX, cursorY) ||
                contains(layout.confirmUpdateButton, cursorX, cursorY);
    } else if (cacheConfirmOpen) {
      pointer = contains(layout.cancelCacheButton, cursorX, cursorY) ||
                contains(layout.confirmCacheButton, cursorX, cursorY);
    } else if (settingsOpen) {
      if (dropdownOpen) {
        const DropdownGeometry geometry = dropdownGeometry(layout);
        if (contains(geometry.panel, cursorX, cursorY)) {
          glfwSetCursor(window,
                        pointerCursor != nullptr ? pointerCursor : nullptr);
          return;
        }
      }
      pointer =
          contains(layout.settingsHeaderCloseButton, cursorX, cursorY) ||
          contains(layout.closeSettingsButton, cursorX, cursorY) ||
          contains(layout.appearanceTab, cursorX, cursorY) ||
          contains(layout.behaviorTab, cursorX, cursorY) ||
          contains(layout.themesTab, cursorX, cursorY) ||
          contains(layout.systemTab, cursorX, cursorY);
      if (settingsCategory == SettingsCategory::appearance) {
        pointer = pointer || contains(layout.fontSizeSlider, cursorX, cursorY) ||
                  contains(layout.fontFamilyButton, cursorX, cursorY) ||
                  contains(layout.fontStyleButton, cursorX, cursorY) ||
                  contains(layout.languageButton, cursorX, cursorY) ||
                  contains(layout.iconSizeSlider, cursorX, cursorY) ||
                  contains(layout.cornerRadiusSlider, cursorX, cursorY) ||
                  contains(layout.borderSizeSlider, cursorX, cursorY);
      } else if (settingsCategory == SettingsCategory::themes) {
        pointer = pointer || contains(layout.themeButton, cursorX, cursorY);
      } else if (settingsCategory == SettingsCategory::behavior) {
        pointer = pointer || contains(layout.densityButton, cursorX, cursorY) ||
                  contains(layout.descriptionsButton, cursorX, cursorY) ||
                  contains(layout.smoothScrollButton, cursorX, cursorY) ||
                  contains(layout.sparkButton, cursorX, cursorY) ||
                  contains(layout.animationButton, cursorX, cursorY) ||
                  contains(layout.restoreSearchButton, cursorX, cursorY);
      } else {
        pointer = pointer || contains(layout.clearCacheButton, cursorX, cursorY) ||
                  contains(layout.resetSettingsButton, cursorX, cursorY);
      }
    } else if (!packageInfoOpen) {
      text = (view == ViewMode::packages || view == ViewMode::installed ||
              view == ViewMode::updates) &&
             contains(layout.searchField, cursorX, cursorY);
      pointer = contains(layout.packagesButton, cursorX, cursorY) ||
                contains(layout.settingsButton, cursorX, cursorY) ||
                (hasManager() &&
                 (contains(layout.installedButton, cursorX, cursorY) ||
                  contains(layout.updatesButton, cursorX, cursorY))) ||
                (showPackagesClose &&
                 contains(layout.packagesCloseButton, cursorX, cursorY)) ||
                (view == ViewMode::updates &&
                 contains(layout.reloadButton, cursorX, cursorY)) ||
                contains(layout.searchButton, cursorX, cursorY) ||
                ((view == ViewMode::packages ||
                  view == ViewMode::installed ||
                  view == ViewMode::updates) &&
                 layout.showClearQueryButton &&
                 clearQueryButtonTransition > 0.005F &&
                 contains(layout.clearQueryButton, cursorX, cursorY));
      pointer = pointer ||
                (layout.visibleRows > 0 &&
                 packages.size() > static_cast<std::size_t>(layout.visibleRows) &&
                 contains(scrollbarHoverBounds(layout), cursorX, cursorY));
      {
        const std::size_t first = std::min(
            static_cast<std::size_t>(std::floor(scrollPosition)), packages.size());
        const float fraction = scrollPosition - std::floor(scrollPosition);
        const int rows = layout.drawableRows + (fraction > 0.0F ? 1 : 0);
        const float listBottom =
            layout.resultsPanel.y + layout.resultsPanel.height;
        const float cursorYFloat = static_cast<float>(cursorY);
        if (cursorYFloat >= layout.firstRowY && cursorYFloat < listBottom) {
          for (int row = 0; row < rows; ++row) {
            const std::size_t index = first + static_cast<std::size_t>(row);
            if (index >= packages.size()) {
              break;
            }
            const float rowY =
                layout.firstRowY +
                (static_cast<float>(row) - fraction) * layout.rowHeight;
            const Bounds help{
                layout.helpButtonX,
                rowY + (layout.rowHeight - layout.helpButtonWidth) / 2.0F,
                layout.helpButtonWidth, layout.helpButtonWidth};
            const Bounds action{
                layout.actionButtonX,
                rowY + (layout.rowHeight - layout.actionButtonHeight) / 2.0F,
                layout.actionButtonWidth, layout.actionButtonHeight};
            pointer = pointer || contains(help, cursorX, cursorY) ||
                      contains(action, cursorX, cursorY);
          }
        }
      }
    }

    text = text && !pointer;
    glfwSetCursor(window, text && textCursor != nullptr
                              ? textCursor
                              : pointer && pointerCursor != nullptr ? pointerCursor
                                                                    : nullptr);
  }

  pm::Manager activeManager() const {
    if (useFlatpak) {
      return pm::Manager::flatpak;
    }
    if (useAur && aurAvailable && packageManager == pm::Manager::pacman) {
      return pm::Manager::aur;
    }
    return packageManager;
  }

  bool hasManager() const {
    return activeManager() != pm::Manager::none;
  }

  bool sourceSwitcherAvailable() const {
    return packageManager != pm::Manager::none &&
           (flatpakAvailable ||
            (packageManager == pm::Manager::pacman && aurAvailable));
  }

  bool aurSubmenuAvailable() const {
    return packageManager == pm::Manager::pacman && aurAvailable;
  }

  void resetAfterSourceChange(bool keepSourceMenu = false) {
    contextMenu.open = false;
    if (!keepSourceMenu) {
      sourceMenuOpen = false;
      sourceSubmenuOpen = false;
    }
    packages.clear();
    savedPackages.clear();
    installedPackages.clear();
    updatePackages.clear();
    packageAppearanceStarts.clear();
    packageListExiting = false;
    scrollOffset = scrollPosition = 0.0F;
    if (view == ViewMode::installed) {
      startInstalledSearch();
    } else if (view == ViewMode::updates) {
      startUpdateSearch();
    } else if (!query.empty()) {
      startSearch();
    } else {
      beginPackageListExit();
      status = catalog.text("status.initial");
    }
  }

  void setPackageSource(bool flatpak, bool keepSourceMenu = false) {
    if (busy()) {
      return;
    }
    if (flatpak && !flatpakAvailable) {
      return;
    }
    if (!flatpak && packageManager == pm::Manager::none) {
      return;
    }
    if (flatpak == useFlatpak) {
      return;
    }
    useFlatpak = flatpak;
    settings.flatpakSource = flatpak;
    persistSettings();
    resetAfterSourceChange(keepSourceMenu);
  }

  void setSystemSource(bool aur, bool keepSourceMenu = false) {
    if (busy()) {
      return;
    }
    if (!aurSubmenuAvailable()) {
      return;
    }
    if (!useFlatpak && useAur == aur) {
      return;
    }
    useAur = aur;
    useFlatpak = false;
    settings.aurSource = aur;
    settings.flatpakSource = false;
    persistSettings();
    resetAfterSourceChange(keepSourceMenu);
  }

  bool busy() const {
    return searchTask.valid() || actionTask.valid();
  }

  Bounds scrollbarThumb(const Layout& layout) const {
    const Bounds& track = layout.packageScrollbarTrack;
    if (layout.visibleRows <= 0 ||
        packages.size() <= static_cast<std::size_t>(layout.visibleRows) ||
        track.height <= 0.0F) {
      return {};
    }
    const float thumbHeight =
        std::min(track.height,
                 std::max(28.0F, track.height *
                                     static_cast<float>(layout.visibleRows) /
                                     static_cast<float>(packages.size())));
    const int maxOffset =
        std::max(0, static_cast<int>(packages.size()) - layout.visibleRows);
    const float scrollFraction =
        maxOffset > 0
            ? std::clamp(scrollPosition / static_cast<float>(maxOffset), 0.0F, 1.0F)
            : 0.0F;
    return {track.x, track.y + (track.height - thumbHeight) * scrollFraction,
            track.width, thumbHeight};
  }

  Bounds scrollbarHoverBounds(const Layout& layout) const {
    Bounds bounds = layout.packageScrollbarTrack;
    bounds.x -= 5.0F;
    bounds.width += 5.0F;
    return bounds;
  }

  void clampScroll(const Layout& layout) const {
    const int maxOffset =
        std::max(0, static_cast<int>(packages.size()) - layout.visibleRows);
    const float maxOffsetF = static_cast<float>(maxOffset);
    scrollOffset = std::clamp(scrollOffset, 0.0F, maxOffsetF);
    scrollPosition = std::clamp(scrollPosition, 0.0F, maxOffsetF);
  }

  void setScrollFromCursor(const Layout& layout) {
    const Bounds& track = layout.packageScrollbarTrack;
    const Bounds thumb = scrollbarThumb(layout);
    const int maxOffset =
        std::max(0, static_cast<int>(packages.size()) - layout.visibleRows);
    const float movableTrack = track.height - thumb.height;
    if (maxOffset == 0 || movableTrack <= 0.0F) {
      return;
    }
    const float fraction = std::clamp(
        (static_cast<float>(cursorY) - track.y - thumb.height * 0.5F) /
            movableTrack,
        0.0F, 1.0F);
    scrollOffset = fraction * static_cast<float>(maxOffset);
    scrollPosition = scrollOffset;
  }

  static Impl* fromWindow(GLFWwindow* window) {
    return static_cast<Impl*>(glfwGetWindowUserPointer(window));
  }

  bool hasSelection() const {
    return selectionAnchor != std::string::npos && selectionAnchor != queryCursor;
  }

  void eraseSelection() {
    if (!hasSelection()) {
      selectionAnchor = std::string::npos;
      return;
    }
    const std::size_t first = std::min(selectionAnchor, queryCursor);
    const std::size_t last = std::max(selectionAnchor, queryCursor);
    query.erase(first, last - first);
    queryCursor = first;
    selectionAnchor = std::string::npos;
  }

  void moveCursor(std::size_t position, bool extendSelection) {
    if (extendSelection) {
      if (selectionAnchor == std::string::npos) {
        selectionAnchor = queryCursor;
      }
    } else {
      selectionAnchor = std::string::npos;
    }
    queryCursor = std::min(position, query.size());
    lastCaretActivity = std::chrono::steady_clock::now();
  }

  float glyphTransition(std::chrono::steady_clock::time_point started) const {
    const float elapsed =
        std::chrono::duration<float>(std::chrono::steady_clock::now() - started)
            .count();
    const float progress = std::clamp(elapsed / 0.16F, 0.0F, 1.0F);
    return progress * progress * (3.0F - 2.0F * progress);
  }

  void syncQueryGlyphs() {
    const std::string placeholder = catalog.text(
        view == ViewMode::updates ? "updates.placeholder" : "search.placeholder");
    const std::vector<std::string> target = splitCodepoints(
        query.empty() ? std::string_view(placeholder) : std::string_view(query));
    if (!settings.animations) {
      queryGlyphs.clear();
      queryGlyphs.reserve(target.size());
      const auto now = std::chrono::steady_clock::now();
      for (const std::string& glyph : target) {
        queryGlyphs.push_back({glyph, now, false});
      }
      disappearingGlyphs.clear();
      return;
    }

    const std::size_t oldCount = queryGlyphs.size();
    const std::size_t newCount = target.size();
    std::vector<std::vector<std::size_t>> common(
        oldCount + 1, std::vector<std::size_t>(newCount + 1));
    for (std::size_t oldIndex = oldCount; oldIndex > 0; --oldIndex) {
      for (std::size_t newIndex = newCount; newIndex > 0; --newIndex) {
        const std::size_t oldPosition = oldIndex - 1;
        const std::size_t newPosition = newIndex - 1;
        common[oldPosition][newPosition] =
            queryGlyphs[oldPosition].text == target[newPosition]
                ? 1 + common[oldPosition + 1][newPosition + 1]
                : std::max(common[oldPosition + 1][newPosition],
                           common[oldPosition][newPosition + 1]);
      }
    }

    const std::size_t missing = std::string::npos;
    std::vector<std::size_t> oldToNew(oldCount, missing);
    std::vector<std::size_t> newToOld(newCount, missing);
    std::size_t oldIndex = 0;
    std::size_t newIndex = 0;
    while (oldIndex < oldCount && newIndex < newCount) {
      if (queryGlyphs[oldIndex].text == target[newIndex]) {
        oldToNew[oldIndex] = newIndex;
        newToOld[newIndex] = oldIndex;
        ++oldIndex;
        ++newIndex;
      } else if (common[oldIndex + 1][newIndex] >=
                 common[oldIndex][newIndex + 1]) {
        ++oldIndex;
      } else {
        ++newIndex;
      }
    }

    const auto now = std::chrono::steady_clock::now();
    float oldPrefixWidth = 0.0F;
    for (std::size_t index = 0; index < oldCount; ++index) {
      if (oldToNew[index] == missing) {
        const AnimatedGlyph& removed = queryGlyphs[index];
        const float opacity =
            removed.entering ? glyphTransition(removed.started) : 1.0F;
        if (opacity > 0.02F) {
          const float delay =
              (static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX)) *
              0.18F;
          disappearingGlyphs.push_back(
              {removed.text, oldPrefixWidth - lastQueryViewStartWidth,
               now + std::chrono::duration_cast<
                         std::chrono::steady_clock::duration>(
                         std::chrono::duration<float>(delay)),
               opacity});
        }
      }
      oldPrefixWidth += renderer.measureText(queryGlyphs[index].text);
    }

    std::vector<AnimatedGlyph> updated;
    updated.reserve(newCount);
    for (std::size_t index = 0; index < newCount; ++index) {
      if (newToOld[index] != missing) {
        updated.push_back(queryGlyphs[newToOld[index]]);
      } else {
        updated.push_back({target[index], now, true});
      }
    }
    queryGlyphs = std::move(updated);
    std::erase_if(disappearingGlyphs, [now](const DisappearingGlyph& glyph) {
      return std::chrono::duration<float>(now - glyph.started).count() >= 0.16F;
    });
    if (disappearingGlyphs.size() > 512) {
      disappearingGlyphs.erase(disappearingGlyphs.begin(),
                               disappearingGlyphs.end() - 512);
    }
  }

  void applyInstalledFilter(bool updateStatus, bool resetAppearance) {
    packages.clear();
    packages.reserve(installedPackages.size());
    for (const pm::Package& package : installedPackages) {
      if (packageMatchesInstalledQuery(package, query)) {
        packages.push_back(package);
      }
    }
    if (resetAppearance) {
      packageAppearanceStarts.clear();
    }
    packageListExiting = false;
    packageListTransition = 1.0F;
    scrollOffset = 0.0F;
    scrollPosition = 0.0F;
    if (updateStatus) {
      if (installedPackages.empty()) {
        status = catalog.text("installed.none");
      } else if (packages.empty()) {
        status = catalog.text("installed.noMatches");
      } else if (!query.empty()) {
        status = catalog.format("installed.foundQuery",
                                {{"count", std::to_string(packages.size())}});
      } else {
        status = catalog.format("installed.found",
                                {{"count", std::to_string(packages.size())}});
      }
    }
  }

  void applyUpdatesFilter(bool updateStatus, bool resetAppearance) {
    packages.clear();
    packages.reserve(updatePackages.size());
    for (const pm::Package& package : updatePackages) {
      if (packageMatchesInstalledQuery(package, query)) {
        packages.push_back(package);
      }
    }
    if (resetAppearance) {
      packageAppearanceStarts.clear();
    }
    packageListExiting = false;
    packageListTransition = 1.0F;
    scrollOffset = 0.0F;
    scrollPosition = 0.0F;
    if (updateStatus) {
      if (updatePackages.empty()) {
        status = catalog.text("updates.none");
      } else if (packages.empty()) {
        status = catalog.text("updates.noMatches");
      } else if (!query.empty()) {
        status = catalog.format("updates.foundQuery",
                                {{"count", std::to_string(packages.size())}});
      } else {
        status = catalog.format("updates.found",
                                {{"count", std::to_string(packages.size())}});
      }
    }
  }

  void queryChanged() {
    syncQueryGlyphs();
    lastCaretActivity = std::chrono::steady_clock::now();
    if (view == ViewMode::installed) {
      if (searchTask.valid()) {
        packages.clear();
        packageAppearanceStarts.clear();
        packageListExiting = false;
        scrollOffset = 0.0F;
        scrollPosition = 0.0F;
      } else {
        applyInstalledFilter(true, false);
      }
      return;
    }
    if (view == ViewMode::updates) {
      if (searchTask.valid()) {
        packages.clear();
        packageAppearanceStarts.clear();
        packageListExiting = false;
        scrollOffset = 0.0F;
        scrollPosition = 0.0F;
      } else {
        applyUpdatesFilter(true, false);
      }
      return;
    }
    packages.clear();
    scrollOffset = 0;
    scrollPosition = 0.0F;
    status = catalog.text("status.pressSearch");
  }

  void clearQuery() {
    query.clear();
    queryCursor = 0;
    selectionAnchor = std::string::npos;
    queryChanged();
  }

  std::size_t previousWordPosition() const {
    std::size_t position = queryCursor;
    while (position > 0) {
      const std::size_t previous = previousCodepointPosition(query, position);
      const char32_t codepoint = decodeCodepoint(query, previous).value;
      if (codepoint >= 128 ||
          !std::isspace(static_cast<unsigned char>(codepoint))) {
        break;
      }
      position = previous;
    }
    while (position > 0) {
      const std::size_t previous = previousCodepointPosition(query, position);
      const char32_t codepoint = decodeCodepoint(query, previous).value;
      if (codepoint < 128 &&
          std::isspace(static_cast<unsigned char>(codepoint))) {
        break;
      }
      position = previous;
    }
    return position;
  }

  std::pair<std::size_t, std::size_t> queryViewRange(float availableWidth) const {
    const float width = std::max(0.0F, availableWidth);
    std::size_t start = queryCursor;
    std::size_t end = queryCursor;
    float usedWidth = 0.0F;
    float rightWidth = 0.0F;
    const float rightBudget = width * 0.55F;

    while (end < query.size()) {
      const std::size_t next = nextCodepointPosition(query, end);
      const float glyphWidth =
          renderer.measureText(std::string_view(query).substr(end, next - end));
      if ((usedWidth + glyphWidth > width && end != queryCursor) ||
          (rightWidth + glyphWidth > rightBudget && end != queryCursor)) {
        break;
      }
      end = next;
      usedWidth += glyphWidth;
      rightWidth += glyphWidth;
    }
    while (start > 0) {
      const std::size_t previous = previousCodepointPosition(query, start);
      const float glyphWidth =
          renderer.measureText(std::string_view(query).substr(previous, start - previous));
      if (usedWidth + glyphWidth > width) {
        break;
      }
      start = previous;
      usedWidth += glyphWidth;
    }
    while (end < query.size()) {
      const std::size_t next = nextCodepointPosition(query, end);
      const float glyphWidth =
          renderer.measureText(std::string_view(query).substr(end, next - end));
      if (usedWidth + glyphWidth > width) {
        break;
      }
      end = next;
      usedWidth += glyphWidth;
    }
    return {start, end};
  }

  std::size_t queryPositionAtCursor(float availableWidth, float textLeft) const {
    const auto [start, end] = queryViewRange(availableWidth);
    const float targetX =
        static_cast<float>(std::max(0.0, cursorX - static_cast<double>(textLeft)));
    float textWidth = 0.0F;
    for (std::size_t position = start; position < end;) {
      const std::size_t next = nextCodepointPosition(query, position);
      const float glyphWidth =
          renderer.measureText(std::string_view(query).substr(position, next - position));
      if (targetX < textWidth + glyphWidth * 0.5F) {
        return position;
      }
      textWidth += glyphWidth;
      position = next;
    }
    return end;
  }

  std::size_t nextWordPosition() const {
    std::size_t position = queryCursor;
    while (position < query.size()) {
      const char32_t codepoint = decodeCodepoint(query, position).value;
      if (codepoint < 128 &&
          std::isspace(static_cast<unsigned char>(codepoint))) {
        break;
      }
      position = nextCodepointPosition(query, position);
    }
    while (position < query.size()) {
      const char32_t codepoint = decodeCodepoint(query, position).value;
      if (codepoint >= 128 ||
          !std::isspace(static_cast<unsigned char>(codepoint))) {
        break;
      }
      position = nextCodepointPosition(query, position);
    }
    return position;
  }

  static void onCharacter(GLFWwindow* window, unsigned int codepoint) {
    Impl* self = fromWindow(window);
    if (self == nullptr || !self->searchFocused ||
        !(self->view == ViewMode::packages ||
          self->view == ViewMode::installed ||
          self->view == ViewMode::updates) ||
        self->settingsOpen || self->updatesOpen || self->cacheConfirmOpen ||
        self->packageInfoOpen || self->infoTransition > 0.005F ||
        self->contextMenu.open || self->dropdownOpen || codepoint < 32 ||
        (codepoint >= 0x7F && codepoint <= 0x9F) || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
      return;
    }
    const std::size_t selectedBytes =
        self->hasSelection()
            ? std::max(self->selectionAnchor, self->queryCursor) -
                  std::min(self->selectionAnchor, self->queryCursor)
            : 0;
    const std::string inserted = encodeCodepoint(static_cast<char32_t>(codepoint));
    if (self->query.size() - selectedBytes + inserted.size() >
        kMaximumQueryBytes) {
      return;
    }
    self->eraseSelection();
    self->query.insert(self->queryCursor, inserted);
    self->queryCursor += inserted.size();
    self->queryChanged();
  }

  static void onKey(GLFWwindow* window, int key, int, int action, int modifiers) {
    Impl* self = fromWindow(window);
    if (self == nullptr || (action != GLFW_PRESS && action != GLFW_REPEAT)) {
      return;
    }
    if (key == GLFW_KEY_ESCAPE) {
      if (self->contextMenu.open) {
        self->contextMenu.open = false;
      } else if (self->packageInfoOpen) {
        self->packageInfoOpen = false;
      } else if (self->dropdownOpen) {
        self->dropdownOpen = false;
        self->sourceSubmenuOpen = false;
        self->sourceMenuOpen = false;
        self->showPackagesClose = false;
      } else if (self->cacheConfirmOpen) {
        self->cacheConfirmOpen = false;
      } else if (self->updatesOpen) {
        self->updatesOpen = false;
      } else if (self->settingsOpen) {
        self->settingsOpen = false;
        self->activeSlider = SliderKind::none;
      } else if ((self->view == ViewMode::packages ||
                  self->view == ViewMode::installed ||
                  self->view == ViewMode::updates) &&
                 self->searchFocused && !self->query.empty()) {
        self->clearQuery();
      } else if (self->view != ViewMode::packages) {
        self->showPackages();
      }
      return;
    }
    if (self->settingsOpen && self->dropdownOpen) {
      if (key == GLFW_KEY_UP) {
        self->moveDropdownHighlight(-1);
        return;
      }
      if (key == GLFW_KEY_DOWN) {
        self->moveDropdownHighlight(1);
        return;
      }
      if (key == GLFW_KEY_HOME) {
        self->dropdownHighlightedIndex = 0;
        self->dropdownScroll = 0;
        return;
      }
      if (key == GLFW_KEY_END) {
        self->dropdownHighlightedIndex =
            static_cast<int>(self->dropdownChoiceCount()) - 1;
        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        const Layout layout = makeLayout(
            width, height, self->renderer, self->settings.compactList,
            self->view == ViewMode::updates,
            !self->settingsOpen && self->sourceSwitcherAvailable());
        const int visibleRows = self->dropdownGeometry(layout).visibleRows;
        self->dropdownScroll = std::max(
            0, self->dropdownHighlightedIndex - visibleRows + 1);
        return;
      }
      if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
        self->selectDropdownChoice(self->dropdownHighlightedIndex);
        return;
      }
    }
    if (self->settingsOpen || self->updatesOpen || self->cacheConfirmOpen ||
        self->packageInfoOpen || self->infoTransition > 0.005F ||
        self->contextMenu.open || self->dropdownOpen || !self->searchFocused) {
      return;
    }

    const bool control = (modifiers & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER)) != 0;
    const bool shift = (modifiers & GLFW_MOD_SHIFT) != 0;
    if (control && key == GLFW_KEY_A) {
      self->selectionAnchor = 0;
      self->queryCursor = self->query.size();
      self->lastCaretActivity = std::chrono::steady_clock::now();
    } else if (control && (key == GLFW_KEY_C || key == GLFW_KEY_X)) {
      if (self->hasSelection()) {
        const std::size_t first =
            std::min(self->selectionAnchor, self->queryCursor);
        const std::size_t last =
            std::max(self->selectionAnchor, self->queryCursor);
        const std::string selected = self->query.substr(first, last - first);
        glfwSetClipboardString(window, selected.c_str());
        if (key == GLFW_KEY_X) {
          self->eraseSelection();
          self->queryChanged();
        }
      }
    } else if (control && key == GLFW_KEY_V) {
      const char* clipboard = glfwGetClipboardString(window);
      if (clipboard != nullptr) {
        std::string pasted;
        const std::string_view clipboardText(clipboard);
        const std::size_t selectedBytes =
            self->hasSelection()
                ? std::max(self->selectionAnchor, self->queryCursor) -
                      std::min(self->selectionAnchor, self->queryCursor)
                : 0;
        const std::size_t availableBytes =
            kMaximumQueryBytes - (self->query.size() - selectedBytes);
        for (std::size_t offset = 0; offset < clipboardText.size();) {
          const DecodedCodepoint decoded = decodeCodepoint(clipboardText, offset);
          offset += decoded.length;
          if (decoded.value < 32 ||
              (decoded.value >= 0x7F && decoded.value <= 0x9F)) {
            continue;
          }
          const std::string encoded = encodeCodepoint(decoded.value);
          if (pasted.size() + encoded.size() > availableBytes) {
            break;
          }
          pasted += encoded;
        }
        if (!pasted.empty()) {
          self->eraseSelection();
          self->query.insert(self->queryCursor, pasted);
          self->queryCursor += pasted.size();
          self->queryChanged();
        }
      }
    } else if (key == GLFW_KEY_BACKSPACE) {
      if (self->hasSelection()) {
        self->eraseSelection();
        self->queryChanged();
      } else if (self->queryCursor > 0) {
        const std::size_t first = control ? self->previousWordPosition()
                                          : previousCodepointPosition(
                                                self->query, self->queryCursor);
        self->query.erase(first, self->queryCursor - first);
        self->queryCursor = first;
        self->selectionAnchor = std::string::npos;
        self->queryChanged();
      }
    } else if (key == GLFW_KEY_DELETE) {
      if (self->hasSelection()) {
        self->eraseSelection();
        self->queryChanged();
      } else if (self->queryCursor < self->query.size()) {
        const std::size_t last = control ? self->nextWordPosition()
                                         : nextCodepointPosition(
                                               self->query, self->queryCursor);
        self->query.erase(self->queryCursor, last - self->queryCursor);
        self->queryChanged();
      }
    } else if (key == GLFW_KEY_LEFT) {
      const std::size_t position =
          control ? self->previousWordPosition()
                  : (self->hasSelection() && !shift
                         ? std::min(self->selectionAnchor, self->queryCursor)
                         : previousCodepointPosition(self->query,
                                                     self->queryCursor));
      self->moveCursor(position, shift);
    } else if (key == GLFW_KEY_RIGHT) {
      const std::size_t position =
          control ? self->nextWordPosition()
                  : (self->hasSelection() && !shift
                         ? std::max(self->selectionAnchor, self->queryCursor)
                         : nextCodepointPosition(self->query, self->queryCursor));
      self->moveCursor(position, shift);
    } else if (key == GLFW_KEY_HOME) {
      self->moveCursor(0, shift);
    } else if (key == GLFW_KEY_END) {
      self->moveCursor(self->query.size(), shift);
    } else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
      self->selectionAnchor = std::string::npos;
      if (self->view == ViewMode::installed) {
        self->startInstalledSearch();
      } else if (self->view == ViewMode::updates) {
        if (!self->searchTask.valid()) {
          self->applyUpdatesFilter(true, false);
        }
      } else {
        self->startSearch();
      }
    }
  }

  static void onScroll(GLFWwindow* window, double, double yOffset) {
    Impl* self = fromWindow(window);
    if (self == nullptr) {
      return;
    }
    if (self->contextMenu.open) {
      self->contextMenu.open = false;
      return;
    }
    if (self->updatesOpen || self->cacheConfirmOpen) {
      return;
    }
    if (self->packageInfoOpen || self->infoTransition > 0.005F) {
      self->infoScrollOffset = std::max(
          0.0F, self->infoScrollOffset - static_cast<float>(yOffset) * 3.0F);
      return;
    }

    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(window, &width, &height);
    const Layout layout = makeLayout(
        width, height, self->renderer, self->settings.compactList,
        self->view == ViewMode::updates,
        !self->settingsOpen && self->sourceSwitcherAvailable());
    if (self->settingsOpen && self->dropdownOpen) {
      const DropdownGeometry geometry = self->dropdownGeometry(layout);
      const int maxScroll = std::max(
          0, static_cast<int>(self->dropdownChoiceCount()) -
                 geometry.visibleRows);
      self->dropdownScrollRemainder -= yOffset;
      const int delta = static_cast<int>(self->dropdownScrollRemainder);
      self->dropdownScrollRemainder -= static_cast<double>(delta);
      self->dropdownScroll =
          std::clamp(self->dropdownScroll + delta, 0, maxScroll);
      if (self->dropdownScroll == 0 || self->dropdownScroll == maxScroll) {
        self->dropdownScrollRemainder = 0.0;
      }
      if (self->dropdownHighlightedIndex < self->dropdownScroll) {
        self->dropdownHighlightedIndex = self->dropdownScroll;
      } else if (self->dropdownHighlightedIndex >=
                 self->dropdownScroll + geometry.visibleRows) {
        self->dropdownHighlightedIndex =
            self->dropdownScroll + geometry.visibleRows - 1;
      }
      return;
    }
    if (self->settingsOpen || self->dropdownOpen || self->packages.empty()) {
      return;
    }
    const float maxOffset = static_cast<float>(std::max(
        0, static_cast<int>(self->packages.size()) - layout.visibleRows));
    self->scrollOffset = std::clamp(
        self->scrollOffset - static_cast<float>(yOffset), 0.0F, maxOffset);
    if (!self->settings.smoothScroll) {
      self->scrollPosition = self->scrollOffset;
    }
  }

  void startSearch() {
    if (searchTask.valid()) {
      return;
    }
    if (!hasManager()) {
      status = catalog.text("status.unsupported");
      return;
    }
    if (query.empty()) {
      beginPackageListExit();
      status = catalog.text("status.enterQuery");
      return;
    }

    const std::string searchTerm = query;
    if (settings.restoreLastSearch) {
      settings.lastSearch = query;
      persistSettings();
    }
    beginPackageListExit();
    pendingView = ViewMode::packages;
    const pm::Manager manager = activeManager();
    const std::string managerName = managerDisplayName(manager);
    status = catalog.format("status.searching", {{"manager", managerName}});
    searchProgress.store(0.0F, std::memory_order_relaxed);
    searchTask = std::async(std::launch::async, [searchTerm, manager, this] {
      return pm::searchPackages(manager, searchTerm, [this](float progress) {
        searchProgress.store(progress, std::memory_order_relaxed);
      });
    });
  }

  void startUpdateSearch() {
    if (searchTask.valid() || !hasManager()) return;
    beginPackageListExit();
    updatePackages.clear();
    pendingView = ViewMode::updates;
    const pm::Manager manager = activeManager();
    status = catalog.text("updates.searching");
    searchProgress.store(0.0F, std::memory_order_relaxed);
    searchTask = std::async(std::launch::async, [manager, this] {
      return pm::listUpdates(manager, [this](float progress) {
        searchProgress.store(progress, std::memory_order_relaxed);
      });
    });
  }

  void startInstalledSearch() {
    if (searchTask.valid() || !hasManager()) return;
    if (settings.restoreLastSearch) {
      settings.lastSearch = query;
      persistSettings();
    }
    beginPackageListExit();
    pendingView = ViewMode::installed;
    const pm::Manager manager = activeManager();
    status = catalog.text("installed.searching");
    searchProgress.store(0.0F, std::memory_order_relaxed);
    searchTask = std::async(std::launch::async, [manager, this] {
      return pm::listInstalled(manager, [this](float progress) {
        searchProgress.store(progress, std::memory_order_relaxed);
      });
    });
  }

  void showUpdates() {
    if (searchTask.valid() || !hasManager()) return;
    if (view == ViewMode::updates) {
      startUpdateSearch();
      return;
    }
    if (view == ViewMode::packages) {
      savedPackages = std::move(packages);
      savedPackagesQuery = query;
    }
    packageAppearanceStarts.clear();
    view = ViewMode::updates;
    scrollOffset = scrollPosition = 0.0F;
    searchFocused = true;
    syncQueryGlyphs();
    startUpdateSearch();
  }

  void showInstalled() {
    if (searchTask.valid() || !hasManager()) return;
    if (view == ViewMode::installed) {
      startInstalledSearch();
      return;
    }
    if (view == ViewMode::packages) {
      savedPackages = std::move(packages);
      savedPackagesQuery = query;
    }
    packageAppearanceStarts.clear();
    view = ViewMode::installed;
    scrollOffset = scrollPosition = 0.0F;
    searchFocused = true;
    syncQueryGlyphs();
    startInstalledSearch();
  }

  void showPackages() {
    if (view == ViewMode::packages) return;
    contextMenu.open = false;
    const bool sameQuery = query == savedPackagesQuery;
    if (sameQuery) {
      packages = std::move(savedPackages);
    } else {
      savedPackages.clear();
      packages.clear();
    }
    packageAppearanceStarts.clear();
    view = ViewMode::packages;
    packageListExiting = false;
    scrollOffset = scrollPosition = 0.0F;
    searchFocused = true;
    syncQueryGlyphs();
    if (!sameQuery) {
      status = query.empty() ? catalog.text("status.enterQuery")
                             : catalog.text("status.pressSearch");
    } else {
      status = packages.empty() ? catalog.text("status.enterQuery")
                                : catalog.format("status.foundResults",
                                    {{"count", std::to_string(packages.size())}});
    }
  }

  void beginPackageListExit() {
    contextMenu.open = false;
    if (settings.animations && !packages.empty()) {
      packageListExiting = true;
      packageListTransition = 1.0F;
      return;
    }
    packages.clear();
    packageAppearanceStarts.clear();
    packageListExiting = false;
    packageListTransition = 1.0F;
    scrollOffset = 0.0F;
    scrollPosition = 0.0F;
  }

  std::vector<ContextMenuItem> contextMenuItems() const {
    std::vector<ContextMenuItem> items;
    items.push_back(
        {catalog.text("package.info"), "help.svg", ContextAction::details});
    if (view == ViewMode::updates) {
      items.push_back({catalog.text("updates.packageAction"), "update.svg",
                       ContextAction::update});
    } else if (contextMenu.packageIndex < packages.size() &&
               packages[contextMenu.packageIndex].installed) {
      items.push_back({catalog.text("package.remove"), "remove.svg",
                       ContextAction::remove});
    } else {
      items.push_back({catalog.text("package.install"), "install.svg",
                       ContextAction::install});
    }
    items.push_back(
        {catalog.text("package.copyName"), "", ContextAction::copyName});
    return items;
  }

  ContextMenuGeometry contextMenuGeometry(int width, int height) const {
    ContextMenuGeometry geometry;
    if (!contextMenu.open) {
      return geometry;
    }
    const std::vector<ContextMenuItem> items = contextMenuItems();
    if (items.empty()) {
      return geometry;
    }
    const float textSize = static_cast<float>(renderer.fontSize());
    float labelWidth = 0.0F;
    for (const ContextMenuItem& item : items) {
      labelWidth = std::max(labelWidth, renderer.measureText(item.label));
    }
    const float rowHeight = std::clamp(textSize * 1.9F, 30.0F, 40.0F);
    const float panelWidth = std::min(
        std::max(190.0F, labelWidth + 78.0F),
        std::max(140.0F, static_cast<float>(width) - 16.0F));
    const float panelHeight =
        static_cast<float>(items.size()) * rowHeight + 8.0F;
    float x = contextMenu.x + 4.0F;
    float y = contextMenu.y + 4.0F;
    if (x + panelWidth > static_cast<float>(width) - 8.0F) {
      x = std::max(8.0F, contextMenu.x - panelWidth - 4.0F);
    }
    if (y + panelHeight > static_cast<float>(height) - 8.0F) {
      y = std::max(8.0F, contextMenu.y - panelHeight - 4.0F);
    }
    geometry.panel = {x, y, panelWidth, panelHeight};
    geometry.rowHeight = rowHeight;
    geometry.rowCount = static_cast<int>(items.size());
    return geometry;
  }

  void openContextMenu(int framebufferWidth, int framebufferHeight) {
    if (framebufferWidth <= 0 || framebufferHeight <= 0 ||
        settingsOpen || updatesOpen || cacheConfirmOpen || packageInfoOpen ||
        infoTransition > 0.005F) {
      return;
    }
    const Layout layout = makeLayout(
        framebufferWidth, framebufferHeight, renderer, settings.compactList,
        view == ViewMode::updates,
        !settingsOpen && sourceSwitcherAvailable());
    if (contains(layout.packagesButton, cursorX, cursorY) &&
        sourceSwitcherAvailable()) {
      // Right-click on the Packages tab toggles a close affordance and opens
      // the source chooser (dropdown-style, with smooth glider).
      showPackagesClose = !showPackagesClose;
      sourceMenuOpen = showPackagesClose;
      sourceSubmenuOpen = false;
      if (showPackagesClose) {
        openDropdown(DropdownKind::source);
      } else {
        dropdownOpen = false;
      }
      contextMenu.open = false;
      return;
    }
    if (packages.empty()) {
      return;
    }
    const float listBottom =
        layout.resultsPanel.y + layout.resultsPanel.height;
    const float cursorYFloat = static_cast<float>(cursorY);
    if (cursorYFloat < layout.firstRowY || cursorYFloat >= listBottom) {
      return;
    }
    const std::size_t first = std::min(
        static_cast<std::size_t>(std::floor(scrollPosition)), packages.size());
    const float fraction = scrollPosition - std::floor(scrollPosition);
    const int rows = layout.drawableRows + (fraction > 0.0F ? 1 : 0);
    const float rowWidth =
        std::max(0.0F, static_cast<float>(framebufferWidth) -
                           layout.horizontalMargin * 2.0F - 16.0F);
    for (int row = 0; row < rows; ++row) {
      const std::size_t index = first + static_cast<std::size_t>(row);
      if (index >= packages.size()) {
        break;
      }
      const float rowY = layout.firstRowY +
                         (static_cast<float>(row) - fraction) * layout.rowHeight;
      const Bounds rowBounds{layout.horizontalMargin + 8.0F, rowY, rowWidth,
                             layout.rowHeight - 5.0F};
      if (contains(rowBounds, cursorX, cursorY)) {
        contextMenu.open = true;
        contextMenu.packageIndex = index;
        contextMenu.x = static_cast<float>(cursorX);
        contextMenu.y = static_cast<float>(cursorY);
        searchFocused = false;
        return;
      }
    }
  }

  void openPackageDetails(std::size_t packageIndex) {
    if (packageIndex >= packages.size()) {
      return;
    }
    const pm::Package package = packages[packageIndex];
    const pm::Manager manager =
        package.manager != pm::Manager::none ? package.manager : activeManager();
    infoPackage = package;
    infoPackage.manager = manager;
    infoScrollOffset = 0.0F;
    packageInfoOpen = true;
    searchFocused = false;
    const std::uint64_t requestId = ++detailsRequestId;
    if (manager == pm::Manager::none) {
      return;
    }
    detailsTasks.push_back(
        {requestId,
         std::async(std::launch::async, [manager, package]() -> pm::Package {
           try {
             pm::Package details = pm::getPackageDetails(manager, package);
             details.manager = manager;
             return details;
           } catch (...) {
             pm::Package fallback = package;
             fallback.manager = manager;
             return fallback;
           }
         })});
  }

  void updatePackageDetails() {
    for (auto iterator = detailsTasks.begin();
         iterator != detailsTasks.end();) {
      if (iterator->future.valid() &&
          iterator->future.wait_for(std::chrono::seconds(0)) ==
              std::future_status::ready) {
        try {
          pm::Package details = iterator->future.get();
          if (packageInfoOpen && iterator->requestId == detailsRequestId) {
            infoPackage = std::move(details);
          }
        } catch (...) {
        }
        iterator = detailsTasks.erase(iterator);
      } else {
        ++iterator;
      }
    }
  }

  void runContextAction(ContextAction action) {
    if (contextMenu.packageIndex >= packages.size()) {
      return;
    }
    const pm::Package package = packages[contextMenu.packageIndex];
    switch (action) {
      case ContextAction::details:
        openPackageDetails(contextMenu.packageIndex);
        break;
      case ContextAction::install:
      case ContextAction::remove:
      case ContextAction::update:
        startAction(package);
        break;
      case ContextAction::copyName:
        glfwSetClipboardString(window, package.name.c_str());
        status =
            catalog.format("status.copiedName", {{"package", package.name}});
        break;
      case ContextAction::none:
        break;
    }
  }

  void startAction(const pm::Package& package) {
    const pm::Manager manager =
        package.manager != pm::Manager::none ? package.manager
                                             : activeManager();
    if (busy() || manager == pm::Manager::none) {
      return;
    }

    const std::string packageId =
        package.identifier.empty() ? package.name : package.identifier;
    const std::string packageLabel = package.name.empty() ? packageId : package.name;
    const std::string repository = package.repository;
    if (view == ViewMode::updates) {
      updateTask = true;
      cacheClearTask = false;
      systemUpdateRows = false;
      activeActionPackage = packageId;
      status = catalog.format("status.updatingPackage", {{"package", packageLabel}});
      actionProgress.store(0.0F, std::memory_order_relaxed);
      actionTask = std::async(std::launch::async, [manager, packageId, this] {
        pm::updatePackage(manager, packageId, [this](float progress) {
          actionProgress.store(progress, std::memory_order_relaxed);
        });
      });
      return;
    }
    const bool installed = package.installed;
    cacheClearTask = false;
    activeActionPackage = packageId;
    status = catalog.format(installed ? "status.removing" : "status.installing",
                            {{"package", packageLabel}});
    actionProgress.store(0.0F, std::memory_order_relaxed);
    actionTask = std::async(
        std::launch::async,
        [packageId, repository, installed, manager, this] {
          const auto report = [this](float progress) {
            actionProgress.store(progress, std::memory_order_relaxed);
          };
          if (installed) {
            pm::removePackage(manager, packageId, report);
          } else {
            pm::installPackage(manager, packageId, repository, report);
          }
        });
  }

  void startCacheClear() {
    if (busy() || !hasManager()) {
      return;
    }
    cacheClearTask = true;
    activeActionPackage.clear();
    const pm::Manager manager = activeManager();
    const std::string managerName = managerDisplayName(manager);
    status = catalog.format("status.clearingCache", {{"manager", managerName}});
    actionProgress.store(0.0F, std::memory_order_relaxed);
    actionTask = std::async(std::launch::async, [manager, this] {
      pm::clearPackageCache(manager, [this](float progress) {
        actionProgress.store(progress, std::memory_order_relaxed);
      });
    });
  }

  void startSystemUpdate() {
    if (busy() || !hasManager()) {
      return;
    }
    updateTask = true;
    cacheClearTask = false;
    systemUpdateRows = view == ViewMode::updates;
    activeActionPackage.clear();
    const pm::Manager manager = activeManager();
    const std::string managerName = managerDisplayName(manager);
    status = catalog.format("status.updating", {{"manager", managerName}});
    const std::size_t expectedPackages = packages.size();
    actionProgress.store(0.0F, std::memory_order_relaxed);
    actionTask = std::async(std::launch::async,
                            [manager, expectedPackages, this] {
      pm::updateAllPackages(
          manager,
          [this](float progress) {
            actionProgress.store(progress, std::memory_order_relaxed);
          },
          expectedPackages);
    });
  }

  void updateSearch() {
    if (!searchTask.valid() ||
        searchTask.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      return;
    }
    try {
      std::vector<pm::Package> results = searchTask.get();
      const ViewMode completedView = pendingView;
      pendingView = ViewMode::packages;
      if (completedView != view) return;
      searchProgress.store(1.0F, std::memory_order_relaxed);
      if (completedView == ViewMode::installed) {
        installedPackages = std::move(results);
        applyInstalledFilter(true, true);
        return;
      }
      if (completedView == ViewMode::updates) {
        updatePackages = std::move(results);
        applyUpdatesFilter(true, true);
        return;
      }
      packages = std::move(results);
      packageAppearanceStarts.clear();
      packageListExiting = false;
      packageListTransition = 1.0F;
      scrollOffset = 0;
      scrollPosition = 0.0F;
      switch (view) {
        case ViewMode::updates:
        case ViewMode::installed:
          break;
        case ViewMode::packages:
          status = packages.empty()
                       ? catalog.text("status.noResults")
                       : catalog.format("status.foundResults",
                            {{"count", std::to_string(packages.size())}});
          break;
      }
    } catch (const std::exception& error) {
      const ViewMode completedView = pendingView;
      pendingView = ViewMode::packages;
      if (completedView == view) {
        status = catalog.format("status.searchFailed", {{"error", error.what()}});
      }
    }
  }

  void updateAction() {
    if (!actionTask.valid() ||
        actionTask.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      return;
    }
    const bool wasCacheClear = cacheClearTask;
    const bool wasSystemUpdate = updateTask;
    cacheClearTask = false;
    updateTask = false;
    systemUpdateRows = false;
    activeActionPackage.clear();
    try {
      actionTask.get();
      if (wasCacheClear) {
        const std::string managerName =
            managerDisplayName(activeManager());
        status = catalog.format("status.cacheCleared", {{"manager", managerName}});
        return;
      }
      if (wasSystemUpdate) {
        status = catalog.text("status.updated");
        if (view == ViewMode::updates) {
          startUpdateSearch();
        } else if (view == ViewMode::installed) {
          startInstalledSearch();
        }
        return;
      }
      status = catalog.text("status.transactionFinished");
      if (view == ViewMode::updates) {
        startUpdateSearch();
      } else if (view == ViewMode::installed) {
        startInstalledSearch();
      } else {
        startSearch();
      }
    } catch (const std::exception& error) {
      status = catalog.format("status.transactionFailed", {{"error", error.what()}});
    }
  }

  static float sliderThumbSize(float height) {
    return std::min(height * 0.5F, 18.0F);
  }

  float sliderFraction(const Bounds& bounds) const {
    const float thumb = sliderThumbSize(bounds.height);
    const float travel = std::max(1.0F, bounds.width - thumb);
    const float start = bounds.x + thumb * 0.5F;
    return std::clamp(
        (static_cast<float>(cursorX) - start) / travel, 0.0F, 1.0F);
  }

  void applyActiveSlider() {
    if (activeSlider == SliderKind::none) {
      return;
    }
    // Use the bounds captured when the drag began: changing the font size
    // resizes the value column, and re-deriving the track mid-drag would make
    // the thumb chase its own layout.
    const float fraction = sliderFraction(activeSliderBounds);
    switch (activeSlider) {
      case SliderKind::fontSize: {
        const int size = std::clamp(
            kMinimumFontSize +
                static_cast<int>(std::lround(
                    fraction * static_cast<float>(kMaximumFontSize - kMinimumFontSize))),
            kMinimumFontSize, kMaximumFontSize);
        if (size != renderer.fontSize()) {
          try {
            renderer.setFontSize(size);
            settings.fontSize = size;
            previousFontSize = size;
            fontSizeTransition = 1.0F;
          } catch (const std::exception& error) {
            settingsStatus = catalog.format("settings.error.fontSize",
                                            {{"error", error.what()}});
          }
        }
        break;
      }
      case SliderKind::iconSize:
        settings.iconScale = std::clamp(
            std::round((0.6F + fraction * 1.2F) * 10.0F) / 10.0F, 0.6F, 1.8F);
        break;
      case SliderKind::cornerRadius:
        settings.cornerRadius = std::clamp(
            std::round(fraction * 32.0F), 0.0F, 32.0F);
        break;
      case SliderKind::borderSize:
        settings.borderSize = std::clamp(
            std::round(fraction * 60.0F) / 10.0F, 0.0F, 6.0F);
        break;
      case SliderKind::none: break;
    }
  }

  void selectFontFace(const render::FontFace& font) {
    if (font.path.empty()) {
      try {
        renderer.useSystemFont();
        settings.fontPath.clear();
        persistSettings();
      } catch (const std::exception& error) {
        settingsStatus = catalog.format("settings.error.font",
                                        {{"error", error.what()}});
      }
      return;
    }
    if (font.path == renderer.fontFacePath()) {
      return;
    }
    try {
      renderer.setFontFace(font.path);
      settings.fontPath = font.path;
      persistSettings();
    } catch (const std::exception& error) {
      settingsStatus = catalog.format("settings.error.font",
                                      {{"error", error.what()}});
    }
  }

  std::size_t currentDropdownIndex() const {
    if (dropdownKind == DropdownKind::source) {
      return useFlatpak && flatpakAvailable ? 1 : 0;
    }
    if (dropdownKind == DropdownKind::language) {
      const auto current = std::find(dropdownLanguageChoices.begin(),
                                     dropdownLanguageChoices.end(),
                                     settings.language);
      return current == dropdownLanguageChoices.end()
                 ? 0
                 : static_cast<std::size_t>(
                       std::distance(dropdownLanguageChoices.begin(), current));
    }
    if (dropdownKind == DropdownKind::theme) {
      const std::string currentTheme = settings.customTheme.empty()
                                           ? std::string(themeModeName(settings.themeMode))
                                           : settings.customTheme;
      const auto current = std::find(dropdownThemeChoices.begin(),
                                     dropdownThemeChoices.end(), currentTheme);
      return current == dropdownThemeChoices.end()
                 ? 0
                 : static_cast<std::size_t>(
                       std::distance(dropdownThemeChoices.begin(), current));
    }
    const auto current = std::find_if(
        dropdownChoices.begin(), dropdownChoices.end(),
        [this](const render::FontFace& font) {
          if (dropdownKind == DropdownKind::fontFamily) {
            if (settings.fontPath.empty()) {
              return font.path.empty();
            }
            return !font.path.empty() && font.family == renderer.fontFamily();
          }
          return font.path == renderer.fontFacePath();
        });
    return current == dropdownChoices.end()
               ? 0
               : static_cast<std::size_t>(
                     std::distance(dropdownChoices.begin(), current));
  }

  std::size_t dropdownChoiceCount() const {
    if (dropdownKind == DropdownKind::source) return flatpakAvailable ? 2 : 1;
    if (dropdownKind == DropdownKind::theme) return dropdownThemeChoices.size();
    if (dropdownKind == DropdownKind::language) return dropdownLanguageChoices.size();
    return dropdownChoices.size();
  }

  bool dropdownChoiceIsCurrent(std::size_t index) const {
    if (dropdownKind == DropdownKind::source) {
      return useFlatpak ? index == 1U : index == 0U;
    }
    if (dropdownKind == DropdownKind::theme) {
      return dropdownThemeChoices[index] ==
             (settings.customTheme.empty()
                  ? std::string(themeModeName(settings.themeMode))
                  : settings.customTheme);
    }
    if (dropdownKind == DropdownKind::language) {
      return dropdownLanguageChoices[index] == settings.language;
    }
    if (dropdownKind == DropdownKind::fontFamily) {
      if (settings.fontPath.empty()) {
        return dropdownChoices[index].path.empty();
      }
      return !dropdownChoices[index].path.empty() &&
             dropdownChoices[index].family == renderer.fontFamily();
    }
    return dropdownChoices[index].path == renderer.fontFacePath();
  }

  std::string dropdownChoiceLabel(std::size_t index) const {
    if (dropdownKind == DropdownKind::source) {
      if (index == 0) {
        if (aurSubmenuAvailable()) {
          return catalog.text("search.source.system");
        }
        return packageManager == pm::Manager::none
                   ? catalog.text("search.source.system")
                   : managerDisplayName(packageManager);
      }
      return catalog.text("search.source.flatpak");
    }
    if (dropdownKind == DropdownKind::theme) {
      const std::string& theme = dropdownThemeChoices[index];
      if (theme == "system") return catalog.text("theme.system");
      if (theme == "light") return catalog.text("theme.light");
      if (theme == "dark") return catalog.text("theme.dark");
      const auto custom = std::find_if(customThemes.begin(), customThemes.end(),
          [&theme](const CustomTheme& candidate) { return candidate.path == theme; });
      if (custom != customThemes.end()) return custom->name;
      return theme;
    }
    if (dropdownKind == DropdownKind::language) {
      const std::string& language = dropdownLanguageChoices[index];
      return catalog.text("language." + language);
    }
    return dropdownKind == DropdownKind::fontFamily
               ? dropdownChoices[index].family
               : dropdownChoices[index].style;
  }

  void openDropdown(DropdownKind kind) {
    if (dropdownOpen && dropdownKind == kind) {
      dropdownOpen = false;
      if (kind == DropdownKind::source) {
        sourceSubmenuOpen = false;
      }
      return;
    }

    dropdownChoices.clear();
    dropdownThemeChoices.clear();
    dropdownLanguageChoices.clear();
    sourceSubmenuOpen = false;
    if (kind == DropdownKind::fontFamily) {
      dropdownChoices.push_back({"", catalog.text("font.systemDefault"), ""});
      for (const std::string& family : fontFamilies) {
        const auto regular = std::find_if(
            fontFaces.begin(), fontFaces.end(),
            [&family](const render::FontFace& font) {
              return font.family == family &&
                     (font.style == "Regular" || font.style == "Book" ||
                      font.style == "Normal");
            });
        const auto first = std::find_if(
            fontFaces.begin(), fontFaces.end(),
            [&family](const render::FontFace& font) {
              return font.family == family;
            });
        if (regular != fontFaces.end()) {
          dropdownChoices.push_back(*regular);
        } else if (first != fontFaces.end()) {
          dropdownChoices.push_back(*first);
        }
      }
    } else if (kind == DropdownKind::fontStyle) {
      for (const render::FontFace& font : fontFaces) {
        const bool duplicateStyle =
            std::any_of(dropdownChoices.begin(), dropdownChoices.end(),
                        [&font](const render::FontFace& choice) {
                          return choice.style == font.style;
                        });
        if (font.family == renderer.fontFamily() && !duplicateStyle) {
          dropdownChoices.push_back(font);
        }
      }
    } else if (kind == DropdownKind::theme) {
      dropdownThemeChoices = {"system", "light", "dark"};
      for (const CustomTheme& theme : customThemes) {
        dropdownThemeChoices.push_back(theme.path);
      }
    } else if (kind == DropdownKind::language) {
      dropdownLanguageChoices = {"system", "en", "ru", "ro", "uk"};
    } else if (kind == DropdownKind::source) {
      dropdownLanguageChoices = {"system", "flatpak"};
    }
    dropdownKind = kind;
    if (dropdownChoiceCount() == 0) {
      dropdownKind = DropdownKind::none;
      dropdownOpen = false;
      settingsStatus = catalog.text("settings.noFonts");
      return;
    }

    dropdownOpen = true;
    dropdownScroll = 0;
    dropdownScrollRemainder = 0.0;
    dropdownHighlightedIndex = static_cast<int>(currentDropdownIndex());
  }

  DropdownGeometry dropdownGeometry(const Layout& layout) const {
    const std::size_t choiceCount = dropdownChoiceCount();
    if (dropdownKind == DropdownKind::none || choiceCount == 0) {
      return {};
    }
    if (dropdownKind == DropdownKind::source) {
      const float rowHeight = std::clamp(
          static_cast<float>(renderer.fontSize()) * 1.8F, 30.0F, 42.0F);
      const float panelHeight = static_cast<float>(choiceCount) * rowHeight + 8.0F;
      const float panelWidth =
          std::clamp(layout.packagesButton.width * 3.2F, 180.0F, 260.0F);
      float panelX = layout.packagesButton.x +
                     (layout.packagesButton.width - panelWidth) * 0.5F;
      panelX = std::clamp(
          panelX, 8.0F,
          std::max(8.0F, layout.resultsPanel.x + layout.resultsPanel.width -
                             panelWidth - 8.0F));
      const float panelY = layout.packagesButton.y + layout.packagesButton.height +
                           8.0F + (dropdownTransition - 1.0F) * 7.0F;
      return {{panelX, panelY, panelWidth, panelHeight},
              rowHeight, static_cast<int>(choiceCount)};
    }
    const Bounds& trigger =
        dropdownKind == DropdownKind::fontFamily
            ? layout.fontFamilyButton
            : dropdownKind == DropdownKind::fontStyle ? layout.fontStyleButton
            : dropdownKind == DropdownKind::language ? layout.languageButton
                                                     : layout.themeButton;
    const float rowHeight = std::clamp(
        static_cast<float>(renderer.fontSize()) * 1.65F * layout.settingsScale,
        24.0F, 38.0F);
    const float panelY =
        trigger.y + trigger.height + 6.0F * layout.settingsScale;
    const float panelBottom =
        layout.settingsPanel.y + layout.settingsPanel.height -
        8.0F * layout.settingsScale;
    const float availableHeight = std::max(0.0F, panelBottom - panelY - 8.0F);
    const int visibleRows = std::clamp(
        static_cast<int>(availableHeight / rowHeight), 1,
        std::min(6, static_cast<int>(choiceCount)));
    const float panelHeight = static_cast<float>(visibleRows) * rowHeight + 8.0F;
    const float animationOffset = (dropdownTransition - 1.0F) * 7.0F;
    return {{trigger.x, panelY + animationOffset, trigger.width, panelHeight},
            rowHeight, visibleRows};
  }

  DropdownGeometry sourceSubmenuGeometry(const Layout& layout) const {
    if (!aurSubmenuAvailable()) {
      return {};
    }
    const DropdownGeometry parent = dropdownGeometry(layout);
    if (parent.rowHeight <= 0.0F) {
      return {};
    }
    const float rowHeight = parent.rowHeight;
    const float panelHeight = rowHeight * 2.0F + 8.0F;
    const float panelWidth =
        std::clamp(parent.panel.width * 0.72F, 140.0F, 190.0F);
    const float rightEdge =
        layout.resultsPanel.x + layout.resultsPanel.width - 8.0F;
    const float gap = 4.0F;
    float panelX = parent.panel.x + parent.panel.width + gap;
    if (panelX + panelWidth > rightEdge) {
      panelX = parent.panel.x - panelWidth - gap;
    }
    panelX = std::clamp(panelX, 8.0F,
                        std::max(8.0F, rightEdge - panelWidth));
    return {{panelX, parent.panel.y, panelWidth, panelHeight}, rowHeight, 2};
  }

  void selectDropdownChoice(int index) {
    if (index >= 0 && static_cast<std::size_t>(index) < dropdownChoiceCount()) {
      const std::size_t choiceIndex = static_cast<std::size_t>(index);
      if (dropdownKind == DropdownKind::source) {
        if (busy()) {
          return;
        }
        if (choiceIndex == 1) {
          setPackageSource(true, true);
          sourceSubmenuOpen = false;
        } else if (aurSubmenuAvailable()) {
          const bool wasFlatpak = useFlatpak;
          if (wasFlatpak) {
            setPackageSource(false, true);
          }
          sourceSubmenuOpen = wasFlatpak ? true : !sourceSubmenuOpen;
        } else {
          setPackageSource(false, true);
          sourceSubmenuOpen = false;
        }
        // keep menu open so the glider slide is visible; user can close via X/right-click/outside.
        showPackagesClose = true;
        sourceMenuOpen = true;
        dropdownOpen = true;
        return;
      } else if (dropdownKind == DropdownKind::theme) {
        const std::string choice = dropdownThemeChoices[choiceIndex];
        if (choice == "system" || choice == "light" || choice == "dark") {
          settings.customTheme.clear();
          settings.themeMode = choice == "light" ? ThemeMode::light
                               : choice == "dark" ? ThemeMode::dark
                                                   : ThemeMode::system;
        } else {
          settings.customTheme = choice;
        }
        if (settings.customTheme.empty() && settings.themeMode == ThemeMode::system) {
          systemLightTheme = systemPreferredLightTheme().value_or(false);
          nextSystemThemeCheck =
              std::chrono::steady_clock::now() + std::chrono::seconds(3);
        }
        persistSettings();
      } else if (dropdownKind == DropdownKind::language) {
        settings.language = dropdownLanguageChoices[choiceIndex];
        catalog = i18n::Catalog::fromLanguage(
            settings.language == "system" ? std::string_view{} : settings.language);
        status = catalog.text("status.initial");
        settingsStatus.clear();
        persistSettings();
      } else {
        selectFontFace(dropdownChoices[choiceIndex]);
      }
    }
    dropdownOpen = false;
  }

  void selectSourceSubmenuChoice(int index) {
    if (index < 0 || index > 1 || busy()) {
      return;
    }
    setSystemSource(index == 1, true);
    showPackagesClose = true;
    sourceMenuOpen = true;
    dropdownOpen = true;
    sourceSubmenuOpen = true;
  }

  void moveDropdownHighlight(int delta) {
    const std::size_t choiceCount = dropdownChoiceCount();
    if (!dropdownOpen || choiceCount == 0) {
      return;
    }
    const int last = static_cast<int>(choiceCount) - 1;
    dropdownHighlightedIndex =
        std::clamp(dropdownHighlightedIndex + delta, 0, last);
    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(window, &width, &height);
    const Layout layout =
        makeLayout(width, height, renderer, settings.compactList);
    const int visibleRows = dropdownGeometry(layout).visibleRows;
    if (dropdownHighlightedIndex < dropdownScroll) {
      dropdownScroll = dropdownHighlightedIndex;
    } else if (dropdownHighlightedIndex >= dropdownScroll + visibleRows) {
      dropdownScroll = dropdownHighlightedIndex - visibleRows + 1;
    }
  }

  void resetSettings() {
    const int oldFontSize = renderer.fontSize();
    try {
      renderer.useSystemFont();
      renderer.setFontSize(kDefaultFontSize);
      settings = UserSettings{};
      catalog = i18n::Catalog::fromSystemLocale();
      status = catalog.text("status.initial");
      previousFontSize = oldFontSize;
      fontSizeTransition = settings.animations ? 0.0F : 1.0F;
      systemLightTheme = systemPreferredLightTheme().value_or(false);
      nextSystemThemeCheck =
          std::chrono::steady_clock::now() + std::chrono::seconds(3);
      persistSettings();
    } catch (const std::exception& error) {
      settingsStatus = catalog.format("settings.error.reset",
                                      {{"error", error.what()}});
    }
  }

  void persistSettings() {
    try {
      saveSettings(settings);
      settingsStatus = catalog.text("settings.saved");
    } catch (const std::exception& error) {
      settingsStatus = catalog.format("settings.error.save",
                                      {{"error", error.what()}});
    }
  }

  void handleClick(int framebufferWidth, int framebufferHeight) {
    const bool mouseDown =
        glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    if (!mouseDown) {
      mouseWasDown = false;
      return;
    }
    if (mouseWasDown) {
      return;
    }
    mouseWasDown = true;

    int windowWidth = 0;
    int windowHeight = 0;
    glfwGetWindowSize(window, &windowWidth, &windowHeight);
    if (windowWidth <= 0 || windowHeight <= 0) {
      return;
    }

    double mouseX = 0.0;
    double mouseY = 0.0;
    glfwGetCursorPos(window, &mouseX, &mouseY);
    cursorX = mouseX * static_cast<double>(framebufferWidth) / windowWidth;
    cursorY = mouseY * static_cast<double>(framebufferHeight) / windowHeight;
    spawnClickSparks();
    const Layout layout = makeLayout(
        framebufferWidth, framebufferHeight, renderer, settings.compactList,
        view == ViewMode::updates,
        !settingsOpen && sourceSwitcherAvailable());

    if (contextMenu.open) {
      const ContextMenuGeometry geometry =
          contextMenuGeometry(framebufferWidth, framebufferHeight);
      if (contains(geometry.panel, cursorX, cursorY)) {
        const float rowPosition =
            (static_cast<float>(cursorY) - geometry.panel.y - 4.0F) /
            geometry.rowHeight;
        const int row = static_cast<int>(rowPosition);
        if (rowPosition >= 0.0F && row < geometry.rowCount) {
          const std::vector<ContextMenuItem> items = contextMenuItems();
          if (row < static_cast<int>(items.size())) {
            runContextAction(items[static_cast<std::size_t>(row)].action);
          }
        }
      }
      contextMenu.open = false;
      return;
    }

    if (dropdownOpen && dropdownKind == DropdownKind::source && !settingsOpen) {
      const DropdownGeometry geometry = dropdownGeometry(layout);
      if (contains(geometry.panel, cursorX, cursorY)) {
        const float rowPosition =
            (static_cast<float>(cursorY) - geometry.panel.y - 4.0F) /
            geometry.rowHeight;
        if (rowPosition >= 0.0F) {
          const int row = static_cast<int>(rowPosition);
          if (row < geometry.visibleRows) {
            selectDropdownChoice(dropdownScroll + row);
          }
        }
        return;
      }
      if (sourceSubmenuOpen) {
        const DropdownGeometry submenu = sourceSubmenuGeometry(layout);
        if (contains(submenu.panel, cursorX, cursorY)) {
          const float rowPosition =
              (static_cast<float>(cursorY) - submenu.panel.y - 4.0F) /
              submenu.rowHeight;
          if (rowPosition >= 0.0F) {
            const int row = static_cast<int>(rowPosition);
            if (row < submenu.visibleRows) {
              selectSourceSubmenuChoice(row);
            }
          }
          return;
        }
      }
      if (showPackagesClose && contains(layout.packagesCloseButton, cursorX, cursorY)) {
        triggerButtonPress(layout.packagesCloseButton);
        showPackagesClose = false;
        sourceMenuOpen = false;
        sourceSubmenuOpen = false;
        dropdownOpen = false;
        return;
      }
      if (contains(layout.packagesButton, cursorX, cursorY)) {
        // toggle handled by normal button logic; just close dropdown.
        dropdownOpen = false;
        sourceMenuOpen = false;
        sourceSubmenuOpen = false;
        showPackagesClose = false;
        // fall through to packages button below
      } else {
        dropdownOpen = false;
        sourceMenuOpen = false;
        sourceSubmenuOpen = false;
        showPackagesClose = false;
        return;
      }
    }

    if (updatesOpen) {
      if (contains(layout.cancelUpdateButton, cursorX, cursorY)) {
        triggerButtonPress(layout.cancelUpdateButton);
        updatesOpen = false;
      } else if (contains(layout.confirmUpdateButton, cursorX, cursorY)) {
        triggerButtonPress(layout.confirmUpdateButton);
        updatesOpen = false;
        searchFocused = false;
        startSystemUpdate();
      } else if (!contains(layout.updateDialogPanel, cursorX, cursorY)) {
        updatesOpen = false;
      }
      return;
    }

    if (cacheConfirmOpen) {
      if (contains(layout.cancelCacheButton, cursorX, cursorY)) {
        triggerButtonPress(layout.cancelCacheButton);
        cacheConfirmOpen = false;
      } else if (!contains(layout.cacheConfirmPanel, cursorX, cursorY)) {
        cacheConfirmOpen = false;
      } else if (contains(layout.confirmCacheButton, cursorX, cursorY)) {
        triggerButtonPress(layout.confirmCacheButton);
        cacheConfirmOpen = false;
        dropdownOpen = false;
        searchFocused = false;
        startCacheClear();
      }
      return;
    }

    if (packageInfoOpen || infoTransition > 0.005F) {
      if (contains(layout.infoDialogCloseButton, cursorX, cursorY)) {
        triggerButtonPress(layout.infoDialogCloseButton);
        packageInfoOpen = false;
      } else if (!contains(layout.infoDialogPanel, cursorX, cursorY)) {
        packageInfoOpen = false;
      }
      return;
    }

    if (settingsOpen) {
      if (contains(layout.appearanceTab, cursorX, cursorY)) {
        if (settingsCategory != SettingsCategory::appearance) categoryTransition = 0.0F;
        settingsCategory = SettingsCategory::appearance;
        dropdownOpen = false;
        settingsStatus.clear();
        return;
      }
      if (contains(layout.behaviorTab, cursorX, cursorY)) {
        if (settingsCategory != SettingsCategory::behavior) categoryTransition = 0.0F;
        settingsCategory = SettingsCategory::behavior;
        dropdownOpen = false;
        settingsStatus.clear();
        return;
      }
      if (contains(layout.themesTab, cursorX, cursorY)) {
        if (settingsCategory != SettingsCategory::themes) categoryTransition = 0.0F;
        settingsCategory = SettingsCategory::themes;
        dropdownOpen = false;
        settingsStatus.clear();
        return;
      }
      if (contains(layout.systemTab, cursorX, cursorY)) {
        if (settingsCategory != SettingsCategory::system) categoryTransition = 0.0F;
        settingsCategory = SettingsCategory::system;
        dropdownOpen = false;
        settingsStatus.clear();
        return;
      }
      if (dropdownOpen) {
        const DropdownGeometry geometry = dropdownGeometry(layout);
        if (contains(geometry.panel, cursorX, cursorY)) {
          const float rowPosition =
              (static_cast<float>(cursorY) - geometry.panel.y - 4.0F) /
              geometry.rowHeight;
          if (rowPosition >= 0.0F) {
            const int row = static_cast<int>(rowPosition);
            if (row < geometry.visibleRows) {
              selectDropdownChoice(dropdownScroll + row);
            }
          }
          return;
        }
        if (dropdownKind == DropdownKind::source) {
          dropdownOpen = false;
          sourceMenuOpen = false;
          sourceSubmenuOpen = false;
          showPackagesClose = false;
          return;
        }
        const Bounds& trigger =
            dropdownKind == DropdownKind::fontFamily
                ? layout.fontFamilyButton
                : dropdownKind == DropdownKind::fontStyle
                      ? layout.fontStyleButton
                : dropdownKind == DropdownKind::language ? layout.languageButton
                                                         : layout.themeButton;
        if (contains(trigger, cursorX, cursorY)) {
          dropdownOpen = false;
          return;
        }
        dropdownOpen = false;
        return;
      }
      if (settingsCategory == SettingsCategory::appearance) {
        if (contains(layout.fontSizeSlider, cursorX, cursorY)) {
          activeSlider = SliderKind::fontSize;
          activeSliderBounds = layout.fontSizeSlider;
          applyActiveSlider();
        } else if (contains(layout.iconSizeSlider, cursorX, cursorY)) {
          activeSlider = SliderKind::iconSize;
          activeSliderBounds = layout.iconSizeSlider;
          applyActiveSlider();
        } else if (contains(layout.cornerRadiusSlider, cursorX, cursorY)) {
          activeSlider = SliderKind::cornerRadius;
          activeSliderBounds = layout.cornerRadiusSlider;
          applyActiveSlider();
        } else if (contains(layout.borderSizeSlider, cursorX, cursorY)) {
          activeSlider = SliderKind::borderSize;
          activeSliderBounds = layout.borderSizeSlider;
          applyActiveSlider();
        } else if (contains(layout.fontFamilyButton, cursorX, cursorY)) {
          triggerButtonPress(layout.fontFamilyButton);
          openDropdown(DropdownKind::fontFamily);
        } else if (contains(layout.fontStyleButton, cursorX, cursorY)) {
          triggerButtonPress(layout.fontStyleButton);
          openDropdown(DropdownKind::fontStyle);
        } else if (contains(layout.languageButton, cursorX, cursorY)) {
          triggerButtonPress(layout.languageButton);
          openDropdown(DropdownKind::language);
        }
      } else if (settingsCategory == SettingsCategory::themes) {
        if (contains(layout.themeButton, cursorX, cursorY)) {
          triggerButtonPress(layout.themeButton);
          openDropdown(DropdownKind::theme);
        }
      } else if (settingsCategory == SettingsCategory::behavior) {
        if (contains(layout.densityButton, cursorX, cursorY)) {
          triggerButtonPress(layout.densityButton);
          settings.compactList = !settings.compactList;
          persistSettings();
        } else if (contains(layout.smoothScrollButton, cursorX, cursorY)) {
          triggerButtonPress(layout.smoothScrollButton);
          settings.smoothScroll = !settings.smoothScroll;
          if (!settings.smoothScroll) {
            scrollPosition = scrollOffset;
          }
          persistSettings();
        } else if (contains(layout.sparkButton, cursorX, cursorY)) {
          triggerButtonPress(layout.sparkButton);
          settings.clickSparks = !settings.clickSparks;
          if (!settings.clickSparks) {
            sparkParticles.clear();
          }
          persistSettings();
        } else if (contains(layout.animationButton, cursorX, cursorY)) {
          triggerButtonPress(layout.animationButton);
          settings.animations = !settings.animations;
          persistSettings();
        } else if (contains(layout.descriptionsButton, cursorX, cursorY)) {
          triggerButtonPress(layout.descriptionsButton);
          settings.showPackageDescriptions = !settings.showPackageDescriptions;
          persistSettings();
        } else if (contains(layout.restoreSearchButton, cursorX, cursorY)) {
          triggerButtonPress(layout.restoreSearchButton);
          settings.restoreLastSearch = !settings.restoreLastSearch;
          if (!settings.restoreLastSearch) {
            settings.lastSearch.clear();
          } else {
            settings.lastSearch = query;
          }
          persistSettings();
        }
      } else {
        if (contains(layout.clearCacheButton, cursorX, cursorY)) {
          triggerButtonPress(layout.clearCacheButton);
          dropdownOpen = false;
          cacheConfirmOpen = true;
        } else if (contains(layout.resetSettingsButton, cursorX, cursorY)) {
          triggerButtonPress(layout.resetSettingsButton);
          resetSettings();
        }
      }
      if (contains(layout.closeSettingsButton, cursorX, cursorY)) {
        triggerButtonPress(layout.closeSettingsButton);
        persistSettings();
      } else if (contains(layout.settingsHeaderCloseButton, cursorX, cursorY)) {
        triggerButtonPress(layout.settingsHeaderCloseButton);
        settingsOpen = false;
        activeSlider = SliderKind::none;
        dropdownOpen = false;
      }
      return;
    }

    if (showPackagesClose && contains(layout.packagesCloseButton, cursorX, cursorY)) {
      triggerButtonPress(layout.packagesCloseButton);
      showPackagesClose = false;
      sourceMenuOpen = false;
      sourceSubmenuOpen = false;
      dropdownOpen = false;
      return;
    }
    if (contains(layout.packagesButton, cursorX, cursorY)) {
      triggerButtonPress(layout.packagesButton);
      if (showPackagesClose) {
        showPackagesClose = false;
        sourceMenuOpen = false;
        sourceSubmenuOpen = false;
        dropdownOpen = false;
      }
      showPackages();
      return;
    }

    if (hasManager() &&
        contains(layout.installedButton, cursorX, cursorY)) {
      triggerButtonPress(layout.installedButton);
      showInstalled();
      return;
    }

    if (hasManager() &&
        contains(layout.updatesButton, cursorX, cursorY)) {
      triggerButtonPress(layout.updatesButton);
      showUpdates();
      return;
    }

    if (contains(layout.settingsButton, cursorX, cursorY)) {
      triggerButtonPress(layout.settingsButton);
      contextMenu.open = false;
      settingsOpen = !settingsOpen;
      dropdownOpen = false;
      sourceSubmenuOpen = false;
      sourceMenuOpen = false;
      showPackagesClose = false;
      searchFocused = false;
      settingsStatus.clear();
      return;
    }




    if ((view == ViewMode::packages || view == ViewMode::installed ||
         view == ViewMode::updates) &&
        layout.showClearQueryButton && clearQueryButtonTransition > 0.5F &&
        contains(layout.clearQueryButton, cursorX, cursorY)) {
      triggerButtonPress(layout.clearQueryButton);
      searchFocused = true;
      clearQuery();
      return;
    }
    if ((view == ViewMode::packages || view == ViewMode::installed ||
         view == ViewMode::updates) &&
        contains(layout.searchField, cursorX, cursorY)) {
      searchFocused = true;
      queryCursor = queryPositionAtCursor(layout.queryTextWidth, layout.queryTextX);
      selectionAnchor = queryCursor;
      draggingSearchSelection = true;
      lastCaretActivity = std::chrono::steady_clock::now();
      return;
    }
    if (view == ViewMode::updates &&
        contains(layout.reloadButton, cursorX, cursorY)) {
      triggerButtonPress(layout.reloadButton);
      reloadSpinMinimum = 0.65F;
      searchFocused = false;
      startUpdateSearch();
      return;
    }
    if (contains(layout.searchButton, cursorX, cursorY)) {
      triggerButtonPress(layout.searchButton);
      searchFocused = false;
      if (view == ViewMode::updates) {
        updatesOpen = true;
      } else if (view == ViewMode::installed) {
        startInstalledSearch();
      } else {
        startSearch();
      }
      return;
    }
    if (layout.visibleRows > 0 &&
        packages.size() > static_cast<std::size_t>(layout.visibleRows) &&
        contains(scrollbarHoverBounds(layout), cursorX, cursorY)) {
      searchFocused = false;
      draggingPackageScrollbar = true;
      setScrollFromCursor(layout);
      return;
    }

    searchFocused = false;
    const float listBottom =
        layout.resultsPanel.y + layout.resultsPanel.height;
    const float cursorYFloat = static_cast<float>(cursorY);
    if (cursorYFloat < layout.firstRowY || cursorYFloat >= listBottom) {
      return;
    }
    const std::size_t first =
        std::min(static_cast<std::size_t>(std::floor(scrollPosition)), packages.size());
    const float fractionalScroll =
        scrollPosition - std::floor(scrollPosition);
    for (int row = 0; row < layout.drawableRows + (fractionalScroll > 0.0F ? 1 : 0);
         ++row) {
      const std::size_t packageIndex =
          first + static_cast<std::size_t>(row);
      if (packageIndex >= packages.size()) {
        break;
      }
      const Bounds helpButton{
          layout.helpButtonX,
          layout.firstRowY +
              (static_cast<float>(row) - fractionalScroll) * layout.rowHeight +
              (layout.rowHeight - layout.helpButtonWidth) / 2.0F,
          layout.helpButtonWidth, layout.helpButtonWidth};
      const Bounds actionButton{
          layout.actionButtonX,
          layout.firstRowY +
              (static_cast<float>(row) - fractionalScroll) * layout.rowHeight +
              (layout.rowHeight - layout.actionButtonHeight) / 2.0F,
          layout.actionButtonWidth, layout.actionButtonHeight};
      if (contains(helpButton, cursorX, cursorY)) {
        triggerButtonPress(helpButton,
                           "package-help:" + packages[packageIndex].name);
        openPackageDetails(packageIndex);
        return;
      }
      if (contains(actionButton, cursorX, cursorY)) {
        triggerButtonPress(actionButton,
                           "package-action:" + packages[packageIndex].name);
        startAction(packages[packageIndex]);
        return;
      }
    }
  }

  void spawnClickSparks() {
    if (!settings.clickSparks) {
      return;
    }
    constexpr float fullTurn = 6.28318530718F;
    std::uniform_int_distribution<int> particleCountDistribution(10, 16);
    std::uniform_real_distribution<float> angleDistribution(0.0F, fullTurn);
    std::uniform_real_distribution<float> speedDistribution(55.0F, 190.0F);
    std::uniform_real_distribution<float> liftDistribution(-24.0F, 24.0F);
    std::uniform_real_distribution<float> lifetimeDistribution(0.28F, 0.62F);
    std::uniform_real_distribution<float> sizeDistribution(1.5F, 4.0F);
    std::uniform_real_distribution<float> offsetDistribution(-2.0F, 2.0F);
    std::uniform_real_distribution<float> brightnessDistribution(0.72F, 1.0F);
    std::uniform_int_distribution<int> colorDistribution(0, 2);
    const Palette& palette = currentPalette();
    const int particleCount = particleCountDistribution(sparkRandom);
    for (int index = 0; index < particleCount; ++index) {
      const float angle = angleDistribution(sparkRandom);
      const float speed = speedDistribution(sparkRandom);
      const float brightness = brightnessDistribution(sparkRandom);
      std::array<float, 3> color = palette.primary;
      switch (colorDistribution(sparkRandom)) {
        case 0:
          color = palette.primary;
          break;
        case 1:
          color = palette.primaryContainer;
          break;
        default:
          color = palette.text;
          break;
      }
      for (float& channel : color) {
        channel = std::clamp(channel * brightness, 0.0F, 1.0F);
      }
      sparkParticles.push_back(
          {static_cast<float>(cursorX) + offsetDistribution(sparkRandom),
           static_cast<float>(cursorY) + offsetDistribution(sparkRandom),
           std::cos(angle) * speed,
           std::sin(angle) * speed + liftDistribution(sparkRandom), 0.0F,
           lifetimeDistribution(sparkRandom), sizeDistribution(sparkRandom),
           color});
    }
    constexpr std::size_t maximumParticles = 180;
    if (sparkParticles.size() > maximumParticles) {
      sparkParticles.erase(
          sparkParticles.begin(),
          sparkParticles.begin() +
              static_cast<std::ptrdiff_t>(sparkParticles.size() -
                                          maximumParticles));
    }
  }

  void update(int framebufferWidth, int framebufferHeight) {
    updateSearch();
    updateAction();
    updatePackageDetails();
    if (framebufferWidth > 0 && framebufferHeight > 0 && !packages.empty()) {
      const Layout layout = makeLayout(framebufferWidth, framebufferHeight,
                                       renderer, settings.compactList);
      const int maxOffset = std::max(
          0, static_cast<int>(packages.size()) - layout.visibleRows);
      scrollOffset =
          std::clamp(scrollOffset, 0.0F, static_cast<float>(maxOffset));
      scrollPosition = std::min(scrollPosition, static_cast<float>(maxOffset));
    }
    int windowWidth = 0;
    int windowHeight = 0;
    glfwGetWindowSize(window, &windowWidth, &windowHeight);
    if (windowWidth > 0 && windowHeight > 0) {
      double mouseX = 0.0;
      double mouseY = 0.0;
      glfwGetCursorPos(window, &mouseX, &mouseY);
      cursorX = mouseX * static_cast<double>(framebufferWidth) / windowWidth;
      cursorY = mouseY * static_cast<double>(framebufferHeight) / windowHeight;
    }
    const bool rightMouseDown =
        glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
    if (rightMouseDown && !rightMouseWasDown) {
      if (contextMenu.open) {
        contextMenu.open = false;
      } else if (!settingsOpen && !updatesOpen && !cacheConfirmOpen &&
                 !packageInfoOpen && infoTransition <= 0.005F &&
                 !dropdownOpen) {
        openContextMenu(framebufferWidth, framebufferHeight);
      }
    }
    rightMouseWasDown = rightMouseDown;
    if (draggingSearchSelection) {
      if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS &&
          !settingsOpen && !updatesOpen && !cacheConfirmOpen &&
          !packageInfoOpen && infoTransition <= 0.005F &&
          !contextMenu.open && !dropdownOpen) {
        const Layout layout = makeLayout(
            framebufferWidth, framebufferHeight, renderer,
            settings.compactList, view == ViewMode::updates,
            !settingsOpen && sourceSwitcherAvailable());
        queryCursor = queryPositionAtCursor(
            layout.queryTextWidth,
            layout.queryTextX);
      } else {
        draggingSearchSelection = false;
      }
    }
    if (draggingPackageScrollbar) {
      if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS &&
          !settingsOpen && !updatesOpen && !cacheConfirmOpen &&
          !packageInfoOpen && infoTransition <= 0.005F &&
          !contextMenu.open && !dropdownOpen) {
        const Layout layout = makeLayout(framebufferWidth, framebufferHeight,
                                         renderer, settings.compactList);
        setScrollFromCursor(layout);
      } else {
        draggingPackageScrollbar = false;
      }
    }
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(buttonPressTimes, [now](const auto& entry) {
      return std::chrono::duration<float>(now - entry.second.started).count() >
             0.4F;
    });
    frameDeltaSeconds = std::clamp(
        std::chrono::duration<float>(now - lastUpdateTime).count(), 0.0F, 0.05F);
    lastUpdateTime = now;
    {
      constexpr float fullTurn = 6.28318530718F;
      const bool updateSearchActive =
          view == ViewMode::updates && searchTask.valid() &&
          pendingView == ViewMode::updates;
      if (reloadSpinMinimum > 0.0F || updateSearchActive) {
        reloadSpinAngle += frameDeltaSeconds * 8.5F;
        if (reloadSpinAngle >= fullTurn) {
          reloadSpinAngle -= fullTurn;
        }
        reloadSpinMinimum = std::max(
            0.0F, reloadSpinMinimum - frameDeltaSeconds);
      } else if (reloadSpinAngle > 0.0F) {
        reloadSpinAngle =
            std::min(fullTurn, reloadSpinAngle + frameDeltaSeconds * 8.5F);
        if (fullTurn - reloadSpinAngle <= 0.01F) {
          reloadSpinAngle = 0.0F;
        }
      }
    }
    if (packageListExiting) {
      const float exitDuration = std::clamp(
          frameDeltaSeconds * 6.0F, 0.07F, 0.13F);
      packageListTransition = std::max(
          0.0F, packageListTransition - frameDeltaSeconds / exitDuration);
      if (packageListTransition <= 0.0F) {
        packages.clear();
        packageAppearanceStarts.clear();
        packageListExiting = false;
        packageListTransition = 1.0F;
        scrollOffset = 0.0F;
        scrollPosition = 0.0F;
      }
    }
    if (settings.themeMode == ThemeMode::system && now >= nextSystemThemeCheck) {
      if (const std::optional<bool> preference = systemPreferredLightTheme()) {
        systemLightTheme = *preference;
      }
      nextSystemThemeCheck = now + std::chrono::seconds(10);
    }
    if (settings.clickSparks) {
      for (SparkParticle& particle : sparkParticles) {
        particle.age += frameDeltaSeconds;
        particle.x += particle.velocityX * frameDeltaSeconds;
        particle.y += particle.velocityY * frameDeltaSeconds;
        particle.velocityY += 180.0F * frameDeltaSeconds;
      }
      std::erase_if(sparkParticles, [](const SparkParticle& particle) {
        return particle.age >= particle.lifetime;
      });
    } else {
      sparkParticles.clear();
    }
    const float infoBlend = 1.0F - std::exp(-frameDeltaSeconds * 24.0F);
    infoTransition += ((packageInfoOpen ? 1.0F : 0.0F) - infoTransition) *
                      (settings.animations ? infoBlend : 1.0F);
    infoTransition = std::clamp(infoTransition, 0.0F, 1.0F);
    const float menuBlend = 1.0F - std::exp(-frameDeltaSeconds * 22.0F);
    contextMenuTransition += ((contextMenu.open ? 1.0F : 0.0F) - contextMenuTransition) *
                             (settings.animations ? menuBlend : 1.0F);
    contextMenuTransition = std::clamp(contextMenuTransition, 0.0F, 1.0F);
    if (!contextMenu.open && contextMenuTransition <= 0.01F) {
      contextMenuTransition = 0.0F;
    }
    const float sourceBlend = 1.0F - std::exp(-frameDeltaSeconds * 18.0F);
    const float sourceTarget = useFlatpak ? 1.0F : 0.0F;
    sourceSelectionVisual += (sourceTarget - sourceSelectionVisual) *
                             (settings.animations ? sourceBlend : 1.0F);
    if (std::abs(sourceSelectionVisual - sourceTarget) < 0.003F) {
      sourceSelectionVisual = sourceTarget;
    }
    const float submenuTarget = sourceSubmenuOpen ? 1.0F : 0.0F;
    sourceSubmenuTransition += (submenuTarget - sourceSubmenuTransition) *
                               (settings.animations ? sourceBlend : 1.0F);
    if (std::abs(sourceSubmenuTransition - submenuTarget) < 0.003F) {
      sourceSubmenuTransition = submenuTarget;
    }
    const float submenuSelectionTarget = useAur ? 1.0F : 0.0F;
    sourceSubmenuSelectionVisual +=
        (submenuSelectionTarget - sourceSubmenuSelectionVisual) *
        (settings.animations ? sourceBlend : 1.0F);
    if (std::abs(sourceSubmenuSelectionVisual - submenuSelectionTarget) <
        0.003F) {
      sourceSubmenuSelectionVisual = submenuSelectionTarget;
    }
    const float clearBlend = 1.0F - std::exp(-frameDeltaSeconds * 22.0F);
    const bool clearButtonVisible =
        (view == ViewMode::packages || view == ViewMode::installed ||
         view == ViewMode::updates) &&
        !query.empty() && framebufferWidth > 0 &&
        framebufferHeight > 0 &&
        makeLayout(framebufferWidth, framebufferHeight, renderer,
                   settings.compactList, view == ViewMode::updates,
                   !settingsOpen && sourceSwitcherAvailable())
            .showClearQueryButton;
    clearQueryButtonTransition +=
        ((clearButtonVisible ? 1.0F : 0.0F) - clearQueryButtonTransition) *
        (settings.animations ? clearBlend : 1.0F);
    const float fontBlend = 1.0F - std::exp(-frameDeltaSeconds * 18.0F);
    fontSizeTransition +=
        (1.0F - fontSizeTransition) * (settings.animations ? fontBlend : 1.0F);
    fontSizeTransition = std::clamp(fontSizeTransition, 0.0F, 1.0F);
    if (framebufferWidth > 0 && framebufferHeight > 0) {
      updateCursor(makeLayout(framebufferWidth, framebufferHeight, renderer,
                              settings.compactList, view == ViewMode::updates,
                              !settingsOpen && sourceSwitcherAvailable()),
                   framebufferWidth, framebufferHeight);
    }
    if (settings.smoothScroll) {
      const float scrollBlend = 1.0F - std::exp(-frameDeltaSeconds * 30.0F);
      scrollPosition += (scrollOffset - scrollPosition) * scrollBlend;
      if (std::abs(scrollPosition - scrollOffset) < 0.005F) {
        scrollPosition = scrollOffset;
      }
    } else {
      scrollPosition = scrollOffset;
    }
    if (settings.animations) {
      const float settingsBlend = 1.0F - std::exp(-frameDeltaSeconds * 32.0F);
      const float dropdownBlend = 1.0F - std::exp(-frameDeltaSeconds * 14.0F);
      settingsTransition +=
          ((settingsOpen ? 1.0F : 0.0F) - settingsTransition) * settingsBlend;
      dropdownTransition +=
          ((dropdownOpen ? 1.0F : 0.0F) - dropdownTransition) * dropdownBlend;
      if (std::abs(settingsTransition - (settingsOpen ? 1.0F : 0.0F)) < 0.005F) {
        settingsTransition = settingsOpen ? 1.0F : 0.0F;
      }
      if (std::abs(dropdownTransition - (dropdownOpen ? 1.0F : 0.0F)) < 0.005F) {
        dropdownTransition = dropdownOpen ? 1.0F : 0.0F;
      }
    } else {
      settingsTransition = settingsOpen ? 1.0F : 0.0F;
      dropdownTransition = dropdownOpen ? 1.0F : 0.0F;
    }
    categoryTransition = std::min(
        1.0F, categoryTransition + frameDeltaSeconds *
                  (settings.animations ? 7.5F : 100.0F));
    if (!dropdownOpen && dropdownTransition < 0.005F) {
      dropdownKind = DropdownKind::none;
      dropdownChoices.clear();
      dropdownThemeChoices.clear();
      dropdownScroll = 0;
      sourceSubmenuOpen = false;
    }
    if (settings.animations) {
      for (AnimatedGlyph& glyph : queryGlyphs) {
        if (glyph.entering &&
            std::chrono::duration<float>(now - glyph.started).count() >= 0.16F) {
          glyph.entering = false;
        }
      }
      std::erase_if(disappearingGlyphs, [now](const DisappearingGlyph& glyph) {
        return std::chrono::duration<float>(now - glyph.started).count() >= 0.16F;
      });
    } else {
      for (AnimatedGlyph& glyph : queryGlyphs) {
        glyph.entering = false;
      }
      disappearingGlyphs.clear();
    }
    if (activeSlider != SliderKind::none) {
      if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS) {
        applyActiveSlider();
      } else {
        activeSlider = SliderKind::none;
        persistSettings();
      }
    }
    handleClick(framebufferWidth, framebufferHeight);
  }

  std::string fitText(std::string value, float maxWidth) const {
    if (maxWidth <= 0.0F) return {};
    if (renderer.measureText(value) <= maxWidth) return value;
    constexpr std::string_view ellipsis = "…";
    const float ellipsisWidth = renderer.measureText(ellipsis);
    if (ellipsisWidth > maxWidth) return {};
    std::vector<std::size_t> boundaries{0};
    for (std::size_t offset = 0; offset < value.size();) {
      offset = nextCodepointPosition(value, offset);
      boundaries.push_back(offset);
    }
    std::size_t low = 0;
    std::size_t high = boundaries.size() - 1;
    while (low < high) {
      const std::size_t middle = low + (high - low + 1) / 2;
      const std::string candidate = value.substr(0, boundaries[middle]) +
                                    std::string(ellipsis);
      if (renderer.measureText(candidate) <= maxWidth) low = middle;
      else high = middle - 1;
    }
    return value.substr(0, boundaries[low]) + std::string(ellipsis);
  }

  std::string buttonKey(const Bounds& bounds) const {
    return std::to_string(bounds.x) + ":" + std::to_string(bounds.y) + ":" +
           std::to_string(bounds.width) + ":" + std::to_string(bounds.height);
  }

  void triggerButtonPress(const Bounds& bounds,
                          std::string_view interactionId = {}) const {
    const std::string key =
        interactionId.empty() ? buttonKey(bounds) : std::string(interactionId);
    buttonPressTimes[key] = {cursorX, cursorY,
                             std::chrono::steady_clock::now()};
  }

  bool isHovered(const Bounds& bounds) const {
    return hoverInputEnabled && contains(bounds, cursorX, cursorY);
  }

  void drawButton(std::vector<render::RectItem>& rectangles,
                  std::vector<render::TextItem>& text,
                  std::vector<render::ImageItem>& images, const Bounds& bounds,
                  std::string label, std::array<float, 3> fill,
                  std::array<float, 3> border,
                  std::array<float, 3> textColor,
                  std::string icon = {},
                  std::string interactionId = {},
                  float opacity = 1.0F,
                  float iconRotation = 0.0F) const {
    const std::size_t rectangleStart = rectangles.size();
    const std::size_t textStart = text.size();
    const std::size_t imageStart = images.size();
    const std::string hoverKey =
        interactionId.empty() ? buttonKey(bounds) : std::move(interactionId);
    float& hoverAmount = hoverAmounts[hoverKey];
    const float target = isHovered(bounds) ? 1.0F : 0.0F;
    const float blend = settings.animations
                            ? 1.0F - std::exp(-frameDeltaSeconds * 18.0F)
                            : 1.0F;
    hoverAmount += (target - hoverAmount) * blend;
    float pressAmount = 0.0F;
    Bounds rippleBounds{};
    float rippleOpacity = 0.0F;
    const auto pressed = buttonPressTimes.find(hoverKey);
    if (pressed != buttonPressTimes.end()) {
      const float elapsed =
          std::chrono::duration<float>(std::chrono::steady_clock::now() -
                                       pressed->second.started)
              .count();
      pressAmount = std::clamp(1.0F - elapsed / 0.32F, 0.0F, 1.0F);
      if (pressAmount <= 0.0F) {
        buttonPressTimes.erase(pressed);
      } else {
        const float progress = std::clamp(elapsed / 0.32F, 0.0F, 1.0F);
        const float diameter =
            std::min(bounds.width, bounds.height) * progress;
        if (diameter > 1.0F) {
          const float rippleX = std::clamp(
              static_cast<float>(pressed->second.x) - diameter * 0.5F,
              bounds.x, bounds.x + bounds.width - diameter);
          const float rippleY = std::clamp(
              static_cast<float>(pressed->second.y) - diameter * 0.5F,
              bounds.y, bounds.y + bounds.height - diameter);
          rippleBounds = {rippleX, rippleY, diameter, diameter};
          rippleOpacity = (1.0F - progress) * 0.18F;
        }
      }
    }
    // Keep hit testing on stable bounds while animating the drawn button.
    const float visualScale = 1.0F + hoverAmount * 0.025F - pressAmount * 0.035F;
    const float centerX = bounds.x + bounds.width * 0.5F;
    const float centerY = bounds.y + bounds.height * 0.5F;
    const Bounds visualBounds{
        centerX - bounds.width * visualScale * 0.5F,
        centerY - bounds.height * visualScale * 0.5F,
        bounds.width * visualScale, bounds.height * visualScale};
    addButtonSurface(rectangles, visualBounds, fill, border, hoverAmount, pressAmount);
    if (pressAmount > 0.0F) {
      addRoundedRect(rectangles, visualBounds, border,
                     std::min(12.0F, visualBounds.height * 0.5F),
                     pressAmount * 0.12F);
    }
    if (rippleOpacity > 0.0F) {
      addRoundedRect(rectangles, rippleBounds, border,
                     rippleBounds.width * 0.5F, rippleOpacity);
    }

    const float iconRatio = (label.empty() ? 0.82F : 0.50F) * settings.iconScale;
    float iconSize =
        icon.empty() ? 0.0F
                     : std::min({32.0F, bounds.height * iconRatio,
                                 bounds.width * iconRatio});
    const float gap = iconSize > 0.0F && !label.empty() ? 7.0F : 0.0F;
    if (!label.empty()) {
      label = fitText(std::move(label),
                      std::max(0.0F, bounds.width - iconSize - gap - 16.0F));
    }
    const float textWidth = label.empty() ? 0.0F : renderer.measureText(label);
    const float contentWidth = iconSize + gap + textWidth;
    float contentX = visualBounds.x +
        std::max(0.0F, (visualBounds.width - contentWidth) * 0.5F);
    if (iconSize > 0.0F) {
      const float iconY = visualBounds.y + (visualBounds.height - iconSize) * 0.5F;
      render::ImageItem image{
          iconPath(icon), contentX, iconY, iconSize, iconSize, 1.0F};
      if (std::filesystem::path(icon).extension() == ".svg") {
        image.tint = textColor;
        image.themed = true;
      }
      image.rotation = iconRotation;
      images.push_back(std::move(image));
      contentX += iconSize + gap;
    }
    if (!label.empty()) {
      text.push_back({std::move(label), contentX,
                      renderer.baselineForCenter(visualBounds.y + visualBounds.height * 0.5F),
                      textColor});
    }
    opacity = std::clamp(opacity, 0.0F, 1.0F);
    for (std::size_t index = rectangleStart; index < rectangles.size(); ++index) {
      rectangles[index].opacity *= opacity;
    }
    for (std::size_t index = textStart; index < text.size(); ++index) {
      text[index].opacity *= opacity;
    }
    for (std::size_t index = imageStart; index < images.size(); ++index) {
      images[index].opacity *= opacity;
    }
  }

  void drawSwitch(std::vector<render::RectItem>& rectangles, const Bounds& bounds,
                  std::string_view key, bool enabled, float scale,
                  const Palette& palette) const {
    const std::string switchKey(key);
    float& position = switchPositions[switchKey];
    const float target = enabled ? 1.0F : 0.0F;
    const float blend = settings.animations
                            ? 1.0F - std::exp(-frameDeltaSeconds * 20.0F)
                            : 1.0F;
    position += (target - position) * blend;
    if (std::abs(position - target) < 0.005F) {
      position = target;
    }

    const float trackWidth = 48.0F * scale;
    const float trackHeight = 28.0F * scale;
    const float thumbSize = 19.0F * scale;
    const Bounds track{
        bounds.x + bounds.width - trackWidth,
        bounds.y + (bounds.height - trackHeight) * 0.5F,
        trackWidth, trackHeight};
    addRoundedRect(rectangles, track,
                   enabled ? palette.primary : palette.outline,
                   trackHeight * 0.5F);
    addRoundedRect(rectangles,
                   {track.x + 1.0F * scale, track.y + 1.0F * scale,
                    track.width - 2.0F * scale,
                    track.height - 2.0F * scale},
                   enabled ? palette.primary : palette.elevated,
                   trackHeight * 0.5F);
    const auto pressed = buttonPressTimes.find(buttonKey(bounds));
    if (pressed != buttonPressTimes.end()) {
      const float elapsed =
          std::chrono::duration<float>(std::chrono::steady_clock::now() -
                                       pressed->second.started)
              .count();
      const float progress = std::clamp(elapsed / 0.32F, 0.0F, 1.0F);
      if (progress < 1.0F) {
        addRoundedRect(rectangles, track,
                       enabled ? palette.primaryContainer : palette.outline,
                       trackHeight * 0.5F, (1.0F - progress) * 0.12F);
        const float diameter = trackHeight * progress;
        if (diameter > 1.0F) {
          const float rippleX = std::clamp(
              static_cast<float>(pressed->second.x) - diameter * 0.5F,
              track.x, track.x + track.width - diameter);
          const float rippleY = std::clamp(
              static_cast<float>(pressed->second.y) - diameter * 0.5F,
              track.y, track.y + track.height - diameter);
          addRoundedRect(rectangles,
                         {rippleX, rippleY, diameter, diameter},
                         palette.primaryContainer, diameter * 0.5F,
                         (1.0F - progress) * 0.18F);
        }
      }
    }
    const float thumbX =
        track.x + 3.0F * scale +
        position * (trackWidth - thumbSize - 6.0F * scale);
    addRoundedRect(rectangles,
                   {thumbX, track.y + (trackHeight - thumbSize) * 0.5F,
                    thumbSize, thumbSize},
                   enabled ? std::array<float, 3>{1.0F, 1.0F, 1.0F}
                           : palette.secondaryText,
                   thumbSize * 0.5F);
  }

  void drawSlider(std::vector<render::RectItem>& rectangles,
                  const Bounds& bounds, std::string_view key, float fraction,
                  float scale, const Palette& palette) const {
    const std::string sliderKey(key);
    float& hoverAmount = hoverAmounts[sliderKey];
    const float target = isHovered(bounds) ? 1.0F : 0.0F;
    const float blend = settings.animations
                            ? 1.0F - std::exp(-frameDeltaSeconds * 18.0F)
                            : 1.0F;
    hoverAmount += (target - hoverAmount) * blend;
    if (hoverAmount < 0.004F) {
      hoverAmount = 0.0F;
    }

    const float clamped = std::clamp(fraction, 0.0F, 1.0F);
    const float thumb = sliderThumbSize(bounds.height);
    const float radius = thumb * 0.5F;
    const float trackHeight = std::max(4.0F, 6.0F * scale);
    const float centerY = bounds.y + bounds.height * 0.5F;
    const float travel = std::max(0.0F, bounds.width - thumb);
    const float thumbCenter = bounds.x + radius + clamped * travel;
    const float trackLeft = bounds.x + radius;
    const float trackRight = bounds.x + bounds.width - radius;
    const float trackWidth = std::max(0.0F, trackRight - trackLeft);
    const float filledWidth =
        std::clamp(thumbCenter - trackLeft, trackHeight, trackWidth);

    addRoundedRect(rectangles,
                   {trackLeft, centerY - trackHeight * 0.5F, trackWidth,
                    trackHeight},
                   palette.outline, trackHeight * 0.5F, 0.9F);
    addRoundedRect(rectangles,
                   {trackLeft, centerY - trackHeight * 0.5F, filledWidth,
                    trackHeight},
                   palette.primary, trackHeight * 0.5F);
    if (hoverAmount > 0.0F) {
      const float glow = thumb * 1.5F;
      addRoundedRect(rectangles,
                     {thumbCenter - glow * 0.5F, centerY - glow * 0.5F, glow,
                      glow},
                     palette.primaryContainer, glow * 0.5F,
                     hoverAmount * 0.5F);
    }
    addRoundedRect(rectangles,
                   {thumbCenter - radius, centerY - radius, thumb, thumb},
                   palette.primary, radius);
    addRoundedRect(rectangles,
                   {thumbCenter - radius + 2.0F, centerY - radius + 2.0F,
                    std::max(0.0F, thumb - 4.0F),
                    std::max(0.0F, thumb - 4.0F)},
                   palette.elevated, std::max(0.0F, radius - 2.0F));
  }

  std::vector<std::string> wrappedText(std::string_view value,
                                       float maxWidth) const {
    std::vector<std::string> lines;
    std::string line;
    for (std::size_t offset = 0; offset < value.size();) {
      const DecodedCodepoint decoded = decodeCodepoint(value, offset);
      const std::string glyph(value.substr(offset, decoded.length));
      offset += decoded.length;
      if (decoded.value == U'\n') {
        if (!line.empty()) {
          lines.push_back(std::move(line));
          line.clear();
        }
        continue;
      }
      if (decoded.value == U' ' && line.empty()) {
        continue;
      }
      const std::string candidate = line + glyph;
      if (!line.empty() && renderer.measureText(candidate) > maxWidth) {
        const std::size_t breakAt = line.find_last_of(' ');
        if (breakAt != std::string::npos) {
          std::string remainder = line.substr(breakAt + 1);
          line.resize(breakAt);
          lines.push_back(std::move(line));
          line = std::move(remainder);
          if (decoded.value != U' ') {
            line += glyph;
          }
        } else {
          lines.push_back(std::move(line));
          line = decoded.value == U' ' ? std::string{} : glyph;
        }
      } else {
        line = candidate;
      }
    }
    if (!line.empty()) {
      lines.push_back(std::move(line));
    }
    if (lines.empty()) {
      lines.push_back(catalog.text("info.noDescription"));
    }
    return lines;
  }

  void drawDropdown(const Layout& layout,
                    std::vector<render::RectItem>& rectangles,
                    std::vector<render::TextItem>& text,
                    std::vector<render::ImageItem>& images,
                    const Palette& palette) const {
    const std::size_t choiceCount = dropdownChoiceCount();
    if (dropdownKind == DropdownKind::none || choiceCount == 0 ||
        dropdownTransition <= 0.005F || cacheConfirmOpen) {
      return;
    }

    const DropdownGeometry geometry = dropdownGeometry(layout);
    const Bounds& panel = geometry.panel;
    addRoundedRect(rectangles,
                   {panel.x, panel.y + 4.0F, panel.width, panel.height},
                   {0.025F, 0.025F, 0.04F}, 16.0F, dropdownTransition * 0.45F);
    addRoundedRect(rectangles, panel, palette.outline, 16.0F, dropdownTransition);
    addRoundedRect(rectangles,
                   {panel.x + 1.0F, panel.y + 1.0F, panel.width - 2.0F,
                    panel.height - 2.0F},
                   palette.elevated, 15.0F, dropdownTransition);

    const std::size_t first =
        static_cast<std::size_t>(std::max(0, dropdownScroll));

    // Smooth segmented-control-like glider for the source chooser.
    if (dropdownKind == DropdownKind::source && choiceCount > 0) {
      const float gliderY = panel.y + 4.0F +
                            std::clamp(sourceSelectionVisual, 0.0F, 1.0F) *
                                geometry.rowHeight;
      const Bounds glider{panel.x + 4.0F, gliderY, panel.width - 8.0F,
                          geometry.rowHeight};
      addRoundedRect(rectangles, glider, palette.primaryContainer, 12.0F,
                     dropdownTransition);
      const float moving = std::clamp(
          std::abs((useFlatpak ? 1.0F : 0.0F) - sourceSelectionVisual) * 6.0F,
          0.0F, 1.0F);
      if (moving > 0.01F) {
        addRoundedRect(rectangles, glider, palette.primary, 12.0F,
                       dropdownTransition * 0.06F * moving);
      }
    }

    for (int row = 0; row < geometry.visibleRows; ++row) {
      const std::size_t index = first + static_cast<std::size_t>(row);
      if (index >= choiceCount) {
        break;
      }
      const Bounds rowBounds{
          panel.x + 4.0F,
          panel.y + 4.0F + static_cast<float>(row) * geometry.rowHeight,
          panel.width - 8.0F, geometry.rowHeight - 2.0F};
      const bool currentChoice = dropdownChoiceIsCurrent(index);
      const bool highlighted =
          static_cast<int>(index) == dropdownHighlightedIndex;
      const bool hovered = isHovered(rowBounds);
      std::string hoverKey = "font-dropdown:" + std::to_string(index);
      float& hoverAmount = hoverAmounts[hoverKey];
      const float blend = settings.animations
                              ? 1.0F - std::exp(-frameDeltaSeconds * 18.0F)
                              : 1.0F;
      hoverAmount += ((hovered ? 1.0F : 0.0F) - hoverAmount) * blend;
      if (dropdownKind == DropdownKind::source) {
        if (!currentChoice && hoverAmount > 0.005F) {
          addRoundedRect(rectangles, rowBounds, palette.surface, 10.0F,
                         dropdownTransition * hoverAmount * 0.45F);
        }
      } else if (currentChoice || highlighted || hoverAmount > 0.005F) {
        const std::array<float, 3> color =
            currentChoice || highlighted ? palette.primaryContainer
                                         : palette.surface;
        addRoundedRect(rectangles, rowBounds, color, 10.0F,
                       dropdownTransition *
                           (currentChoice ? 0.9F
                                          : highlighted
                                                ? std::max(0.55F, hoverAmount * 0.8F)
                                                : hoverAmount * 0.8F));
      }

      const std::string label = dropdownChoiceLabel(index);
      const float indicatorSize =
          std::min({32.0F, geometry.rowHeight * 0.80F,
                    18.0F * settings.iconScale});
      const bool submenuArrow = dropdownKind == DropdownKind::source &&
                                index == 0 && aurSubmenuAvailable();
      const float labelWidth = std::max(
          0.0F, rowBounds.width -
                    (dropdownKind == DropdownKind::source
                         ? (submenuArrow ? 34.0F : 0.0F)
                         : indicatorSize) -
                    28.0F);
      const float baseline =
          renderer.baselineForCenter(rowBounds.y + rowBounds.height * 0.5F);
      text.push_back(
          {fitText(label, labelWidth),
           rowBounds.x + 12.0F,
           baseline,
           currentChoice ? palette.primary : palette.text,
           dropdownTransition});
      if (submenuArrow) {
        const float arrowSize =
            std::min({20.0F, geometry.rowHeight * 0.58F,
                      18.0F * settings.iconScale});
        const float arrowAngle =
            (1.0F - std::clamp(sourceSubmenuTransition, 0.0F, 1.0F)) *
            3.14159265358979323846F;
        const float arrowX =
            rowBounds.x + rowBounds.width - arrowSize - 12.0F;
        const float arrowY =
            rowBounds.y + (rowBounds.height - arrowSize) * 0.5F;
        render::ImageItem arrow{
            iconPath("chevron.svg"), arrowX, arrowY, arrowSize, arrowSize,
            dropdownTransition, false,
            currentChoice || sourceSubmenuOpen ? palette.primary
                                               : palette.secondaryText,
            true};
        arrow.rotation = arrowAngle;
        images.push_back(std::move(arrow));
      }
      if (currentChoice && dropdownKind != DropdownKind::source) {
        images.push_back(
            {iconPath("done.svg"),
             rowBounds.x + rowBounds.width - indicatorSize - 10.0F,
             rowBounds.y + (rowBounds.height - indicatorSize) / 2.0F,
             indicatorSize, indicatorSize, dropdownTransition, false,
             palette.primary, true});
      }
    }
    if (choiceCount >
        static_cast<std::size_t>(geometry.visibleRows)) {
      const Bounds track{panel.x + panel.width - 5.0F, panel.y + 6.0F, 2.0F,
                         panel.height - 12.0F};
      const float thumbHeight =
          std::max(16.0F, track.height *
                              static_cast<float>(geometry.visibleRows) /
                              static_cast<float>(choiceCount));
      const int maxScroll =
          static_cast<int>(choiceCount) - geometry.visibleRows;
      const float fraction =
          maxScroll > 0
              ? static_cast<float>(dropdownScroll) / static_cast<float>(maxScroll)
              : 0.0F;
      addRoundedRect(rectangles, track, palette.outline, 1.0F,
                     dropdownTransition * 0.45F);
      addRoundedRect(
          rectangles,
          {track.x, track.y + (track.height - thumbHeight) * fraction,
           track.width, thumbHeight},
          palette.primary, 1.0F, dropdownTransition);
    }
  }

  void drawSourceSubmenu(const Layout& layout,
                         std::vector<render::RectItem>& rectangles,
                         std::vector<render::TextItem>& text,
                         std::vector<render::ImageItem>& images,
                         const Palette& palette) const {
    if (!aurSubmenuAvailable() ||
        (!sourceSubmenuOpen && sourceSubmenuTransition <= 0.005F)) {
      return;
    }
    const DropdownGeometry geometry = sourceSubmenuGeometry(layout);
    if (geometry.visibleRows <= 0) {
      return;
    }
    const float opacity = std::clamp(sourceSubmenuTransition, 0.0F, 1.0F);
    const DropdownGeometry parentGeometry = dropdownGeometry(layout);
    const bool opensToRight =
        geometry.panel.x >= parentGeometry.panel.x + parentGeometry.panel.width;
    Bounds panel = geometry.panel;
    panel.x += (1.0F - opacity) * 8.0F * (opensToRight ? -1.0F : 1.0F);
    addRoundedRect(rectangles,
                   {panel.x, panel.y + 4.0F, panel.width, panel.height},
                   {0.025F, 0.025F, 0.04F}, 16.0F, opacity * 0.45F);
    addRoundedRect(rectangles, panel, palette.outline, 16.0F, opacity);
    addRoundedRect(rectangles,
                   {panel.x + 1.0F, panel.y + 1.0F, panel.width - 2.0F,
                    panel.height - 2.0F},
                   palette.elevated, 15.0F, opacity);

    constexpr std::array<const char*, 2> labels{"Pacman", "AUR"};
    const float selectionPosition =
        std::clamp(sourceSubmenuSelectionVisual, 0.0F, 1.0F);
    const float gliderHeight = geometry.rowHeight - 2.0F;
    const Bounds glider{
        panel.x + 4.0F,
        panel.y + 4.0F + selectionPosition * geometry.rowHeight,
        panel.width - 8.0F, gliderHeight};
    addRoundedRect(rectangles, glider, palette.primaryContainer, 10.0F,
                   opacity);
    const float moving = std::clamp(
        std::abs((useAur ? 1.0F : 0.0F) - sourceSubmenuSelectionVisual) * 6.0F,
        0.0F, 1.0F);
    if (moving > 0.01F) {
      addRoundedRect(rectangles, glider, palette.primary, 10.0F,
                     opacity * 0.06F * moving);
    }
    for (int row = 0; row < geometry.visibleRows; ++row) {
      const Bounds rowBounds{
          panel.x + 4.0F,
          panel.y + 4.0F + static_cast<float>(row) * geometry.rowHeight,
          panel.width - 8.0F, gliderHeight};
      const bool currentChoice = row == (useAur ? 1 : 0);
      const bool hovered = isHovered(rowBounds);
      std::string hoverKey = "source-submenu:" + std::to_string(row);
      float& hoverAmount = hoverAmounts[hoverKey];
      const float blend = settings.animations
                              ? 1.0F - std::exp(-frameDeltaSeconds * 18.0F)
                              : 1.0F;
      hoverAmount += ((hovered ? 1.0F : 0.0F) - hoverAmount) * blend;
      if (!currentChoice && hoverAmount > 0.005F) {
        addRoundedRect(rectangles, rowBounds, palette.surface, 10.0F,
                       opacity * std::max(0.45F, hoverAmount * 0.7F));
      }
      const float indicatorSize =
          std::min({32.0F, geometry.rowHeight * 0.80F,
                    18.0F * settings.iconScale});
      const float labelWidth =
          std::max(0.0F, rowBounds.width - indicatorSize - 28.0F);
      text.push_back(
          {fitText(labels[static_cast<std::size_t>(row)], labelWidth),
           rowBounds.x + 12.0F,
           renderer.baselineForCenter(rowBounds.y + rowBounds.height * 0.5F),
           currentChoice ? palette.primary : palette.text, opacity});
    }
    const float indicatorSize =
        std::min({32.0F, geometry.rowHeight * 0.80F,
                  18.0F * settings.iconScale});
    const float indicatorCenterY =
        panel.y + 4.0F + selectionPosition * geometry.rowHeight +
        gliderHeight * 0.5F;
    images.push_back(
        {iconPath("done.svg"),
         panel.x + panel.width - 4.0F - indicatorSize - 10.0F,
         indicatorCenterY - indicatorSize * 0.5F, indicatorSize,
         indicatorSize, opacity, false, palette.primary, true});
  }

  void drawSettings(const Layout& layout, std::vector<render::RectItem>& rectangles,
                    std::vector<render::TextItem>& text,
                    std::vector<render::ImageItem>& images,
                    const Palette& palette) const {
    const Bounds& panel = layout.settingsPanel;
    const float scale = layout.settingsScale;
    addRoundedRect(rectangles, {panel.x, panel.y + 6.0F, panel.width, panel.height},
                   themeIsLight() ? std::array<float, 3>{0.76F, 0.74F, 0.79F}
                                  : std::array<float, 3>{0.035F, 0.03F, 0.05F},
                   28.0F);
    addRoundedRect(rectangles, panel, palette.outline, 28.0F);
    addRoundedRect(rectangles, {panel.x + 1.5F, panel.y + 1.5F,
                                panel.width - 3.0F, panel.height - 3.0F},
                   palette.surface, 26.0F);

    {
      const std::string settingsTitle = catalog.text("settings.header");
      text.push_back({fitText(settingsTitle,
                              layout.settingsHeaderCloseButton.x - panel.x - 48.0F),
                      panel.x + 30.0F,
                      panel.y + 44.0F * scale,
                      palette.text});
      if (!settingsStatus.empty()) {
        const float titleEnd = panel.x + 30.0F + renderer.measureText(settingsTitle);
        const float statusRight = layout.settingsHeaderCloseButton.x - 8.0F;
        const float statusWidth = std::max(0.0F, statusRight - titleEnd - 16.0F);
        const std::string fittedStatus = fitText(settingsStatus, statusWidth);
        text.push_back({fittedStatus,
                        statusRight - renderer.measureText(fittedStatus),
                        panel.y + 44.0F * scale, palette.secondaryText});
      }
      drawButton(rectangles, text, images, layout.settingsHeaderCloseButton, "",
                 palette.elevated, palette.outline, palette.text, "close.svg");
      const bool narrowPanel = panel.width < 500.0F;
      const std::string appearanceLabel =
          catalog.text(narrowPanel ? "settings.look" : "settings.appearance");
      const std::string behaviorLabel = catalog.text("settings.behavior");
      const auto tabFill = [&palette](bool selected) {
        return selected ? palette.primaryContainer : palette.elevated;
      };
      const auto tabBorder = [&palette](bool selected) {
        return selected ? palette.primary : palette.outline;
      };
      drawButton(rectangles, text, images, layout.appearanceTab,
                 appearanceLabel,
                 tabFill(settingsCategory == SettingsCategory::appearance),
                 tabBorder(settingsCategory == SettingsCategory::appearance),
                 palette.text);
      drawButton(rectangles, text, images, layout.behaviorTab, behaviorLabel,
                 tabFill(settingsCategory == SettingsCategory::behavior),
                 tabBorder(settingsCategory == SettingsCategory::behavior),
                 palette.text);
      drawButton(rectangles, text, images, layout.themesTab,
                 catalog.text("settings.themes"),
                 tabFill(settingsCategory == SettingsCategory::themes),
                 tabBorder(settingsCategory == SettingsCategory::themes),
                 palette.text);
      drawButton(rectangles, text, images, layout.systemTab,
                 catalog.text("settings.system"),
                 tabFill(settingsCategory == SettingsCategory::system),
                 tabBorder(settingsCategory == SettingsCategory::system),
                 palette.text);

      const std::size_t categoryRectangleStart = rectangles.size();
      const std::size_t categoryTextStart = text.size();
      const std::size_t categoryImageStart = images.size();
      const float settingLabelX = panel.x + 30.0F;
      const auto addSettingLabel = [&](std::string label, const Bounds& control) {
        const float available = std::max(0.0F, control.x - settingLabelX - 12.0F);
        text.push_back({fitText(std::move(label), available), settingLabelX,
                        renderer.baselineForCenter(control.y + control.height * 0.5F),
                        palette.secondaryText});
      };

      if (settingsCategory == SettingsCategory::appearance) {
        addSettingLabel(catalog.text(narrowPanel ? "settings.font"
                                                 : "settings.fontSize"),
                        layout.fontSizeSlider);
        const float fontProgress =
            settings.animations ? fontSizeTransition : 1.0F;
        const float valueCenter = layout.appearanceValueCenterX;
        const float fontSizeBaseline = renderer.baselineForCenter(
            layout.fontSizeSlider.y + layout.fontSizeSlider.height * 0.5F);
        const std::string currentSize =
            std::to_string(renderer.fontSize()) + " px";
        const std::string previousSize =
            std::to_string(previousFontSize) + " px";
        if (fontProgress < 1.0F) {
          text.push_back({previousSize,
                          valueCenter - renderer.measureText(previousSize) * 0.5F,
                          fontSizeBaseline - 6.0F * fontProgress * scale,
                          palette.secondaryText, 1.0F - fontProgress});
        }
        text.push_back({currentSize,
                        valueCenter - renderer.measureText(currentSize) * 0.5F,
                        fontSizeBaseline +
                            6.0F * (1.0F - fontProgress) * scale,
                        palette.text, fontProgress});
        addSettingLabel(catalog.text(narrowPanel ? "settings.fontFace"
                                                 : "settings.fontFamily"),
                        layout.fontFamilyButton);
        addSettingLabel(catalog.text(narrowPanel ? "settings.style"
                                                 : "settings.fontStyle"),
                        layout.fontStyleButton);
        addSettingLabel(catalog.text("settings.language"), layout.languageButton);
        addSettingLabel(catalog.text("settings.iconSize"),
                        layout.iconSizeSlider);
        addSettingLabel(catalog.text("settings.cornerRadius"),
                        layout.cornerRadiusSlider);
        addSettingLabel(catalog.text("settings.borderSize"),
                        layout.borderSizeSlider);
        const std::string iconSizeValue =
            std::to_string(static_cast<int>(std::round(settings.iconScale * 100.0F))) + "%";
        const std::string radiusValue =
            std::to_string(static_cast<int>(settings.cornerRadius));
        std::ostringstream borderValueStream;
        borderValueStream << std::fixed << std::setprecision(1) << settings.borderSize;
        const std::string borderValue = borderValueStream.str();
        const auto addSliderValue = [&](const std::string& value, const Bounds& slider) {
          text.push_back(
              {value, valueCenter - renderer.measureText(value) * 0.5F,
               renderer.baselineForCenter(slider.y + slider.height * 0.5F),
               palette.text});
        };
        addSliderValue(iconSizeValue, layout.iconSizeSlider);
        addSliderValue(radiusValue, layout.cornerRadiusSlider);
        addSliderValue(borderValue, layout.borderSizeSlider);
      } else if (settingsCategory == SettingsCategory::behavior) {
        addSettingLabel(catalog.text("settings.compactList"), layout.densityButton);
        addSettingLabel(catalog.text("settings.smoothScrolling"),
                        layout.smoothScrollButton);
        addSettingLabel(catalog.text("settings.clickSparks"), layout.sparkButton);
        addSettingLabel(catalog.text("settings.animations"), layout.animationButton);
        addSettingLabel(catalog.text(narrowPanel ? "settings.descriptions"
                                                 : "settings.packageDescriptions"),
                        layout.descriptionsButton);
        addSettingLabel(catalog.text("settings.restoreSearch"),
                        layout.restoreSearchButton);
      } else if (settingsCategory == SettingsCategory::themes) {
        addSettingLabel(catalog.text("settings.theme"), layout.themeButton);
        const float folderBaseline = renderer.baselineForCenter(
            layout.fontFamilyButton.y + layout.fontFamilyButton.height * 0.5F);
        text.push_back({fitText(catalog.text("settings.themeFolder"),
                                panel.width - 60.0F),
                        panel.x + 30.0F, folderBaseline,
                        palette.secondaryText});
        text.push_back({fitText("~/.config/flux/themes/", panel.width - 60.0F),
                        panel.x + 30.0F,
                        renderer.baselineForCenter(
                            layout.fontStyleButton.y +
                            layout.fontStyleButton.height * 0.5F),
                        palette.text});
      } else {
        const float firstRowCenterY =
            layout.fontSizeSlider.y + layout.fontSizeSlider.height * 0.5F;
        text.push_back({fitText(catalog.text("settings.systemThemeDescription"),
                                panel.width - 60.0F),
                        panel.x + 30.0F,
                        renderer.baselineForCenter(firstRowCenterY),
                        palette.secondaryText});
        text.push_back({fitText(catalog.text("settings.packageCache"),
                                panel.width - 60.0F), panel.x + 30.0F,
                        layout.clearCacheButton.y - 20.0F * scale,
                        palette.secondaryText});
        text.push_back({fitText(catalog.text("settings.resetDescription"),
                                panel.width - 60.0F),
                        panel.x + 30.0F,
                        layout.resetSettingsButton.y - 20.0F * scale,
                        palette.secondaryText});
        const float rendererBaseline = renderer.baselineForCenter(
            layout.resetSettingsButton.y + layout.resetSettingsButton.height +
            28.0F * scale);
        text.push_back(
            {fitText(catalog.format("settings.renderer",
                                    {{"renderer", renderer.rendererInfo()}}),
                     panel.width - 60.0F),
             panel.x + 30.0F, rendererBaseline, palette.secondaryText});
      }

      if (settingsCategory == SettingsCategory::appearance) {
        const std::string dropdownArrow = "\xE2\x96\xBE";
        std::string familyLabel =
            fitText(renderer.fontFamily(), layout.fontFamilyButton.width - 32.0F);
        std::string styleLabel =
            fitText(renderer.fontStyle(), layout.fontStyleButton.width - 32.0F);
        familyLabel += " " + dropdownArrow;
        styleLabel += " " + dropdownArrow;
        const std::string languageLabel =
            catalog.text("language." + settings.language) + " " + dropdownArrow;

        const Bounds& fontSliderBounds =
            activeSlider == SliderKind::fontSize ? activeSliderBounds
                                                 : layout.fontSizeSlider;
        drawSlider(rectangles, fontSliderBounds, "slider-font-size",
                   (static_cast<float>(renderer.fontSize()) - kMinimumFontSize) /
                       static_cast<float>(kMaximumFontSize - kMinimumFontSize),
                   scale, palette);
        drawButton(rectangles, text, images, layout.fontFamilyButton,
                   std::move(familyLabel), palette.elevated, palette.outline,
                   palette.text);
        drawButton(rectangles, text, images, layout.fontStyleButton,
                   std::move(styleLabel), palette.elevated, palette.outline,
                   palette.text);
        drawButton(rectangles, text, images, layout.languageButton,
                   languageLabel, palette.elevated, palette.outline,
                   palette.text);
        drawSlider(rectangles, layout.iconSizeSlider, "slider-icon-size",
                   (settings.iconScale - 0.6F) / 1.2F, scale, palette);
        drawSlider(rectangles, layout.cornerRadiusSlider,
                   "slider-corner-radius", settings.cornerRadius / 32.0F, scale,
                   palette);
        drawSlider(rectangles, layout.borderSizeSlider, "slider-border-size",
                   settings.borderSize / 6.0F, scale, palette);
      } else if (settingsCategory == SettingsCategory::themes) {
        std::string themeLabel =
            fitText(currentThemeName(), layout.themeButton.width - 32.0F);
        themeLabel += " " + std::string("\xE2\x96\xBE");
        drawButton(rectangles, text, images, layout.themeButton,
                   std::move(themeLabel), palette.elevated, palette.outline,
                   palette.text);
      } else if (settingsCategory == SettingsCategory::behavior) {
        drawSwitch(rectangles, layout.densityButton, "compact-list",
                   settings.compactList, scale, palette);
        drawSwitch(rectangles, layout.smoothScrollButton, "smooth-scroll",
                   settings.smoothScroll, scale, palette);
        drawSwitch(rectangles, layout.sparkButton, "click-sparks",
                   settings.clickSparks, scale, palette);
        drawSwitch(rectangles, layout.animationButton, "animations",
                   settings.animations, scale, palette);
        drawSwitch(rectangles, layout.descriptionsButton,
                   "package-descriptions", settings.showPackageDescriptions,
                   scale, palette);
        drawSwitch(rectangles, layout.restoreSearchButton, "restore-last-search",
                   settings.restoreLastSearch, scale, palette);
      } else {
        drawButton(rectangles, text, images, layout.clearCacheButton,
                   catalog.text("settings.clear"),
                   {0.38F, 0.20F, 0.23F}, {0.64F, 0.33F, 0.38F},
                   {1.0F, 0.88F, 0.89F}, "delete.svg");
        drawButton(rectangles, text, images, layout.resetSettingsButton,
                   catalog.text("settings.reset"), palette.elevated, palette.outline,
                   palette.text);
      }
      const float categoryOpacity = std::clamp(categoryTransition, 0.0F, 1.0F);
      const float categoryOffset = (1.0F - categoryOpacity) * 10.0F * scale;
      for (std::size_t index = categoryRectangleStart; index < rectangles.size(); ++index) {
        rectangles[index].y += categoryOffset;
        rectangles[index].opacity *= categoryOpacity;
      }
      for (std::size_t index = categoryTextStart; index < text.size(); ++index) {
        text[index].baseline += categoryOffset;
        text[index].opacity *= categoryOpacity;
      }
      for (std::size_t index = categoryImageStart; index < images.size(); ++index) {
        images[index].y += categoryOffset;
        images[index].opacity *= categoryOpacity;
      }
      drawButton(rectangles, text, images, layout.closeSettingsButton,
                 catalog.text("settings.done"),
                 palette.primaryContainer, palette.primary, palette.text,
                 "done.svg");
    }
  }

  void drawContextMenu(int width, int height, const Layout& layout,
                       const Palette& palette) const {
    static_cast<void>(layout);
    if (contextMenuTransition <= 0.005F || contextMenu.packageIndex >= packages.size()) {
      return;
    }
    const std::vector<ContextMenuItem> items = contextMenuItems();
    if (items.empty()) {
      return;
    }
    const ContextMenuGeometry geometry = contextMenuGeometry(width, height);
    const Bounds& panel = geometry.panel;
    const float appear = contextMenuTransition;
    std::vector<render::RectItem> rectangles;
    std::vector<render::TextItem> text;
    std::vector<render::ImageItem> images;
    addRoundedRect(rectangles,
                   {panel.x, panel.y + 5.0F, panel.width, panel.height},
                   {0.0F, 0.0F, 0.0F}, 16.0F,
                   (themeIsLight() ? 0.16F : 0.34F) * appear);
    addRoundedRect(rectangles, panel, palette.outline, 16.0F, appear);
    addRoundedRect(rectangles,
                   {panel.x + 1.0F, panel.y + 1.0F, panel.width - 2.0F,
                    panel.height - 2.0F},
                   palette.elevated, 15.0F, appear);
    const float iconSize =
        std::min(18.0F, geometry.rowHeight * 0.55F) * settings.iconScale;
    for (std::size_t index = 0; index < items.size(); ++index) {
      const Bounds rowBounds{
          panel.x + 4.0F,
          panel.y + 4.0F + static_cast<float>(index) * geometry.rowHeight,
          panel.width - 8.0F, geometry.rowHeight - 2.0F};
      const std::string hoverKey = "context-menu:" + std::to_string(index);
      float& hoverAmount = hoverAmounts[hoverKey];
      const float blend = settings.animations
                              ? 1.0F - std::exp(-frameDeltaSeconds * 18.0F)
                              : 1.0F;
      hoverAmount +=
          ((isHovered(rowBounds) ? 1.0F : 0.0F) - hoverAmount) *
          blend;
      if (hoverAmount > 0.005F) {
        addRoundedRect(rectangles, rowBounds, palette.primaryContainer, 10.0F,
                       hoverAmount * 0.85F * appear);
      }
      float labelX = rowBounds.x + 12.0F;
      if (!items[index].icon.empty() && iconSize > 0.0F) {
        images.push_back(
            {iconPath(items[index].icon), rowBounds.x + 10.0F,
             rowBounds.y + (rowBounds.height - iconSize) * 0.5F, iconSize,
             iconSize, appear, false, palette.primary, true});
        labelX = rowBounds.x + 10.0F + iconSize + 10.0F;
      }
      text.push_back(
          {fitText(items[index].label,
                   rowBounds.x + rowBounds.width - labelX - 10.0F),
           labelX,
           renderer.baselineForCenter(rowBounds.y + rowBounds.height * 0.5F),
           palette.text, appear});
    }
    applyVisualSettings(rectangles);
    renderer.drawOverlay(width, height, rectangles, text, images);
  }

  void drawCacheConfirmation(int width, int height, const Layout& layout,
                             const Palette& palette) const {
    std::vector<render::RectItem> rectangles;
    std::vector<render::TextItem> text;
    std::vector<render::ImageItem> images;
    const Bounds& panel = layout.cacheConfirmPanel;
    const float scale = layout.confirmScale;
    addRoundedRect(rectangles,
                   {0.0F, 0.0F, static_cast<float>(width),
                    static_cast<float>(height)},
                   {0.01F, 0.015F, 0.025F}, 0.0F, 0.46F);
    addRoundedRect(rectangles,
                   {panel.x, panel.y + 6.0F, panel.width, panel.height},
                   themeIsLight() ? std::array<float, 3>{0.76F, 0.74F, 0.79F}
                                  : std::array<float, 3>{0.035F, 0.03F, 0.05F},
                   24.0F);
    addRoundedRect(rectangles, panel, palette.outline, 24.0F);
    addRoundedRect(rectangles,
                   {panel.x + 1.5F, panel.y + 1.5F,
                    panel.width - 3.0F, panel.height - 3.0F},
                   palette.surface, 22.0F);

    const float inset = std::min(24.0F, panel.width * 0.08F);
    const float lineHeight = std::max(16.0F, renderer.fontSize() * 1.25F);
    const float titleBaseline = panel.y + 46.0F * scale;
    const float bodyStart = panel.y + 82.0F * scale;
    const float bodyEnd = layout.cancelCacheButton.y - 10.0F;
    const int maxBodyLines = std::max(
        1, static_cast<int>((bodyEnd - bodyStart) / lineHeight));
    const float bodyWidth = std::max(1.0F, panel.width - inset * 2.0F);
    const std::string title = fitText(catalog.text("cache.confirmTitle"), bodyWidth);
    text.push_back({title, panel.x + inset, titleBaseline, palette.text});

    const pm::Manager active = activeManager();
    const std::string cacheManager =
        active == pm::Manager::aur
            ? "aur"
            : active == pm::Manager::dnf
            ? "dnf"
            : active == pm::Manager::apt
                  ? "apt"
                  : active == pm::Manager::flatpak ? "flatpak" : "pacman";
    const std::string details =
        catalog.text("cache.details." + cacheManager);
    const std::string location =
        catalog.text("cache.location." + cacheManager);
    std::vector<std::string> bodyLines = wrappedText(details, bodyWidth);
    const std::vector<std::string> locationLines = wrappedText(location, bodyWidth);
    bodyLines.insert(bodyLines.end(), locationLines.begin(), locationLines.end());
    if (bodyLines.size() > static_cast<std::size_t>(maxBodyLines)) {
      bodyLines.resize(static_cast<std::size_t>(maxBodyLines));
    }
    for (std::size_t index = 0; index < bodyLines.size(); ++index) {
      text.push_back({std::move(bodyLines[index]), panel.x + inset,
                      bodyStart + static_cast<float>(index) * lineHeight,
                      palette.secondaryText});
    }
    drawButton(rectangles, text, images, layout.cancelCacheButton,
               catalog.text("button.cancel"), palette.elevated,
               palette.outline, palette.text, "close.svg");
    drawButton(rectangles, text, images, layout.confirmCacheButton,
               catalog.text("button.clear"), {0.45F, 0.17F, 0.20F},
               {0.68F, 0.30F, 0.34F}, {1.0F, 0.90F, 0.91F}, "delete.svg");
    applyVisualSettings(rectangles);
    renderer.drawOverlay(width, height, rectangles, text, images);
  }

  void drawUpdateDialog(int width, int height, const Layout& layout,
                        const Palette& palette) const {
    std::vector<render::RectItem> rectangles;
    std::vector<render::TextItem> text;
    std::vector<render::ImageItem> images;
    const Bounds& panel = layout.updateDialogPanel;
    const float scale = layout.confirmScale;
    addRoundedRect(rectangles,
                   {0.0F, 0.0F, static_cast<float>(width),
                    static_cast<float>(height)},
                   {0.01F, 0.015F, 0.025F}, 0.0F, 0.48F);
    addRoundedRect(rectangles,
                   {panel.x, panel.y + 6.0F, panel.width, panel.height},
                   themeIsLight() ? std::array<float, 3>{0.76F, 0.74F, 0.79F}
                                  : std::array<float, 3>{0.035F, 0.03F, 0.05F},
                   24.0F);
    addRoundedRect(rectangles, panel, palette.outline, 24.0F);
    addRoundedRect(rectangles,
                   {panel.x + 1.5F, panel.y + 1.5F,
                    panel.width - 3.0F, panel.height - 3.0F},
                   palette.surface, 22.0F);

    const float inset = std::min(24.0F, panel.width * 0.08F);
    const std::string managerName = managerDisplayName(activeManager());
    const std::string details = catalog.format(
        "updates.description", {{"manager", managerName}});
    const auto lines = wrappedText(details, panel.width - inset * 2.0F);
    text.push_back({fitText(catalog.text("updates.title"), panel.width - inset * 2.0F),
                    panel.x + inset,
                    panel.y + 48.0F * scale, palette.text});
    const float lineHeight = std::max(16.0F, renderer.fontSize() * 1.3F);
    const std::size_t maxLines = static_cast<std::size_t>(std::max(
        1.0F, (layout.confirmUpdateButton.y - panel.y - 92.0F * scale) /
                  lineHeight));
    for (std::size_t index = 0; index < std::min(lines.size(), maxLines); ++index) {
      text.push_back({lines[index], panel.x + inset,
                      panel.y + 90.0F * scale +
                          static_cast<float>(index) * lineHeight,
                      palette.secondaryText});
    }
    drawButton(rectangles, text, images, layout.cancelUpdateButton,
               catalog.text("button.cancel"), palette.elevated,
               palette.outline, palette.text, "close.svg");
    drawButton(rectangles, text, images, layout.confirmUpdateButton,
               catalog.text("updates.action"), palette.primary,
               palette.primary, palette.onPrimary);
    applyVisualSettings(rectangles);
    renderer.drawOverlay(width, height, rectangles, text, images);
  }

  void drawPackageInfo(int width, int height, const Layout& layout,
                       const Palette& palette) const {
    std::vector<render::RectItem> rectangles;
    std::vector<render::TextItem> text;
    std::vector<render::ImageItem> images;
    const Bounds& panel = layout.infoDialogPanel;
    const float appear = settings.animations ? infoTransition : 1.0F;
    const float slide = (1.0F - appear) * 10.0F;
    addRoundedRect(rectangles,
                   {0.0F, 0.0F, static_cast<float>(width),
                    static_cast<float>(height)},
                   {0.015F, 0.02F, 0.035F}, 0.0F, 0.58F * appear);
    addRoundedRect(rectangles,
                   {panel.x, panel.y + 5.0F + slide, panel.width, panel.height},
                   {0.025F, 0.025F, 0.04F}, 24.0F, 0.45F * appear);
    addRoundedRect(rectangles, {panel.x, panel.y + slide, panel.width, panel.height},
                   palette.outline, 24.0F, appear);
    addRoundedRect(rectangles,
                   {panel.x + 1.5F, panel.y + 1.5F + slide, panel.width - 3.0F,
                    panel.height - 3.0F},
                   palette.surface, 22.0F, appear);

    const float inset = 24.0F;
    const float fontSize = static_cast<float>(renderer.fontSize());
    const float maxW = std::max(0.0F, panel.width - inset * 2.0F);
    const float lineH = std::max(18.0F, fontSize * 1.35F);

    Bounds closeBtn = layout.infoDialogCloseButton;
    closeBtn.y += slide;
    drawButton(rectangles, text, images, closeBtn, "",
               palette.elevated, palette.outline, palette.text, "close.svg");

    const std::string infoAppIcon = applicationIcons.resolve(infoPackage);
    const float infoIconSize = 52.0F;
    const float infoIconX = panel.x + inset;
    const float infoIconY = panel.y + 26.0F + slide;
    addRoundedRect(rectangles,
                   {infoIconX, infoIconY, infoIconSize, infoIconSize},
                   palette.elevated, 14.0F, appear);
    const float infoIconInset = infoAppIcon.empty() ? 12.0F : 5.0F;
    if (!infoAppIcon.empty()) {
      images.push_back(
          {infoAppIcon, infoIconX + infoIconInset, infoIconY + infoIconInset,
           infoIconSize - infoIconInset * 2.0F,
           infoIconSize - infoIconInset * 2.0F, appear});
    } else {
      render::ImageItem fallback{
          iconPath("packages.svg"), infoIconX + infoIconInset,
          infoIconY + infoIconInset, infoIconSize - infoIconInset * 2.0F,
          infoIconSize - infoIconInset * 2.0F, appear};
      fallback.tint = palette.secondaryText;
      fallback.themed = true;
      images.push_back(std::move(fallback));
    }
    const float infoTextX = infoIconX + infoIconSize + 14.0F;
    const float infoTextWidth =
        std::max(0.0F, panel.x + panel.width - inset - infoTextX);

    // Name
    text.push_back({fitText(infoPackage.name, infoTextWidth), infoTextX,
                    panel.y + 52.0F + slide, palette.text, appear});

    // Description (under name)
    float y = panel.y + 52.0F + lineH + slide;
    const std::string desc = infoPackage.description.empty()
                                 ? "-"
                                 : infoPackage.description;
    std::string descLine = desc;
    const auto nl = descLine.find_first_of("\n\r");
    if (nl != std::string::npos) descLine = descLine.substr(0, nl);
    auto descLines = wrappedText(descLine, infoTextWidth);
    for (std::size_t i = 0; i < descLines.size() && i < 2; ++i) {
      text.push_back({descLines[i], infoTextX, y, palette.secondaryText, appear});
      y += lineH;
    }

    // separator
    const float sepY = std::max(y + 6.0F, panel.y + 112.0F + slide);
    addRoundedRect(rectangles, {panel.x + inset, sepY, maxW, 1.0F},
                   palette.outline, 0.5F, 0.75F * appear);

    const pm::Manager infoManager =
        infoPackage.manager != pm::Manager::none ? infoPackage.manager
                                                 : activeManager();
    const std::string managerName = managerDisplayName(infoManager);
    const std::string statusText = catalog.text(
        infoPackage.installed ? "info.installed" : "info.available");
    const std::string sizeValue = infoPackage.size.empty() ? "-" : infoPackage.size;
    const std::string dateValue =
        infoPackage.installDate.empty() ? "-" : infoPackage.installDate;
    const std::string versionValue =
        infoPackage.version.empty() ? "-" : infoPackage.version;

    struct Row { std::string label; std::string value; std::array<float,3> color; };
    const std::vector<Row> rows = {
        {catalog.text("info.statusLabel"), statusText,
         infoPackage.installed ? palette.primary : palette.secondaryText},
        {catalog.text("info.managerLabel"), managerName, palette.text},
        {catalog.text("info.sizeLabel"), sizeValue, palette.text},
        {catalog.text("info.dateLabel"), dateValue, palette.text},
        {catalog.text("info.versionLabel"), versionValue, palette.text},
    };

    float rowY = sepY + 28.0F;
    const float labelW = std::min(maxW * 0.38F, 150.0F);
    for (const Row& row : rows) {
      text.push_back({row.label, panel.x + inset, rowY, palette.secondaryText, appear});
      text.push_back({fitText(row.value, maxW - labelW), panel.x + inset + labelW, rowY,
                      row.color, appear});
      rowY += lineH;
      if (rowY > panel.y + panel.height - 24.0F) break;
    }

    // Keep button text/icon opacity consistent with panel fade.
    // (Most items already carry appear; this is a safe final pass.)
    for (render::ImageItem& item : images) {
      if (item.opacity > appear) item.opacity = appear;
    }
    applyVisualSettings(rectangles);
    renderer.drawOverlay(width, height, rectangles, text, images);
  }

  void applyVisualSettings(std::vector<render::RectItem>& rectangles) const {
    const float radiusScale = settings.cornerRadius * cornerScale / 16.0F;
    for (std::size_t index = 0; index < rectangles.size(); ++index) {
      render::RectItem& rectangle = rectangles[index];
      const float rectangleMinDimension =
          std::min(rectangle.width, rectangle.height);
      rectangle.radius = std::clamp(
          rectangle.radius * radiusScale, 0.0F, rectangleMinDimension * 0.5F);
      if (index + 1 >= rectangles.size()) continue;
      render::RectItem& inner = rectangles[index + 1];
      const float insetX = inner.x - rectangle.x;
      const float insetY = inner.y - rectangle.y;
      const float oppositeInsetX =
          rectangle.x + rectangle.width - inner.x - inner.width;
      const float oppositeInsetY =
          rectangle.y + rectangle.height - inner.y - inner.height;
      const bool nestedBorder = insetX > 0.1F && insetY > 0.1F &&
          std::abs(insetX - insetY) < 0.1F &&
          std::abs(insetX - oppositeInsetX) < 0.1F &&
          std::abs(insetY - oppositeInsetY) < 0.1F && insetX <= 4.0F &&
          inner.width > 0.0F && inner.height > 0.0F;
      if (nestedBorder) {
        const float inset = std::min(
            settings.borderSize * cornerScale,
            std::min(rectangle.width, rectangle.height) * 0.25F);
        const float outerRadius = std::clamp(
            rectangle.radius, 0.0F,
            std::min(rectangle.width, rectangle.height) * 0.5F);
        inner.x = rectangle.x + inset;
        inner.y = rectangle.y + inset;
        inner.width = std::max(0.0F, rectangle.width - inset * 2.0F);
        inner.height = std::max(0.0F, rectangle.height - inset * 2.0F);
        const float innerMaxRadius =
            std::min(inner.width, inner.height) * 0.5F;
        rectangle.radius = outerRadius;
        inner.radius = std::clamp(outerRadius - inset, 0.0F, innerMaxRadius);
        // The inner fill already received its final radius above. Skipping it
        // here prevents the settings multiplier from being applied twice.
        ++index;
      }
    }
  }

  void drawSparkParticles(int width, int height) const {
    if (sparkParticles.empty()) {
      return;
    }
    std::vector<render::RectItem> rectangles;
    for (const SparkParticle& particle : sparkParticles) {
      const float progress =
          std::clamp(particle.age / particle.lifetime, 0.0F, 1.0F);
      const float size = particle.size * (1.0F - progress * 0.75F);
      addRoundedRect(rectangles,
                     {particle.x - size * 0.5F, particle.y - size * 0.5F,
                      size, size},
                     particle.color, size * 0.5F, 1.0F - progress);
    }
    applyVisualSettings(rectangles);
    renderer.drawOverlay(width, height, rectangles, {}, {});
  }

  void drawMainScene(int width, int height, const Layout& layout,
                     const Palette& palette) const {
    const bool sourceDropdownOpen =
        !settingsOpen && dropdownOpen && dropdownKind == DropdownKind::source;
    const bool baseHoverBlocked =
        settingsOpen || packageInfoOpen || infoTransition > 0.005F ||
        updatesOpen || cacheConfirmOpen || contextMenu.open ||
        sourceDropdownOpen;
    hoverInputEnabled = !baseHoverBlocked;
    std::vector<render::RectItem> rectangles;
    std::vector<render::TextItem> text;
    std::vector<render::ImageItem> images;
    std::vector<render::RectItem> packageRectangles;
    std::vector<render::TextItem> packageText;
    std::vector<render::ImageItem> packageImages;

    rectangles.push_back(
        {0.0F, 0.0F, static_cast<float>(width), static_cast<float>(height),
         palette.background});
    rectangles.push_back({0.0F, 0.0F, static_cast<float>(width), layout.headerHeight,
                          palette.header});
    addRoundedRect(rectangles,
                   {layout.searchCard.x, layout.searchCard.y + 3.0F,
                    layout.searchCard.width, layout.searchCard.height},
                   {0.0F, 0.0F, 0.0F}, 22.0F,
                   themeIsLight() ? 0.07F : 0.20F);
    addRoundedRect(rectangles, layout.searchCard, palette.surface, 22.0F);
    addRoundedRect(rectangles,
                   {layout.searchField.x - 2.0F, layout.searchField.y - 2.0F,
                    layout.searchField.width + 4.0F, layout.searchField.height + 4.0F},
                   searchFocused ? palette.primary : palette.outline, 18.0F);
    addRoundedRect(rectangles, layout.searchField, palette.elevated, 16.0F);
    addRoundedRect(rectangles, layout.resultsPanel, palette.surface, 24.0F);

    const float logoSize = std::min(46.0F, layout.headerHeight * 0.82F);
    const Bounds logoSurface{layout.horizontalMargin,
                             (layout.headerHeight - logoSize) * 0.5F,
                             logoSize, logoSize};
    addRoundedRect(rectangles, logoSurface, palette.elevated, logoSize * 0.5F);
    const float logoInset = logoSize * 0.05F;
    images.push_back({iconPath("Flux.svg"), logoSurface.x + logoInset,
                      logoSurface.y + logoInset,
                      logoSize - logoInset * 2.0F,
                      logoSize - logoInset * 2.0F, 1.0F});
    text.push_back({"Flux", layout.horizontalMargin + logoSize + 8.0F,
                    renderer.baselineForCenter(layout.headerHeight * 0.5F),
                    palette.text});
    if (status != catalog.text("status.initial") &&
        status != catalog.text("status.enterQuery")) {
      text.push_back({fitText(status, static_cast<float>(width) -
                                         layout.queryTextX -
                                         layout.horizontalMargin),
                      layout.queryTextX - 16.0F,
                      layout.statusBaseline + 16.0F, palette.secondaryText});
    }
    const bool packagesActive = view == ViewMode::packages;
    const bool installedActive = view == ViewMode::installed;
    const bool updatesActive = view == ViewMode::updates;
    drawButton(rectangles, text, images, layout.packagesButton, "",
               packagesActive ? palette.primaryContainer : palette.elevated,
               packagesActive ? palette.primary : palette.outline,
               palette.text, "packages.svg", "navigation:packages");
    if (showPackagesClose && sourceSwitcherAvailable()) {
      drawButton(rectangles, text, images, layout.packagesCloseButton, "",
                 palette.elevated, palette.outline, palette.text, "close.svg",
                 "navigation:packages-close");
    }
    if (hasManager()) {
      drawButton(rectangles, text, images, layout.installedButton, "",
                 installedActive ? palette.primaryContainer : palette.elevated,
                 installedActive ? palette.primary : palette.outline,
                 palette.text, "installed.svg", "navigation:installed");
      drawButton(rectangles, text, images, layout.updatesButton, "",
                 updatesActive ? palette.primaryContainer : palette.elevated,
                 updatesActive ? palette.primary : palette.outline,
                 palette.text, "update.svg", "navigation:updates");
    }
    drawButton(rectangles, text, images, layout.settingsButton, "",
               palette.elevated, palette.outline, palette.text, "settings.svg",
               "navigation:settings");
    if (view == ViewMode::updates) {
      drawButton(rectangles, text, images, layout.reloadButton, "",
                 palette.elevated, palette.outline, palette.text, "reload.svg",
                 "updates:reload", 1.0F, reloadSpinAngle);
    }
    drawButton(rectangles, text, images, layout.searchButton,
               view == ViewMode::updates ? catalog.text("updates.action")
                                         : catalog.text("search.button"),
               palette.primary, palette.primary, palette.onPrimary);
    if ((view == ViewMode::packages || view == ViewMode::installed ||
         view == ViewMode::updates) &&
        layout.showClearQueryButton &&
        clearQueryButtonTransition > 0.005F) {
      const float scale = 0.82F + clearQueryButtonTransition * 0.18F;
      const Bounds animatedClearButton{
          layout.clearQueryButton.x +
              layout.clearQueryButton.width * (1.0F - scale) * 0.5F,
          layout.clearQueryButton.y +
              layout.clearQueryButton.height * (1.0F - scale) * 0.5F,
          layout.clearQueryButton.width * scale,
          layout.clearQueryButton.height * scale};
      drawButton(rectangles, text, images, animatedClearButton, "",
                 palette.elevated, palette.outline, palette.secondaryText,
                 "close.svg", {}, clearQueryButtonTransition);
    }

    const float availableTextWidth = layout.queryTextWidth;
    const auto [viewStart, viewEnd] = queryViewRange(availableTextWidth);
    lastQueryViewStartWidth =
        query.empty()
            ? 0.0F
            : renderer.measureText(std::string_view(query).substr(0, viewStart));
    if ((view == ViewMode::packages || view == ViewMode::installed ||
         view == ViewMode::updates) &&
        hasSelection()) {
      const std::size_t selectedStart = std::max(viewStart, std::min(selectionAnchor, queryCursor));
      const std::size_t selectedEnd = std::min(viewEnd, std::max(selectionAnchor, queryCursor));
      if (selectedEnd > selectedStart) {
        const float selectionX =
            layout.queryTextX +
            renderer.measureText(std::string_view(query).substr(
                viewStart, selectedStart - viewStart));
        const float selectionWidth = renderer.measureText(
            std::string_view(query).substr(selectedStart,
                                           selectedEnd - selectedStart));
        addRoundedRect(
            rectangles,
            {selectionX,
             layout.searchField.y + 8.0F,
             selectionWidth,
             layout.searchField.height - 16.0F},
            palette.selection, 5.0F);
      }
    }
    if ((view == ViewMode::packages || view == ViewMode::installed ||
         view == ViewMode::updates) &&
        settings.animations) {
      for (const DisappearingGlyph& glyph : disappearingGlyphs) {
        const float progress = glyphTransition(glyph.started);
        if (progress >= 1.0F) {
          continue;
        }
        const float x = layout.queryTextX + glyph.xOffset;
        const float glyphWidth = renderer.measureText(glyph.text);
        if (x + glyphWidth < layout.queryTextX ||
            x > layout.queryTextX + availableTextWidth) {
          continue;
        }
        const float drop = 20.0F * progress * progress;
        text.push_back(
            {glyph.text, x, layout.queryTextBaseline + drop,
             palette.text, glyph.initialOpacity * (1.0F - progress)});
      }
    }
    if (query.empty()) {
      float glyphX = layout.queryTextX;
      for (const AnimatedGlyph& glyph : queryGlyphs) {
        const float glyphWidth = renderer.measureText(glyph.text);
        const float progress =
            settings.animations && glyph.entering
                ? glyphTransition(glyph.started)
                : 1.0F;
        if (glyphX + glyphWidth <= layout.queryTextX + availableTextWidth) {
          text.push_back(
              {glyph.text, glyphX + 8.0F * (1.0F - progress),
               layout.queryTextBaseline + 2.0F * (1.0F - progress),
               palette.secondaryText, progress});
        }
        glyphX += glyphWidth;
      }
    } else {
      std::size_t bytePosition = 0;
      for (const AnimatedGlyph& glyph : queryGlyphs) {
        const std::size_t next = nextCodepointPosition(query, bytePosition);
        if (bytePosition >= viewStart && next <= viewEnd) {
          const float x =
              layout.queryTextX +
              renderer.measureText(std::string_view(query).substr(
                  viewStart, bytePosition - viewStart));
          const float progress =
              settings.animations && glyph.entering
                  ? glyphTransition(glyph.started)
                  : 1.0F;
          text.push_back({glyph.text, x + 8.0F * (1.0F - progress),
                          layout.queryTextBaseline + 2.0F * (1.0F - progress),
                          palette.text, progress});
        }
        bytePosition = next;
      }
    }
    const auto animationElapsed = std::chrono::duration<float>(
        std::chrono::steady_clock::now() - animationEpoch);
    const bool caretRecentlyActive =
        std::chrono::steady_clock::now() - lastCaretActivity <
        std::chrono::milliseconds(650);
    if (searchFocused &&
        (!settings.animations || caretRecentlyActive ||
         std::fmod(animationElapsed.count(), 1.0F) < 0.55F)) {
      const std::size_t cursorInView =
          std::clamp(queryCursor, viewStart, viewEnd) - viewStart;
      const float caretX = layout.queryTextX +
                           renderer.measureText(std::string_view(query).substr(
                               viewStart, cursorInView));
      rectangles.push_back(
          {caretX,
           layout.searchField.y + 10.0F, 2.0F,
           std::max(1.0F, layout.searchField.height - 20.0F),
           palette.primary});
    }

    const bool showActionBar = actionTask.valid() && activeActionPackage.empty();
    if (searchTask.valid() || showActionBar) {
      addRoundedRect(rectangles, layout.progressTrack, palette.outline, 3.0F);
      const float progress =
          std::clamp(searchTask.valid()
                         ? searchProgress.load(std::memory_order_relaxed)
                         : actionProgress.load(std::memory_order_relaxed),
                     0.0F, 1.0F);
      addRoundedRect(rectangles,
                     {layout.progressTrack.x, layout.progressTrack.y,
                      layout.progressTrack.width * progress,
                      layout.progressTrack.height},
                     palette.primary, 3.0F);
    }

    const bool systemUpdatingRows =
        systemUpdateRows && updateTask && !cacheClearTask &&
        actionTask.valid() && activeActionPackage.empty() &&
        view == ViewMode::updates && !packages.empty();
    // The global tracker reserves the first ~12% for metadata refresh and
    // stops at ~99% until the transaction finishes, so map its transaction
    // span onto the visible rows.
    const float systemUpdateProgress = std::clamp(
        (std::clamp(actionProgress.load(std::memory_order_relaxed), 0.0F,
                    1.0F) -
         0.12F) /
            0.86F,
        0.0F, 1.0F);
    const std::size_t first =
        std::min(static_cast<std::size_t>(std::floor(scrollPosition)), packages.size());
    const float fractionalScroll =
        scrollPosition - std::floor(scrollPosition);
    const std::size_t count = std::min(
        packages.size() - first,
        static_cast<std::size_t>(layout.drawableRows + (fractionalScroll > 0.0F ? 1 : 0)));
    for (std::size_t row = 0; row < count; ++row) {
      const pm::Package& package = packages[first + row];
      const std::size_t rectangleStart = packageRectangles.size();
      const std::size_t textStart = packageText.size();
      const std::size_t imageStart = packageImages.size();
      const float rowY = layout.firstRowY +
                         (static_cast<float>(row) - fractionalScroll) * layout.rowHeight;
      const float rowHeight = layout.rowHeight - 5.0F;
      const Bounds rowBounds{
          layout.horizontalMargin + 8.0F, rowY,
          std::max(0.0F, static_cast<float>(width) -
                             layout.horizontalMargin * 2.0F - 16.0F),
          rowHeight};
      addRoundedRect(packageRectangles,
                     {rowBounds.x, rowBounds.y + 2.0F,
                      rowBounds.width, rowBounds.height},
                     {0.0F, 0.0F, 0.0F}, 16.0F,
                     themeIsLight() ? 0.08F : 0.22F);
      addRoundedRect(packageRectangles, rowBounds, palette.elevated, 16.0F);
      const std::string appIcon = applicationIcons.resolve(package);
      const float rowIconSize = std::clamp(
          std::min(rowHeight - 14.0F, 42.0F * settings.iconScale),
          20.0F, 44.0F);
      const float rowIconX = layout.rowContentX;
      const float rowIconY = rowY + (rowHeight - rowIconSize) * 0.5F;
      addRoundedRect(packageRectangles,
                     {rowIconX, rowIconY, rowIconSize, rowIconSize},
                     palette.surface,
                     std::min(12.0F, rowIconSize * 0.28F));
      const float rowIconInset =
          appIcon.empty() ? rowIconSize * 0.22F : rowIconSize * 0.09F;
      if (!appIcon.empty()) {
        packageImages.push_back(
            {appIcon, rowIconX + rowIconInset, rowIconY + rowIconInset,
             rowIconSize - rowIconInset * 2.0F,
             rowIconSize - rowIconInset * 2.0F, 1.0F});
      } else {
        render::ImageItem fallback{
            iconPath("packages.svg"), rowIconX + rowIconInset,
            rowIconY + rowIconInset, rowIconSize - rowIconInset * 2.0F,
            rowIconSize - rowIconInset * 2.0F, 1.0F};
        fallback.tint = palette.secondaryText;
        fallback.themed = true;
        packageImages.push_back(std::move(fallback));
      }
      const float rowTextX = rowIconX + rowIconSize + 12.0F;
      const bool actionInProgress =
          actionTask.valid() && !cacheClearTask &&
          package.name == activeActionPackage;
      const float systemRowProgress =
          systemUpdatingRows
              ? std::clamp(
                    systemUpdateProgress *
                            static_cast<float>(packages.size()) -
                        static_cast<float>(first + row),
                    0.0F, 1.0F)
              : 0.0F;

      const Bounds helpButton{
          layout.helpButtonX,
          rowY + (layout.rowHeight - layout.helpButtonWidth) / 2.0F,
          layout.helpButtonWidth, layout.helpButtonWidth};
      const Bounds actionButton{
          layout.actionButtonX,
          rowY + (layout.rowHeight - layout.actionButtonHeight) / 2.0F,
          layout.actionButtonWidth, layout.actionButtonHeight};
      const bool installed = package.installed;
      drawButton(packageRectangles, packageText, packageImages, helpButton, "",
                 palette.elevated, palette.outline, palette.text, "help.svg",
                 "package-help:" + package.name);
      if (actionInProgress || systemUpdatingRows) {
        const float progress =
            actionInProgress ? std::clamp(
                actionProgress.load(std::memory_order_relaxed), 0.0F, 1.0F)
                             : systemRowProgress;
        const float radius = std::min(12.0F, actionButton.height * 0.5F);
        addRoundedRect(packageRectangles, actionButton, palette.outline, radius);
        addRoundedRect(packageRectangles,
                       {actionButton.x + 1.0F, actionButton.y + 1.0F,
                        std::max(0.0F, actionButton.width - 2.0F),
                        std::max(0.0F, actionButton.height - 2.0F)},
                       palette.primaryContainer,
                       std::max(1.0F, radius - 1.0F));
        if (progress > 0.0F) {
          const float fillWidth =
              std::max(2.0F, (actionButton.width - 2.0F) * progress);
          addRoundedRect(packageRectangles,
                         {actionButton.x + 1.0F, actionButton.y + 1.0F,
                          fillWidth,
                          std::max(0.0F, actionButton.height - 2.0F)},
                         palette.primary, std::max(1.0F, radius - 1.0F));
        }
        const std::string percent =
            std::to_string(static_cast<int>(std::round(progress * 100.0F))) + "%";
        const float percentWidth = renderer.measureText(percent);
        packageText.push_back(
            {percent,
             actionButton.x + (actionButton.width - percentWidth) * 0.5F,
             renderer.baselineForCenter(actionButton.y +
                                        actionButton.height * 0.5F),
             progress >= 0.5F ? palette.onPrimary : palette.text});
      } else {
        drawButton(packageRectangles, packageText, packageImages, actionButton,
                   view == ViewMode::updates
                       ? catalog.text("updates.packageAction")
                       : catalog.text(installed ? "package.remove"
                                                : "package.install"),
                   view == ViewMode::updates
                       ? palette.primaryContainer
                       : installed ? std::array<float, 3>{0.38F, 0.20F, 0.23F}
                                   : palette.primaryContainer,
                   view == ViewMode::updates
                       ? palette.primary
                       : installed ? std::array<float, 3>{0.64F, 0.33F, 0.38F}
                                   : palette.primary,
                   palette.text, {},
                   "package-action:" + package.name);
      }

      std::string packageLabel = package.name;
      const float textRight = layout.helpButtonX;
      const float packageTextWidth =
          std::max(0.0F, textRight - rowTextX - 12.0F);
      packageLabel = fitText(std::move(packageLabel), packageTextWidth);
      // Keep the ascent inside the row even with large fonts and the compact
      // list layout, where a fixed fraction of the row would clip the tops.
      const float nameBaseline =
          rowY + std::max(static_cast<float>(renderer.fontSize()) + 4.0F,
                          layout.rowHeight * 0.40F);
      packageText.push_back({std::move(packageLabel), rowTextX,
                             nameBaseline, palette.text});
      if (settings.showPackageDescriptions && !actionInProgress &&
          !package.description.empty() && width >= 600 &&
          rowHeight >= 54.0F &&
          rowHeight >= static_cast<float>(renderer.fontSize()) * 2.4F) {
        const float descriptionBaseline =
            rowY + std::min(layout.rowHeight * 0.78F,
                            layout.rowHeight -
                                static_cast<float>(renderer.fontSize()) * 0.55F);
        packageText.push_back(
            {fitText(package.description, packageTextWidth),
             rowTextX, descriptionBaseline, palette.secondaryText});
      }

      if (settings.animations && !packageListExiting) {
        const auto now = std::chrono::steady_clock::now();
        const float appearanceDuration =
            std::clamp(frameDeltaSeconds * 6.0F, 0.075F, 0.13F);
        const float appearanceStagger =
            std::clamp(frameDeltaSeconds * 0.5F, 0.004F, 0.012F);
        const auto [appearance, inserted] = packageAppearanceStarts.try_emplace(
            package.name,
            PackageAppearance{
                now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                          std::chrono::duration<float>(
                              static_cast<float>(row) * appearanceStagger)),
                appearanceDuration});
        static_cast<void>(inserted);
        const float elapsed =
            std::chrono::duration<float>(now - appearance->second.started).count();
        const float progress =
            std::clamp(elapsed / appearance->second.duration, 0.0F, 1.0F);
        const float eased = 1.0F - std::pow(1.0F - progress, 3.0F);
        const float offset = 12.0F * (1.0F - eased);
        for (std::size_t index = rectangleStart;
             index < packageRectangles.size(); ++index) {
          packageRectangles[index].y += offset;
          packageRectangles[index].opacity *= eased;
        }
        for (std::size_t index = textStart; index < packageText.size(); ++index) {
          packageText[index].baseline += offset;
          packageText[index].opacity *= eased;
        }
        for (std::size_t index = imageStart; index < packageImages.size(); ++index) {
          packageImages[index].y += offset;
          packageImages[index].opacity *= eased;
        }
      }
      if (packageListExiting) {
        const float offset = -8.0F * (1.0F - packageListTransition);
        for (std::size_t index = rectangleStart;
             index < packageRectangles.size(); ++index) {
          packageRectangles[index].y += offset;
          packageRectangles[index].opacity *= packageListTransition;
        }
        for (std::size_t index = textStart; index < packageText.size(); ++index) {
          packageText[index].baseline += offset;
          packageText[index].opacity *= packageListTransition;
        }
        for (std::size_t index = imageStart; index < packageImages.size(); ++index) {
          packageImages[index].y += offset;
          packageImages[index].opacity *= packageListTransition;
        }
      }
    }

    if (packages.empty() && !busy() &&
        (status == catalog.text("status.initial") ||
         status == catalog.text("status.noResults"))) {
      const bool noMatches = status == catalog.text("status.noResults");
      const float centerX = static_cast<float>(width) * 0.5F;
      const float centerY =
          layout.firstRowY +
          (layout.resultsPanel.y + layout.resultsPanel.height - layout.firstRowY) *
              0.5F;
      const Bounds iconSurface{centerX - 34.0F, centerY - 82.0F, 68.0F, 68.0F};
      addRoundedRect(packageRectangles, iconSurface, palette.elevated, 34.0F);
      const float emptyIconSize = std::min(54.0F, 32.0F * settings.iconScale);
      packageImages.push_back(
          {iconPath("search.svg"), centerX - emptyIconSize * 0.5F,
           centerY - 82.0F + (68.0F - emptyIconSize) * 0.5F,
           emptyIconSize, emptyIconSize, 0.82F, false, palette.primary, true});
      const std::string heading = fitText(
          catalog.text(noMatches ? "home.noPackages" : "home.emptyTitle"),
          layout.resultsPanel.width - 48.0F);
      const std::string detail = fitText(
          catalog.text(noMatches ? "home.tryAnother" : "home.emptyPrompt"),
          layout.resultsPanel.width - 48.0F);
      const float headingBaseline =
          centerY + static_cast<float>(renderer.fontSize()) * 0.75F;
      const float detailBaseline =
          headingBaseline + static_cast<float>(renderer.fontSize()) * 1.55F;
      packageText.push_back(
          {heading, centerX - renderer.measureText(heading) * 0.5F,
           headingBaseline, palette.text});
      packageText.push_back(
          {detail, centerX - renderer.measureText(detail) * 0.5F,
           detailBaseline, palette.secondaryText});
    }

    Bounds scrollbar = scrollbarThumb(layout);
    if (scrollbar.height > 0.0F) {
      const bool hovered =
          draggingPackageScrollbar ||
          isHovered(scrollbarHoverBounds(layout));
      const float target = hovered ? 1.0F : 0.0F;
      const float blend = settings.animations
                              ? 1.0F - std::exp(-frameDeltaSeconds * 22.0F)
                              : 1.0F;
      packageScrollbarHover += (target - packageScrollbarHover) * blend;

      const float extraWidth = 4.0F * packageScrollbarHover;
      Bounds track = layout.packageScrollbarTrack;
      track.x -= extraWidth;
      track.width += extraWidth;
      scrollbar.x -= extraWidth;
      scrollbar.width += extraWidth;
      const float radius = track.width * 0.5F;
      addRoundedRect(packageRectangles, track, palette.outline, radius, 0.30F);
      addRoundedRect(packageRectangles, scrollbar, palette.primary, radius, 0.90F);
    } else {
      packageScrollbarHover = 0.0F;
    }

    if (packages.size() > count) {
      const std::string range = catalog.format(
          "home.range",
          {{"first", std::to_string(first + 1)},
           {"last", std::to_string(first + count)},
           {"total", std::to_string(packages.size())}});
      const float rangeBaseline =
          static_cast<float>(height) - layout.horizontalMargin * 0.5F;
      text.push_back({fitText(range, static_cast<float>(width) -
                                         layout.horizontalMargin * 2.0F - 16.0F),
                      layout.horizontalMargin + 16.0F,
                      rangeBaseline, palette.secondaryText});
    }

    applyVisualSettings(rectangles);
    applyVisualSettings(packageRectangles);
    renderer.draw(width, height, rectangles, text, images);
    renderer.drawClipped(
        width, height,
        {layout.resultsPanel.x, layout.firstRowY, layout.resultsPanel.width,
         std::max(0.0F, layout.resultsPanel.y + layout.resultsPanel.height -
                            layout.firstRowY)},
        packageRectangles, packageText, packageImages);
    if (packageInfoOpen || infoTransition > 0.005F) {
      hoverInputEnabled = true;
      drawPackageInfo(width, height, layout, palette);
    }
    if (updatesOpen) {
      hoverInputEnabled = true;
      drawUpdateDialog(width, height, layout, palette);
    }
    if (contextMenu.open || contextMenuTransition > 0.005F) {
      hoverInputEnabled = contextMenu.open;
      drawContextMenu(width, height, layout, palette);
    }
    if ((dropdownOpen || dropdownTransition > 0.005F) &&
        dropdownKind == DropdownKind::source && !settingsOpen) {
      hoverInputEnabled = dropdownOpen;
      std::vector<render::RectItem> sourceRects;
      std::vector<render::TextItem> sourceText;
      std::vector<render::ImageItem> sourceImages;
      drawDropdown(layout, sourceRects, sourceText, sourceImages, palette);
      drawSourceSubmenu(layout, sourceRects, sourceText, sourceImages, palette);
      applyVisualSettings(sourceRects);
      renderer.drawOverlay(width, height, sourceRects, sourceText, sourceImages);
    }
  }

  void draw(int width, int height) const {
    if (width <= 0 || height <= 0) {
      renderer.draw(width, height, {}, {});
      return;
    }

    const Layout layout = makeLayout(width, height, renderer, settings.compactList,
                                     view == ViewMode::updates, false);
    clampScroll(layout);
    cornerScale = std::clamp(static_cast<float>(height) / 560.0F, 0.35F, 1.0F);
    const Palette& palette = currentPalette();
    if (settingsOpen || settingsTransition > 0.005F) {
      drawMainScene(width, height, layout, palette);

      std::vector<render::RectItem> rectangles;
      std::vector<render::TextItem> text;
      std::vector<render::ImageItem> images;
      std::vector<render::RectItem> dropdownRectangles;
      std::vector<render::TextItem> dropdownText;
      std::vector<render::ImageItem> dropdownImages;
      addRoundedRect(rectangles,
                     {0.0F, 0.0F, static_cast<float>(width),
                      static_cast<float>(height)},
                     {0.035F, 0.035F, 0.055F}, 0.0F,
                     0.52F * settingsTransition);
      hoverInputEnabled = settingsOpen && !cacheConfirmOpen;
      if (hoverInputEnabled && dropdownOpen) {
        const DropdownGeometry geometry = dropdownGeometry(layout);
        if (contains(geometry.panel, cursorX, cursorY)) {
          hoverInputEnabled = false;
        }
      }
      drawSettings(layout, rectangles, text, images, palette);
      hoverInputEnabled = settingsOpen && dropdownOpen;
      drawDropdown(layout, dropdownRectangles, dropdownText,
                   dropdownImages, palette);
      for (std::size_t index = 1; index < rectangles.size(); ++index) {
        rectangles[index].opacity *= settingsTransition;
      }
      for (render::TextItem& item : text) {
        item.opacity *= settingsTransition;
      }
      for (render::ImageItem& item : images) {
        item.opacity *= settingsTransition;
      }
      applyVisualSettings(rectangles);
      applyVisualSettings(dropdownRectangles);
      renderer.drawOverlay(width, height, rectangles, text, images);
      for (render::RectItem& item : dropdownRectangles) {
        item.opacity *= settingsTransition;
      }
      for (render::TextItem& item : dropdownText) {
        item.opacity *= settingsTransition;
      }
      for (render::ImageItem& item : dropdownImages) {
        item.opacity *= settingsTransition;
      }
      renderer.drawOverlay(width, height, dropdownRectangles, dropdownText,
                           dropdownImages);
      if (cacheConfirmOpen) {
        hoverInputEnabled = true;
        drawCacheConfirmation(width, height, layout, palette);
      }
      drawSparkParticles(width, height);
      return;
    }

    drawMainScene(width, height, layout, palette);
    drawSparkParticles(width, height);
  }

};

PackageView::PackageView(core::Window& window, render::Renderer& renderer,
                         pm::Manager packageManager, bool flatpakAvailable,
                         bool aurAvailable)
    : impl_(std::make_unique<Impl>(window, renderer, packageManager,
                                   flatpakAvailable, aurAvailable)) {}

PackageView::~PackageView() = default;

void PackageView::update(int framebufferWidth, int framebufferHeight) {
  impl_->update(framebufferWidth, framebufferHeight);
}

void PackageView::draw(int width, int height) const {
  impl_->draw(width, height);
}

}  // namespace ui
