#include "i18n.h"

#include <fstream>
#include <nlohmann/json.hpp>
#include <unordered_map>

#include "logger.h"

namespace i18n {
namespace {
std::unordered_map<std::string, std::string> g_translations;  // English -> current language
std::unordered_map<std::string, std::string> g_results; // full input (with ID suffix) -> output
}  // namespace

void SetLanguage(const std::string& code) {
  g_translations.clear();
  g_results.clear();
  if (code.empty() || code == "en") {
    return;
  }
  const std::string file = "assets/locales/" + code + ".json";
  std::ifstream in(file);
  if (!in) {
    app_log::warn("No UI translation " + file + ": the interface stays in English");
    return;
  }
  try {
    const auto json = nlohmann::json::parse(in);
    for (const auto& [english, translated] : json.items()) {
      if (translated.is_string() && !translated.get<std::string>().empty()) {
        g_translations[english] = translated;
      }
    }
    app_log::info("UI language " + code + ": " + std::to_string(g_translations.size()) + " strings");
  } catch (const std::exception& e) {
    app_log::error("UI translation " + file + " is invalid: " + e.what());
    g_translations.clear();
  }
}

const char* Translate(const char* english) {
  if (!english) {
    return "";
  }
  if (g_translations.empty()) {
    return english;
  }
  if (auto it = g_results.find(english); it != g_results.end()) {
    return it->second.c_str();
  }

  // "Label##id": translate the label, keep the ID
  const std::string input = english;
  const size_t idAt = input.find("##");
  const std::string label = input.substr(0, idAt);
  std::string out = label;
  if (auto it = g_translations.find(label); it != g_translations.end()) {
    out = it->second;
  }
  if (idAt != std::string::npos) {
    out += input.substr(idAt);
  }
  return g_results.emplace(input, std::move(out)).first->second.c_str();
}
}  // namespace i18n
