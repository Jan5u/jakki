#include "config.hpp"
#include "log.hpp"

Config::Config() {
    std::filesystem::path configDir;
    
#ifdef _WIN32
    const char *appData = std::getenv("APPDATA");
    if (appData && appData[0] != '\0') {
        configDir = std::filesystem::path(appData) / "jakki";
    } else {
        logError("APPDATA environment variable not set");
        return;
    }
#else
    const char *xdgConfigHome = std::getenv("XDG_CONFIG_HOME");
    if (xdgConfigHome && xdgConfigHome[0] != '\0') {
        configDir = std::filesystem::path(xdgConfigHome) / "jakki";
    } else {
        const char *home = std::getenv("HOME");
        if (!home) {
            logError("HOME environment variable not set");
            return;
        }
        configDir = std::filesystem::path(home) / ".config" / "jakki";
    }
#endif
    
    std::filesystem::create_directories(configDir);

    configPath = configDir / "config.ini";

    if (!std::filesystem::exists(configPath)) {
        createDefaultConfig();
    }

    load();
}

void Config::load() {
    if (!std::filesystem::exists(configPath)) {
        logInfo("Config file not found: {}", configPath.string());
        return;
    }

    std::ifstream file(configPath);
    if (!file.is_open()) {
        logError("Failed to open config file: {}", configPath.string());
        return;
    }

    std::string line;
    std::string currentSection;

    while (std::getline(file, line)) {
        line = trim(line);

        // Skip empty lines and comments
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }

        // Parse section [SectionName]
        if (line[0] == '[' && line.back() == ']') {
            currentSection = line.substr(1, line.length() - 2);
            currentSection = trim(currentSection);
            continue;
        }

        // Parse key=value
        size_t equalPos = line.find('=');
        if (equalPos != std::string::npos) {
            std::string key = trim(line.substr(0, equalPos));
            std::string value = trim(line.substr(equalPos + 1));

            if (!currentSection.empty() && !key.empty()) {
                data[currentSection][key] = value;
            }
        }
    }

    logInfo("Config loaded from: {}", configPath.string());
}

void Config::save() {
    std::ofstream file(configPath);
    if (!file.is_open()) {
        logError("Failed to save config file: {}", configPath.string());
        return;
    }

    for (const auto &section : data) {
        file << "[" << section.first << "]\n";
        for (const auto &keyValue : section.second) {
            file << keyValue.first << "=" << keyValue.second << "\n";
        }
        file << "\n";
    }

    file.close();

    logInfo("Config saved to: {}", configPath.string());
}

std::string Config::getInputDevice() const {
    auto sectionIt = data.find("Audio");
    if (sectionIt == data.end()) {
        return "";
    }

    auto keyIt = sectionIt->second.find("InputDevice");
    if (keyIt == sectionIt->second.end()) {
        return "";
    }

    return keyIt->second;
}

std::string Config::getOutputDevice() const {
    auto sectionIt = data.find("Audio");
    if (sectionIt == data.end()) {
        return "";
    }

    auto keyIt = sectionIt->second.find("OutputDevice");
    if (keyIt == sectionIt->second.end()) {
        return "";
    }

    return keyIt->second;
}

void Config::setInputDevice(const std::string &deviceId) {
    data["Audio"]["InputDevice"] = deviceId;
    save();
    logInfo("Input device set to: {}", deviceId);
}

void Config::setOutputDevice(const std::string &deviceId) {
    data["Audio"]["OutputDevice"] = deviceId;
    save();
    logInfo("Output device set to: {}", deviceId);
}

std::string Config::getTheme() const {
    auto sectionIt = data.find("Appearance");
    if (sectionIt == data.end()) {
        return "auto";
    }

    auto keyIt = sectionIt->second.find("Theme");
    if (keyIt == sectionIt->second.end()) {
        return "auto";
    }

    return keyIt->second;
}

void Config::setTheme(const std::string &theme) {
    data["Appearance"]["Theme"] = theme;
    save();
    logInfo("Theme set to: {}", theme);
}

std::string Config::getFontPath() const {
    auto sectionIt = data.find("Appearance");
    if (sectionIt == data.end()) {
        return "";
    }

    auto keyIt = sectionIt->second.find("FontPath");
    if (keyIt == sectionIt->second.end()) {
        return "";
    }

    return keyIt->second;
}

void Config::setFontPath(const std::string &fontPath) {
    data["Appearance"]["FontPath"] = fontPath;
    save();
    logInfo("Font set to: {}", fontPath);
}

float Config::getVoiceGateThreshold() const {
    auto sectionIt = data.find("Audio");
    if (sectionIt == data.end()) return -40.0f;
    auto keyIt = sectionIt->second.find("VoiceGateThreshold");
    if (keyIt == sectionIt->second.end()) return -40.0f;
    try {
        return std::stof(keyIt->second);
    } catch (...) {
        return -40.0f;
    }
}

void Config::setVoiceGateThreshold(float thresholdDb) {
    data["Audio"]["VoiceGateThreshold"] = std::to_string(thresholdDb);
    save();
}

bool Config::getVoiceGateEnabled() const {
    auto sectionIt = data.find("Audio");
    if (sectionIt == data.end()) return true;
    auto keyIt = sectionIt->second.find("VoiceGateEnabled");
    if (keyIt == sectionIt->second.end()) return true;
    return keyIt->second == "1" || keyIt->second == "true";
}

void Config::setVoiceGateEnabled(bool enabled) {
    data["Audio"]["VoiceGateEnabled"] = enabled ? "1" : "0";
    save();
}

static float readVolume(const std::map<std::string, std::map<std::string, std::string>> &data, const char *key) {
    auto sectionIt = data.find("Audio");
    if (sectionIt == data.end())
        return 1.0f;
    auto keyIt = sectionIt->second.find(key);
    if (keyIt == sectionIt->second.end())
        return 1.0f;
    try {
        return std::stof(keyIt->second);
    } catch (...) {
        return 1.0f;
    }
}

float Config::getInputVolume() const { return readVolume(data, "InputVolume"); }

void Config::setInputVolume(float volume) {
    data["Audio"]["InputVolume"] = std::to_string(volume);
    save();
}

float Config::getOutputVolume() const { return readVolume(data, "OutputVolume"); }

void Config::setOutputVolume(float volume) {
    data["Audio"]["OutputVolume"] = std::to_string(volume);
    save();
}

static std::string join(const std::vector<std::string>& vec, const char* delim = ",") {
    std::ostringstream oss;
    for (size_t i = 0; i < vec.size(); ++i) {
        if (i != 0) oss << delim;
        oss << vec[i];
    }
    return oss.str();
}

static std::vector<std::string> split(const std::string& s, char delim = ',') {
    std::vector<std::string> elems;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, delim)) {
        if (!item.empty()) elems.push_back(item);
    }
    return elems;
}

void Config::setSupportedNVIDIAEncoders(const std::vector<std::string>& encoders) {
    data["Encoders"]["NVIDIA"] = join(encoders);
    save();
}

void Config::setSupportedAMDEncoders(const std::vector<std::string>& encoders) {
    data["Encoders"]["AMD"] = join(encoders);
    save();
}

void Config::setSupportedVulkanEncoders(const std::vector<std::string>& encoders) {
    data["Encoders"]["Vulkan"] = join(encoders);
    save();
}

std::vector<std::string> Config::getSupportedNVIDIAEncoders() const {
    auto sectionIt = data.find("Encoders");
    if (sectionIt == data.end()) return {};
    auto keyIt = sectionIt->second.find("NVIDIA");
    if (keyIt == sectionIt->second.end()) return {};
    return split(keyIt->second);
}

std::vector<std::string> Config::getSupportedAMDEncoders() const {
    auto sectionIt = data.find("Encoders");
    if (sectionIt == data.end()) return {};
    auto keyIt = sectionIt->second.find("AMD");
    if (keyIt == sectionIt->second.end()) return {};
    return split(keyIt->second);
}

std::vector<std::string> Config::getSupportedVulkanEncoders() const {
    auto sectionIt = data.find("Encoders");
    if (sectionIt == data.end()) return {};
    auto keyIt = sectionIt->second.find("Vulkan");
    if (keyIt == sectionIt->second.end()) return {};
    return split(keyIt->second);
}

std::string Config::getPreferredDecoder() const {
    auto sectionIt = data.find("Decoder");
    if (sectionIt == data.end()) {
        return "auto";
    }
    auto keyIt = sectionIt->second.find("Preferred");
    if (keyIt == sectionIt->second.end()) {
        return "auto";
    }
    return keyIt->second;
}

void Config::setPreferredDecoder(const std::string &decoder) {
    data["Decoder"]["Preferred"] = decoder;
    save();
}

void Config::createDefaultConfig() {
    std::ofstream file(configPath);
    if (!file.is_open()) {
        logError("Failed to create config file: {}", configPath.string());
        return;
    }

    file << "[Audio]\n";
    file << "InputDevice=\n";
    file << "OutputDevice=\n";
    file << "\n";
    file << "[Appearance]\n";
    file << "Theme=auto\n";
    file << "FontPath=\n";
    file << "\n";
    file << "[Decoder]\n";
    file << "Preferred=auto\n";
    file << "\n";

    file.close();

    logInfo("Created default config file: {}", configPath.string());
}

std::string Config::trim(const std::string &str) const {
    size_t first = str.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }

    size_t last = str.find_last_not_of(" \t\r\n");
    return str.substr(first, last - first + 1);
}