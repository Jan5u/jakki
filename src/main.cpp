#include <algorithm>
#include <cmath>
#include <format>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3_image/SDL_image.h>
#include <SDL3_ttf/SDL_ttf.h>

#define SDL_MAIN_USE_CALLBACKS
#include <SDL3/SDL_main.h>

#include "audio.hpp"
#include "auth.hpp"
#include "config.hpp"
#include "gui.hpp"
#include "network.hpp"
#include "video/capture/capture.hpp"
#ifdef _WIN32
#include "video/capture/capture_windows.hpp"
#else
#include "video/capture/capture_linux.hpp"
#endif
#include "video/video.hpp"

static int selectedChannel = -1;
static int selectedUser = -1;

enum class ThemeMode {
    Light = 0,
    Dark = 1,
    Auto = 2,
};

struct App {
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    SDL_Tray *tray = nullptr;
    std::string connect_address = "127.0.0.1";
    std::string connect_port = "7777";
    Network network;
    Auth auth;
    GUI gui;
    Config config;
    Audio audio{network, config};
    Video video;
    std::unique_ptr<Capture> screenshareCapture;
    std::string username = "jansu";
    bool needsRedraw = false;
    bool uiDirty = true;
    bool audioVolumeDirty = false;
    bool voiceGateDirty = false;
    Uint32 redrawEventType = 0;
    int popupStackSize = 0;
    ThemeMode themeMode = ThemeMode::Auto;
    bool darkTheme = true;
    SDL_Color windowBackground{24, 24, 28, 255};
    UIContext ui;
    Button settingsButton;
    Dialog settingsDialog;
    Button connectButton;
    ConnectDialog connectDialog;
    Button screenshareButton;
    ScreenshareDialog screenshareDialog;
    ChatPanel chat;
    SDL_FRect contentRect{};
    bool viewingScreenshare = false;
    bool screenshareControlsVisible = false;
    float controlsAlpha = 0.0f;
    Uint64 controlsLastInputTicks = 0;
    Uint64 controlsLastUpdateTicks = 0;
    float controlsLastMouseX = -1.0f;
    float controlsLastMouseY = -1.0f;
    std::string screenshareUser;
    Button fullscreenButton;
    SDL_Texture *uiTexture = nullptr;
    SDL_Surface *dialogSurface = nullptr;
    SDL_Texture *dialogTexture = nullptr;
    SDL_Surface *connectSurface = nullptr;
    SDL_Texture *connectTexture = nullptr;
    SDL_Surface *shareSurface = nullptr;
    SDL_Texture *shareTexture = nullptr;
    SDL_Texture *videoTarget = nullptr;
    int videoTargetWidth = 0;
    int videoTargetHeight = 0;
    SDL_Surface *chatSurface = nullptr;
    SDL_Texture *chatTexture = nullptr;
    SDL_Surface *controlsSurface = nullptr;
    SDL_Texture *controlsTexture = nullptr;
    TTF_Font *nerdFont = nullptr;
    std::string uiFontPath;
    float scale = 1.0f;
};

static const std::filesystem::path &assetRoot() {
    static const std::filesystem::path root = [] {
        std::filesystem::path base;
        if (const char *basePath = SDL_GetBasePath()) {
            base = std::filesystem::path(reinterpret_cast<const char8_t *>(basePath));
        }
        if (base.empty()) {
            base = std::filesystem::current_path();
        }

        for (std::filesystem::path dir = base;;) {
            if (std::filesystem::exists(dir / "ui" / "fonts") || std::filesystem::exists(dir / "ui" / "images")) {
                return dir;
            }
            const std::filesystem::path parent = dir.parent_path();
            if (parent.empty() || parent == dir) {
                break;
            }
            dir = parent;
        }

        return std::filesystem::current_path();
    }();
    return root;
}

static std::string assetPath(const std::string &relative) {
    return (assetRoot() / relative).string();
}

static std::filesystem::path bundledNerdFontPath() {
    return assetRoot() / "ui" / "fonts" / "OpenMonoNerd-Regular.ttf";
}

static constexpr const char *kFullscreenGlyph = "\xEF\x81\xA5";    // nf-fa-expand
static constexpr const char *kRestoreGlyph = "\xEF\x81\xA6";       // nf-fa-compress
static constexpr const char *kSettingsGlyph = "\xEF\x80\x93";      // nf-fa-gear
static constexpr const char *kMonitorGlyph = "\xF3\xB0\x8D\xB9";   // nf-md-monitor (U+F0379)
static constexpr const char *kAppearanceGlyph = "\xEF\x80\xBE";    // nf-fa-picture-o
static constexpr const char *kAudioGlyph = "\xEF\x80\xA5";         // nf-fa-headphones
static constexpr const char *kCaretDownGlyph = "\xEF\x83\x97";     // nf-fa-caret-down

static constexpr Uint64 kControlsIdleMs = 1800;
static constexpr float kControlsFadeSeconds = 0.18f;

static void updateScreenshareControls(App *app) {
    const Uint64 now = SDL_GetTicks();

    if (!app->viewingScreenshare) {
        app->screenshareControlsVisible = false;
        app->controlsAlpha = 0.0f;
        app->fullscreenButton.hovered = false;
        app->fullscreenButton.held = false;
        app->controlsLastInputTicks = 0;
        app->controlsLastUpdateTicks = now;
        app->controlsLastMouseX = -1.0f;
        app->controlsLastMouseY = -1.0f;
        return;
    }

    float mouseX = 0.0f, mouseY = 0.0f;
    SDL_GetMouseState(&mouseX, &mouseY);
    const SDL_FPoint point{mouseX, mouseY};
    const bool inside = SDL_PointInRectFloat(&point, &app->contentRect);
    const bool mouseMoved = mouseX != app->controlsLastMouseX || mouseY != app->controlsLastMouseY;

    if (inside && (mouseMoved || app->controlsLastInputTicks == 0)) {
        app->controlsLastInputTicks = now;
    }
    app->controlsLastMouseX = mouseX;
    app->controlsLastMouseY = mouseY;

    const bool idle = now - app->controlsLastInputTicks >= kControlsIdleMs;
    app->screenshareControlsVisible = inside && !idle;

    const float target = app->screenshareControlsVisible ? 1.0f : 0.0f;
    const float dt = app->controlsLastUpdateTicks == 0 ? 0.0f : (float)(now - app->controlsLastUpdateTicks) / 1000.0f;
    app->controlsLastUpdateTicks = now;
    if (app->controlsAlpha < target) {
        app->controlsAlpha = std::min(target, app->controlsAlpha + dt / kControlsFadeSeconds);
    } else if (app->controlsAlpha > target) {
        app->controlsAlpha = std::max(target, app->controlsAlpha - dt / kControlsFadeSeconds);
    }
}

static void toggleFullscreen(App *app) {
    const bool fullscreen = (SDL_GetWindowFlags(app->window) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!SDL_SetWindowFullscreen(app->window, !fullscreen)) {
        SDL_Log("Failed to toggle fullscreen: %s", SDL_GetError());
        return;
    }
    app->fullscreenButton.iconGlyph = fullscreen ? kFullscreenGlyph : kRestoreGlyph;
    app->screenshareControlsVisible = true;
    app->controlsLastInputTicks = SDL_GetTicks();
    app->needsRedraw = true;
    app->uiDirty = true;
}

static void requestRedraw(App *app) {
    app->needsRedraw = true;
    app->uiDirty = true;
    if (app->redrawEventType == 0) {
        return;
    }
    SDL_Event event;
    SDL_zero(event);
    event.type = app->redrawEventType;
    SDL_PushEvent(&event);
}

static void showWindowFromTray(void *userdata, SDL_TrayEntry *) {
    auto app = static_cast<App *>(userdata);
    if (SDL_GetWindowFlags(app->window) & SDL_WINDOW_MINIMIZED) {
        SDL_RestoreWindow(app->window);
    }
    SDL_ShowWindow(app->window);
    SDL_RaiseWindow(app->window);
    requestRedraw(app);
}

static void hideWindowToTray(App *app) {
    if (SDL_GetWindowFlags(app->window) & SDL_WINDOW_FULLSCREEN) {
        SDL_SetWindowFullscreen(app->window, false);
    }
    SDL_StopTextInput(app->window);
    TextInput::resetCursor();
    app->chat.input.focused = false;
    app->chat.input.selecting = false;
    app->chat.input.hovered = false;
    SDL_HideWindow(app->window);
}

static void quitFromTray(void *, SDL_TrayEntry *) {
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&event);
}

static void createTray(App *app) {
    SDL_Surface *icon = IMG_Load(assetPath("ui/images/icon-32.png").c_str());
    app->tray = SDL_CreateTray(icon, "Jakki");
    SDL_DestroySurface(icon);
    if (!app->tray) {
        SDL_Log("Failed to create system tray icon: %s", SDL_GetError());
        return;
    }

    SDL_TrayMenu *menu = SDL_CreateTrayMenu(app->tray);
    if (!menu) {
        SDL_Log("Failed to create system tray menu: %s", SDL_GetError());
        SDL_DestroyTray(app->tray);
        app->tray = nullptr;
        return;
    }

    SDL_TrayEntry *showEntry = SDL_InsertTrayEntryAt(menu, -1, "Show Jakki", SDL_TRAYENTRY_BUTTON);
    if (showEntry) {
        SDL_SetTrayEntryCallback(showEntry, showWindowFromTray, app);
    }
    SDL_InsertTrayEntryAt(menu, -1, nullptr, 0);
    SDL_TrayEntry *quitEntry = SDL_InsertTrayEntryAt(menu, -1, "Quit", SDL_TRAYENTRY_BUTTON);
    if (quitEntry) {
        SDL_SetTrayEntryCallback(quitEntry, quitFromTray, nullptr);
    }
}

static std::filesystem::path defaultFontPath() {
#ifdef _WIN32
    std::filesystem::path fontsDir;
    if (const char *windir = std::getenv("WINDIR")) {
        fontsDir = std::filesystem::path(reinterpret_cast<const char8_t *>(windir)) / "Fonts";
    } else {
        fontsDir = "C:/Windows/Fonts";
    }

    for (const char *name : {"segoeui.ttf", "arial.ttf", "tahoma.ttf"}) {
        const std::filesystem::path path = fontsDir / name;
        if (std::filesystem::exists(path)) {
            return path;
        }
    }

    return fontsDir / "segoeui.ttf";
#else
    return "/usr/share/fonts/TTF/DejaVuSans.ttf";
#endif
}

static bool loadUiFont(App *app, const std::string &path) {
    TTF_Font *font = TTF_OpenFont(path.c_str(), 16.0f * app->scale);
    if (!font) {
        SDL_Log("Failed to open UI font %s: %s", path.c_str(), SDL_GetError());
        return false;
    }

    if (app->ui.font) {
        TTF_CloseFont(app->ui.font);
    }
    app->ui.font = font;
    app->chat.input.font = font;
    app->connectDialog.address.font = font;
    app->connectDialog.username.font = font;
    return true;
}

static std::string toLowerString(std::string value) {
    for (char &c : value) {
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
    }
    return value;
}

static std::vector<std::filesystem::path> fontDirectories() {
    std::vector<std::filesystem::path> dirs;
#ifdef _WIN32
    if (const char *windir = std::getenv("WINDIR")) {
        dirs.emplace_back(std::filesystem::path(reinterpret_cast<const char8_t *>(windir)) / "Fonts");
    } else {
        dirs.emplace_back("C:/Windows/Fonts");
    }
    if (const char *localAppData = std::getenv("LOCALAPPDATA")) {
        dirs.emplace_back(std::filesystem::path(reinterpret_cast<const char8_t *>(localAppData)) / "Microsoft" / "Windows" / "Fonts");
    }
#elif defined(__APPLE__)
    dirs.emplace_back("/System/Library/Fonts");
    dirs.emplace_back("/System/Library/Fonts/Supplemental");
    dirs.emplace_back("/Library/Fonts");
    if (const char *home = std::getenv("HOME")) {
        dirs.emplace_back(std::filesystem::path(reinterpret_cast<const char8_t *>(home)) / "Library" / "Fonts");
    }
#else
    if (const char *xdgDataHome = std::getenv("XDG_DATA_HOME")) {
        dirs.emplace_back(std::filesystem::path(reinterpret_cast<const char8_t *>(xdgDataHome)) / "fonts");
    }
    if (const char *home = std::getenv("HOME")) {
        dirs.emplace_back(std::filesystem::path(reinterpret_cast<const char8_t *>(home)) / ".local" / "share" / "fonts");
        dirs.emplace_back(std::filesystem::path(reinterpret_cast<const char8_t *>(home)) / ".fonts");
    }
    dirs.emplace_back("/usr/share/fonts");
    dirs.emplace_back("/usr/local/share/fonts");
#endif
    return dirs;
}

struct FontEntry {
    std::string label;
    std::string path;
};

static bool samePath(const std::string &first, const std::string &second) {
    std::error_code firstError;
    std::error_code secondError;
    const auto firstPath = std::filesystem::weakly_canonical(first, firstError);
    const auto secondPath = std::filesystem::weakly_canonical(second, secondError);
    return (firstError ? first : firstPath.string()) == (secondError ? second : secondPath.string());
}

static std::vector<FontEntry> discoverFonts() {
    std::vector<FontEntry> entries;
    std::set<std::string> seenPaths;
    std::set<std::string> usedLabels;

    auto addFont = [&](const std::filesystem::path &path, const std::string &label) {
        std::error_code error;
        const auto canonical = std::filesystem::weakly_canonical(path, error);
        const std::string key = error ? path.string() : canonical.string();
        if (!seenPaths.insert(key).second) {
            return;
        }
        entries.push_back({label, path.string()});
        usedLabels.insert(label);
    };

    const std::filesystem::path bundled = bundledNerdFontPath();
    if (std::filesystem::exists(bundled)) {
        addFont(bundled, "OpenMono Nerd (Bundled)");
    }

    struct SystemFont {
        std::string label;
        std::filesystem::path path;
    };
    std::vector<SystemFont> systemFonts;

    for (const auto &dir : fontDirectories()) {
        std::error_code error;
        if (!std::filesystem::is_directory(dir, error)) {
            continue;
        }
        for (std::filesystem::recursive_directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, error), end;
             it != end; it.increment(error)) {
            if (error) {
                error.clear();
                continue;
            }
            std::error_code fileError;
            if (!it->is_regular_file(fileError)) {
                continue;
            }
            const std::string extension = toLowerString(it->path().extension().string());
            if (extension != ".ttf" && extension != ".otf" && extension != ".ttc" && extension != ".otc") {
                continue;
            }
            systemFonts.push_back({it->path().stem().string(), it->path()});
        }
    }

    std::sort(systemFonts.begin(), systemFonts.end(), [](const SystemFont &first, const SystemFont &second) {
        const std::string firstLabel = toLowerString(first.label);
        const std::string secondLabel = toLowerString(second.label);
        if (firstLabel != secondLabel) {
            return firstLabel < secondLabel;
        }
        return first.path.string() < second.path.string();
    });

    for (const auto &font : systemFonts) {
        std::string label = font.label;
        if (usedLabels.count(label)) {
            const std::string parent = font.path.parent_path().filename().string();
            label += parent.empty() ? " (System)" : " (" + parent + ")";
            int suffix = 2;
            while (usedLabels.count(label)) {
                label = font.label + " (" + (parent.empty() ? std::string("System") : parent) + " " + std::to_string(suffix++) + ")";
            }
        }
        addFont(font.path, label);
    }

    return entries;
}

static Dropdown *fontDropdown(App *app) {
    for (auto &section : app->settingsDialog.sections) {
        if (section.title == "Appearance" && !section.dropdowns.empty()) {
            return &section.dropdowns.front();
        }
    }
    return nullptr;
}

static void syncFontDropdown(App *app) {
    Dropdown *dropdown = fontDropdown(app);
    if (!dropdown) {
        return;
    }

    const std::string current = app->uiFontPath.empty() ? defaultFontPath().string() : app->uiFontPath;
    dropdown->selected = -1;
    for (int i = 0; i < (int)dropdown->values.size(); ++i) {
        if (samePath(dropdown->values[i], current)) {
            dropdown->selected = i;
            break;
        }
    }
    if (dropdown->selected < 0 && !dropdown->values.empty()) {
        dropdown->selected = 0;
    }
}

static void applySelectedFont(App *app, Dropdown &dropdown) {
    if (dropdown.selected < 0 || dropdown.selected >= (int)dropdown.values.size()) {
        return;
    }

    const std::string path = dropdown.values[dropdown.selected];
    if (!loadUiFont(app, path)) {
        syncFontDropdown(app);
        return;
    }

    app->uiFontPath = path;
    app->config.setFontPath(path);
    app->needsRedraw = true;
    app->uiDirty = true;
}

static DialogSection *audioSection(App *app) {
    for (auto &section : app->settingsDialog.sections) {
        if (section.title == "Audio" && section.dropdowns.size() >= 2) {
            return &section;
        }
    }
    return nullptr;
}

static constexpr int kPlaybackDropdown = 0;
static constexpr int kCaptureDropdown = 1;

static void fillAudioDeviceDropdown(Dropdown &dropdown, const std::vector<AudioDevice> &devices, const std::string &current) {
    const std::vector<std::string> previousItems = dropdown.items;
    dropdown.items = {"System default"};
    dropdown.values = {""};
    for (const auto &device : devices) {
        dropdown.items.push_back(device.name);
        dropdown.values.push_back(device.id);
    }
    dropdown.selected = 0;
    for (int i = 1; i < (int)dropdown.values.size(); ++i) {
        if (dropdown.values[i] == current) {
            dropdown.selected = i;
            break;
        }
    }
    if (dropdown.selected == 0 && !current.empty()) {
        dropdown.items.push_back(current + " (unavailable)");
        dropdown.values.push_back(current);
        dropdown.selected = (int)dropdown.values.size() - 1;
    }
    if (dropdown.items != previousItems) {
        dropdown.open = false;
        dropdown.draggingScrollbar = false;
        dropdown.hovered = -1;
        dropdown.scrollIndex = 0;
    }
}

static void refreshAudioDevices(App *app) {
    DialogSection *section = audioSection(app);
    if (!section) {
        return;
    }
    fillAudioDeviceDropdown(section->dropdowns[kPlaybackDropdown], app->audio.getOutputDevices(), app->config.getOutputDevice());
    fillAudioDeviceDropdown(section->dropdowns[kCaptureDropdown], app->audio.getInputDevices(), app->config.getInputDevice());
    app->settingsDialog.layout();
}

static constexpr int kOutputVolumeSlider = 0;
static constexpr int kInputVolumeSlider = 1;
static constexpr int kVoiceGateSlider = 2;
static constexpr int kVoiceGateToggle = 0;
static constexpr float kVoiceGateMinDb = -60.0f;
static constexpr float kVoiceGateMaxDb = 0.0f;
static float voiceGateDbToSlider(float db) { return std::clamp((db - kVoiceGateMinDb) / (kVoiceGateMaxDb - kVoiceGateMinDb), 0.0f, 1.0f); }
static float voiceGateSliderToDb(float value) { return kVoiceGateMinDb + value * (kVoiceGateMaxDb - kVoiceGateMinDb); }
static std::string voiceGateLabel(float db) { return std::format("Voice gate threshold  {} dB", (int)std::lround(db)); }

static std::string volumeLabel(const char *name, float value) { return std::format("{}  {}%", name, (int)std::lround(value * 100.0f)); }

static void syncAudioVolumeSliders(App *app) {
    DialogSection *section = audioSection(app);
    if (!section || section->sliders.size() < 2) {
        return;
    }
    Slider &output = section->sliders[kOutputVolumeSlider];
    Slider &input = section->sliders[kInputVolumeSlider];
    output.value = app->audio.getVolume(false);
    input.value = app->audio.getVolume(true);
    output.label = volumeLabel("Output volume", output.value);
    input.label = volumeLabel("Input volume", input.value);

    if (section->sliders.size() > kVoiceGateSlider) {
        Slider &gate = section->sliders[kVoiceGateSlider];
        gate.value = voiceGateDbToSlider(app->audio.getVoiceGateThreshold());
        gate.label = voiceGateLabel(app->audio.getVoiceGateThreshold());
    }
    if (section->optionRows.size() > kVoiceGateToggle) {
        section->optionRows[kVoiceGateToggle].selected = app->audio.isVoiceGateEnabled() ? 1 : 0;
    }
}

static void applyVoiceGateControls(App *app) {
    DialogSection *section = audioSection(app);
    if (!section || section->sliders.size() <= kVoiceGateSlider || section->optionRows.size() <= kVoiceGateToggle) {
        return;
    }

    const bool enabled = section->optionRows[kVoiceGateToggle].selected == 1;
    if (enabled != app->audio.isVoiceGateEnabled()) {
        app->audio.setVoiceGateEnabled(enabled);
        app->config.setVoiceGateEnabled(enabled);
    }

    Slider &gate = section->sliders[kVoiceGateSlider];
    if (gate.changed) {
        gate.changed = false;
        const float db = voiceGateSliderToDb(gate.value);
        app->audio.setVoiceGateThreshold(db);
        gate.label = voiceGateLabel(db);
        app->voiceGateDirty = true;
    }
    if (app->voiceGateDirty && !gate.dragging) {
        app->voiceGateDirty = false;
        app->config.setVoiceGateThreshold(app->audio.getVoiceGateThreshold());
    }
}

static void applyAudioVolumeSliders(App *app) {
    DialogSection *section = audioSection(app);
    if (!section || section->sliders.size() < 2) {
        return;
    }
    for (int index : {kOutputVolumeSlider, kInputVolumeSlider}) {
        Slider &slider = section->sliders[index];
        const bool isInput = index == kInputVolumeSlider;
        if (slider.changed) {
            slider.changed = false;
            app->audio.setVolume(isInput, slider.value);
            slider.label = volumeLabel(isInput ? "Input volume" : "Output volume", slider.value);
            app->audioVolumeDirty = true;
        }
    }
    if (app->audioVolumeDirty && !section->sliders[kOutputVolumeSlider].dragging && !section->sliders[kInputVolumeSlider].dragging) {
        app->audioVolumeDirty = false;
        app->config.setOutputVolume(app->audio.getVolume(false));
        app->config.setInputVolume(app->audio.getVolume(true));
    }
}

static void applyAudioDeviceSelection(App *app) {
    DialogSection *section = audioSection(app);
    if (!section) {
        return;
    }
    for (int index : {kPlaybackDropdown, kCaptureDropdown}) {
        Dropdown &dropdown = section->dropdowns[index];
        if (!dropdown.changed) {
            continue;
        }
        dropdown.changed = false;
        if (dropdown.selected < 0 || dropdown.selected >= (int)dropdown.values.size()) {
            continue;
        }
        const std::string &id = dropdown.values[dropdown.selected];
        if (index == kPlaybackDropdown) {
            app->audio.setOutputDevice(id);
        } else {
            app->audio.setInputDevice(id);
        }
    }
}

static ThemeMode themeModeFromString(const std::string &value) {
    std::string lower;
    lower.reserve(value.size());
    for (char c : value) {
        lower.push_back((c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c);
    }
    if (lower == "light") {
        return ThemeMode::Light;
    }
    if (lower == "dark") {
        return ThemeMode::Dark;
    }
    return ThemeMode::Auto;
}

static const char *themeModeToString(ThemeMode mode) {
    switch (mode) {
    case ThemeMode::Light:
        return "light";
    case ThemeMode::Dark:
        return "dark";
    case ThemeMode::Auto:
    default:
        return "auto";
    }
}

static bool resolveDarkTheme(ThemeMode mode) {
    if (mode == ThemeMode::Light) {
        return false;
    }
    if (mode == ThemeMode::Dark) {
        return true;
    }
    return SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT;
}

static SDL_Color themeColor(bool dark, SDL_Color darkColor, SDL_Color lightColor) { return dark ? darkColor : lightColor; }

static void applyTheme(App *app, bool dark) {
    app->darkTheme = dark;
    app->windowBackground = themeColor(dark, {24, 24, 28, 255}, {242, 242, 245, 255});

    auto &channelList = app->gui.channelList;
    channelList.background = themeColor(dark, {28, 28, 32, 255}, {232, 232, 236, 255});
    channelList.channelHoverColor = themeColor(dark, {52, 52, 60, 255}, {218, 220, 226, 255});
    channelList.channelSelectedColor = themeColor(dark, {64, 78, 110, 255}, {190, 208, 238, 255});
    channelList.userHoverColor = themeColor(dark, {60, 60, 68, 255}, {220, 222, 228, 255});
    channelList.userSelectedColor = themeColor(dark, {64, 78, 110, 255}, {190, 208, 238, 255});
    channelList.channelTextColor = themeColor(dark, {230, 230, 235, 255}, {40, 42, 48, 255});
    channelList.textChannelColor = themeColor(dark, {140, 150, 175, 255}, {110, 114, 126, 255});
    channelList.userNameColor = themeColor(dark, {205, 205, 212, 255}, {55, 58, 66, 255});
    channelList.avatarColor = themeColor(dark, {120, 122, 132, 255}, {170, 173, 182, 255});

    auto &chat = app->chat;
    chat.background = themeColor(dark, {38, 38, 43, 255}, {250, 250, 252, 255});
    chat.titleColor = themeColor(dark, {240, 240, 240, 255}, {32, 34, 40, 255});
    chat.senderColor = themeColor(dark, {110, 170, 240, 255}, {40, 100, 190, 255});
    chat.messageColor = themeColor(dark, {220, 220, 225, 255}, {50, 52, 60, 255});
    chat.separatorColor = themeColor(dark, {60, 60, 66, 255}, {222, 224, 230, 255});
    chat.emptyColor = themeColor(dark, {140, 140, 148, 255}, {130, 133, 142, 255});

    auto &dialog = app->settingsDialog;
    dialog.background = themeColor(dark, {45, 45, 50, 255}, {250, 250, 252, 255});
    dialog.titleColor = themeColor(dark, {240, 240, 240, 255}, {32, 34, 40, 255});
    dialog.sectionColor = themeColor(dark, {220, 220, 220, 255}, {55, 58, 66, 255});
    dialog.separatorColor = themeColor(dark, {70, 70, 76, 255}, {222, 224, 230, 255});
    dialog.navHoverColor = themeColor(dark, {65, 65, 72, 255}, {235, 236, 240, 255});
    dialog.navSelectedColor = themeColor(dark, {90, 130, 200, 255}, {190, 208, 238, 255});

    auto &connectDialog = app->connectDialog;
    connectDialog.background = themeColor(dark, {45, 45, 50, 255}, {250, 250, 252, 255});
    connectDialog.titleColor = themeColor(dark, {240, 240, 240, 255}, {32, 34, 40, 255});
    connectDialog.labelColor = themeColor(dark, {190, 190, 195, 255}, {85, 88, 98, 255});

    auto &screenshareDialog = app->screenshareDialog;
    screenshareDialog.background = themeColor(dark, {45, 45, 50, 255}, {250, 250, 252, 255});
    screenshareDialog.titleColor = themeColor(dark, {240, 240, 240, 255}, {32, 34, 40, 255});
    screenshareDialog.messageColor = themeColor(dark, {190, 190, 195, 255}, {85, 88, 98, 255});

    const SDL_Color buttonBackground = themeColor(dark, {60, 60, 60, 255}, {226, 228, 233, 255});
    const SDL_Color buttonHoverBackground = themeColor(dark, {85, 85, 85, 255}, {210, 213, 220, 255});
    const SDL_Color buttonText = themeColor(dark, {240, 240, 240, 255}, {32, 34, 40, 255});
    auto themeButton = [&](Button &button) {
        button.background = buttonBackground;
        button.hoverBackground = buttonHoverBackground;
        button.textColor = buttonText;
    };
    themeButton(app->settingsButton);
    themeButton(app->connectButton);
    themeButton(app->screenshareButton);
    themeButton(app->chat.sendButton);
    themeButton(app->connectDialog.connectButton);
    themeButton(app->screenshareDialog.startButton);
    themeButton(app->screenshareDialog.cancelButton);
    app->fullscreenButton.background = {20, 20, 24, 190};
    app->fullscreenButton.hoverBackground = {45, 45, 52, 220};
    app->fullscreenButton.textColor = {240, 240, 240, 255};

    const SDL_Color inputBackground = themeColor(dark, {32, 32, 38, 255}, {255, 255, 255, 255});
    const SDL_Color inputBorder = themeColor(dark, {70, 70, 76, 255}, {198, 202, 210, 255});
    const SDL_Color inputFocusedBorder = themeColor(dark, {90, 130, 200, 255}, {80, 125, 200, 255});
    const SDL_Color inputText = themeColor(dark, {240, 240, 240, 255}, {30, 32, 38, 255});
    const SDL_Color inputPlaceholder = themeColor(dark, {130, 130, 135, 255}, {140, 143, 152, 255});
    const SDL_Color inputCursor = inputText;
    const SDL_Color inputSelection = dark ? SDL_Color{90, 130, 200, 140} : SDL_Color{80, 125, 200, 90};
    auto themeInput = [&](TextInput &input) {
        input.background = inputBackground;
        input.borderColor = inputBorder;
        input.focusedBorderColor = inputFocusedBorder;
        input.textColor = inputText;
        input.placeholderColor = inputPlaceholder;
        input.cursorColor = inputCursor;
        input.selectionColor = inputSelection;
    };
    themeInput(app->chat.input);
    themeInput(app->connectDialog.address);
    themeInput(app->connectDialog.username);

    const SDL_Color optionBackground = themeColor(dark, {40, 40, 46, 255}, {226, 228, 233, 255});
    const SDL_Color optionHover = themeColor(dark, {55, 55, 62, 255}, {210, 213, 220, 255});
    const SDL_Color optionSelected = themeColor(dark, {90, 130, 200, 255}, {80, 125, 200, 255});
    const SDL_Color optionText = themeColor(dark, {220, 220, 225, 255}, {40, 42, 48, 255});
    const SDL_Color optionSelectedText = {255, 255, 255, 255};
    for (auto &section : dialog.sections) {
        for (auto &row : section.optionRows) {
            row.background = optionBackground;
            row.hoverBackground = optionHover;
            row.selectedBackground = optionSelected;
            row.textColor = optionText;
            row.selectedTextColor = optionSelectedText;
        }
        for (auto &button : section.buttons) {
            button.background = buttonBackground;
            button.hoverBackground = buttonHoverBackground;
            button.textColor = buttonText;
        }
        for (auto &slider : section.sliders) {
            slider.trackColor = themeColor(dark, {50, 50, 57, 255}, {214, 216, 222, 255});
            slider.fillColor = optionSelected;
            slider.knobColor = themeColor(dark, {230, 230, 230, 255}, {255, 255, 255, 255});
        }
        for (auto &dropdown : section.dropdowns) {
            dropdown.background = optionBackground;
            dropdown.hoverBackground = optionHover;
            dropdown.selectedBackground = optionSelected;
            dropdown.textColor = optionText;
            dropdown.selectedTextColor = optionSelectedText;
            dropdown.borderColor = inputBorder;
            dropdown.placeholderColor = inputPlaceholder;
            dropdown.popupBackground = inputBackground;
            dropdown.scrollTrackColor = themeColor(dark, {50, 50, 57, 255}, {214, 216, 222, 255});
            dropdown.scrollThumbColor = themeColor(dark, {110, 110, 120, 255}, {150, 153, 162, 255});
            dropdown.arrowFont = app->nerdFont;
        }
    }

    app->uiDirty = true;
    app->needsRedraw = true;
}

static bool ensureUiSurface(App *app) {
    int w = 0, h = 0;
    SDL_GetWindowSize(app->window, &w, &h);
    if (app->ui.surface && app->ui.surface->w == w && app->ui.surface->h == h) {
        return false;
    }
    SDL_DestroySurface(app->ui.surface);
    app->ui.surface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);

    SDL_DestroyTexture(app->uiTexture);
    app->uiTexture = SDL_CreateTexture(app->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    if (app->uiTexture) {
        SDL_SetTextureBlendMode(app->uiTexture, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(app->uiTexture, SDL_SCALEMODE_NEAREST);
    }
    return true;
}

static void ensureSurfaceTexture(SDL_Renderer *renderer, SDL_Surface *&surface, SDL_Texture *&texture, int w, int h) {
    if (surface && surface->w == w && surface->h == h) {
        return;
    }
    SDL_DestroySurface(surface);
    surface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroyTexture(texture);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
}

static bool ensureVideoTarget(App *app, int w, int h) {
    if (app->videoTarget && app->videoTargetWidth == w && app->videoTargetHeight == h) {
        return true;
    }
    SDL_DestroyTexture(app->videoTarget);
    app->videoTarget = SDL_CreateTexture(app->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h);
    if (!app->videoTarget) {
        app->videoTargetWidth = 0;
        app->videoTargetHeight = 0;
        return false;
    }
    SDL_SetTextureScaleMode(app->videoTarget, SDL_SCALEMODE_LINEAR);
    SDL_SetTextureBlendMode(app->videoTarget, SDL_BLENDMODE_NONE);
    app->videoTargetWidth = w;
    app->videoTargetHeight = h;
    return true;
}

static void layoutUi(App *app) {
    int w = 0, h = 0;
    SDL_GetWindowSize(app->window, &w, &h);

    const float margin = 20.0f * app->scale;
    const bool fullscreen = (SDL_GetWindowFlags(app->window) & SDL_WINDOW_FULLSCREEN) != 0;
    const float sidebarWidth = fullscreen ? 0.0f : std::round(std::min(240.0f * app->scale, (float)w * 0.35f));
    const float bottomBarHeight = std::round(56.0f * app->scale);
    const float controlSize = 40.0f * app->scale;
    const float controlPadding = 12.0f * app->scale;
    const float controlsY = std::round((float)h - bottomBarHeight + (bottomBarHeight - controlSize) * 0.5f);

    app->settingsButton.rect = {std::round(sidebarWidth - controlPadding - controlSize), controlsY, controlSize, controlSize};
    const float controlGap = 8.0f * app->scale;
    app->screenshareButton.rect = {std::round(app->settingsButton.rect.x - controlGap - controlSize), controlsY, controlSize, controlSize};
    const float connectButtonWidth = std::round(app->screenshareButton.rect.x - controlGap - controlPadding);
    app->connectButton.rect = {std::round(controlPadding), controlsY, connectButtonWidth, controlSize};

    const float minWidth = 480.0f * app->scale;
    const float maxWidth = 1000.0f * app->scale;
    const float minHeight = 360.0f * app->scale;
    const float maxHeight = 680.0f * app->scale;
    float dialogWidth = std::round(std::clamp((float)w * 0.72f, minWidth, maxWidth));
    float dialogHeight = std::round(std::clamp((float)h * 0.72f, minHeight, maxHeight));
    dialogWidth = std::round(std::min(dialogWidth, (float)w - margin * 2.0f));
    dialogHeight = std::round(std::min(dialogHeight, (float)h - margin * 2.0f));

    app->settingsDialog.rect = {
        std::round((w - dialogWidth) * 0.5f),
        std::round((h - dialogHeight) * 0.5f),
        dialogWidth,
        dialogHeight,
    };
    app->settingsDialog.layout();

    ensureSurfaceTexture(app->renderer, app->dialogSurface, app->dialogTexture, (int)dialogWidth, (int)dialogHeight);

    const float connectWidth = std::round(std::min(460.0f * app->scale, (float)w - margin * 2.0f));
    const float connectHeight = std::round(std::min(300.0f * app->scale, (float)h - margin * 2.0f));
    app->connectDialog.rect = {
        std::round((w - connectWidth) * 0.5f),
        std::round((h - connectHeight) * 0.5f),
        connectWidth,
        connectHeight,
    };
    app->connectDialog.layout();

    ensureSurfaceTexture(app->renderer, app->connectSurface, app->connectTexture, (int)connectWidth, (int)connectHeight);

    const float shareWidth = std::round(std::min(420.0f * app->scale, (float)w - margin * 2.0f));
    const float shareHeight = std::round(std::min(220.0f * app->scale, (float)h - margin * 2.0f));
    app->screenshareDialog.rect = {
        std::round((w - shareWidth) * 0.5f),
        std::round((h - shareHeight) * 0.5f),
        shareWidth,
        shareHeight,
    };
    app->screenshareDialog.layout();

    ensureSurfaceTexture(app->renderer, app->shareSurface, app->shareTexture, (int)shareWidth, (int)shareHeight);

    app->gui.channelList.rect = {0.0f, 0.0f, sidebarWidth, std::round((float)h - bottomBarHeight)};

    app->contentRect = {
        std::round(sidebarWidth),
        0.0f,
        std::round((float)w - sidebarWidth),
        (float)h,
    };
    app->chat.rect = app->contentRect;
    app->chat.layout();

    const float controlsMargin = 16.0f * app->scale;
    const float controlsSize = 40.0f * app->scale;
    const float controlsWidth = app->nerdFont ? controlsSize : std::round(120.0f * app->scale);
    app->fullscreenButton.rect = {
        std::round(app->contentRect.x + app->contentRect.w - controlsMargin - controlsWidth),
        std::round(app->contentRect.y + app->contentRect.h - controlsMargin - controlsSize),
        std::round(controlsWidth),
        std::round(controlsSize),
    };

    ensureSurfaceTexture(app->renderer, app->chatSurface, app->chatTexture, (int)app->chat.rect.w, (int)app->chat.rect.h);
    ensureSurfaceTexture(app->renderer, app->controlsSurface, app->controlsTexture, (int)app->contentRect.w, (int)app->contentRect.h);
}

SDL_AppResult SDL_AppInit(void **appstate, int argc, char **argv) {
    auto app = std::make_unique<App>();

    SDL_SetHint(SDL_HINT_MAIN_CALLBACK_RATE, "waitevent");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        printf("Error: SDL_Init(): %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
    float main_scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    SDL_WindowFlags window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef SDL_PLATFORM_LINUX
    window_flags |= SDL_WINDOW_VULKAN;
#endif
    app->window = SDL_CreateWindow("Jakki", (int)(1280 * main_scale), (int)(800 * main_scale), window_flags);
    if (app->window == nullptr) {
        printf("Error: SDL_CreateWindow(): %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }

#ifndef SDL_PLATFORM_WIN32
    app->video.vulkan_context = app->video.CreateVulkanVideoContext(app->window);
    if (!app->video.vulkan_context) {
        SDL_Log("Error: couldn't create Vulkan video context: %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
#endif

    SDL_PropertiesID props;
    props = SDL_CreateProperties();
#ifdef SDL_PLATFORM_WIN32
    SDL_SetStringProperty(props, SDL_PROP_RENDERER_CREATE_NAME_STRING, "direct3d12");
#else
    SDL_SetStringProperty(props, SDL_PROP_RENDERER_CREATE_NAME_STRING, "vulkan");
    app->video.SetupVulkanRenderProperties(app->video.vulkan_context, props);
#endif
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, app->window);
    SDL_SetNumberProperty(props, SDL_PROP_RENDERER_CREATE_OUTPUT_COLORSPACE_NUMBER, SDL_COLORSPACE_SRGB);
    app->renderer = SDL_CreateRendererWithProperties(props);
    SDL_DestroyProperties(props);

    if (app->renderer == nullptr) {
        SDL_Log("Error: SDL_CreateRenderer(): %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
    SDL_SetRenderVSync(app->renderer, SDL_RENDERER_VSYNC_DISABLED);
    app->video.renderer = app->renderer;
#ifdef SDL_PLATFORM_WIN32
    app->video.d3d12_context = app->video.CreateD3D12VideoContext(app->renderer);
    if (!app->video.d3d12_context) {
        SDL_Log("Error: couldn't create D3D12 video context: %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
#endif
    SDL_SetWindowPosition(app->window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    SDL_ShowWindow(app->window);

    TTF_Init();
    app->scale = main_scale;

    app->uiFontPath = app->config.getFontPath();
    if (!app->uiFontPath.empty() && !loadUiFont(app.get(), app->uiFontPath)) {
        SDL_Log("Configured UI font could not be loaded; falling back to default");
        app->uiFontPath.clear();
        app->config.setFontPath("");
    }
    if (app->ui.font == nullptr) {
        if (!loadUiFont(app.get(), defaultFontPath().string())) {
            loadUiFont(app.get(), bundledNerdFontPath().string());
        }
    }
    ensureUiSurface(app.get());

    const std::filesystem::path nerdFontPath = bundledNerdFontPath();
    app->nerdFont = TTF_OpenFont(nerdFontPath.string().c_str(), 20.0f * main_scale);
    if (!app->nerdFont) {
        SDL_Log("Failed to open bundled Nerd Font %s: %s", nerdFontPath.string().c_str(), SDL_GetError());
    }
    const std::string savedTheme = app->config.getTheme();
    app->themeMode = themeModeFromString(savedTheme);
    if (themeModeToString(app->themeMode) != savedTheme) {
        app->config.setTheme(themeModeToString(app->themeMode));
    }
    app->gui.channelList.channelHeight = 30.0f * main_scale;
    app->gui.channelList.userHeight = 26.0f * main_scale;
    app->gui.channelList.userIndent = 22.0f * main_scale;
    app->gui.channelList.avatarSize = 18.0f * main_scale;
    app->gui.channelList.padding = 8.0f * main_scale;
    app->gui.channelList.topPadding = 12.0f * main_scale;
    app->gui.channelList.cornerRadius = 0.0f;
    app->gui.channelList.rowRadius = 4.0f * main_scale;
    app->settingsButton.iconFont = app->nerdFont;
    app->settingsButton.iconGlyph = kSettingsGlyph;

    app->settingsDialog.title = "Settings";
    app->settingsDialog.cornerRadius = 10.0f * main_scale;
    app->settingsDialog.itemRadius = 8.0f * main_scale;
    app->settingsDialog.padding = 24.0f * main_scale;
    app->settingsDialog.titleArea = 56.0f * main_scale;
    app->settingsDialog.iconSize = 20.0f * main_scale;
    app->settingsDialog.sliderHeight = 20.0f * main_scale;
    app->settingsDialog.sliderWidth = 340.0f * main_scale;
    app->settingsDialog.optionRowHeight = 36.0f * main_scale;
    app->settingsDialog.contentGap = 16.0f * main_scale;
    app->settingsDialog.labelHeight = 24.0f * main_scale;
    app->settingsDialog.navWidth = 180.0f * main_scale;
    app->settingsDialog.navItemHeight = 40.0f * main_scale;
    app->settingsDialog.navPadding = 12.0f * main_scale;
    app->settingsDialog.navItemGap = 4.0f * main_scale;

    app->chat.cornerRadius = 0.0f;
    app->chat.padding = 16.0f * main_scale;
    app->chat.titleArea = 44.0f * main_scale;
    app->chat.inputHeight = 36.0f * main_scale;
    app->chat.inputGap = 12.0f * main_scale;
    app->chat.buttonWidth = 90.0f * main_scale;
    app->chat.lineHeight = 22.0f * main_scale;
    app->chat.input.font = app->ui.font;
    app->chat.input.placeholder = "Message...";
    app->chat.input.padding = 10.0f * main_scale;
    app->chat.input.cornerRadius = 6.0f * main_scale;
    app->chat.sendButton = {{}, "Send"};
    app->chat.sendButton.cornerRadius = 6.0f * main_scale;

    DialogSection appearance;
    appearance.title = "Appearance";
    appearance.iconFont = app->nerdFont;
    appearance.iconGlyph = kAppearanceGlyph;
    OptionRow themeRow;
    themeRow.items = {"Light", "Dark", "Auto"};
    themeRow.selected = (int)app->themeMode;
    themeRow.gap = 8.0f * main_scale;
    themeRow.cornerRadius = 6.0f * main_scale;
    appearance.optionRows.push_back(std::move(themeRow));

    Dropdown fontPicker;
    fontPicker.arrowFont = app->nerdFont;
    fontPicker.arrowGlyph = kCaretDownGlyph;
    fontPicker.cornerRadius = 6.0f * main_scale;
    fontPicker.itemHeight = 30.0f * main_scale;
    fontPicker.padding = 10.0f * main_scale;
    fontPicker.scrollbarWidth = 8.0f * main_scale;
    fontPicker.maxVisibleItems = 9;
    const std::vector<FontEntry> fonts = discoverFonts();
    for (const auto &font : fonts) {
        fontPicker.items.push_back(font.label);
        fontPicker.values.push_back(font.path);
    }
    appearance.dropdowns.push_back(std::move(fontPicker));

    DialogSection audio;
    audio.title = "Audio";
    audio.iconFont = app->nerdFont;
    audio.iconGlyph = kAudioGlyph;
    for (const char *label : {"Playback device", "Capture device"}) {
        Dropdown devicePicker;
        devicePicker.label = label;
        devicePicker.arrowFont = app->nerdFont;
        devicePicker.arrowGlyph = kCaretDownGlyph;
        devicePicker.cornerRadius = 6.0f * main_scale;
        devicePicker.itemHeight = 30.0f * main_scale;
        devicePicker.padding = 10.0f * main_scale;
        devicePicker.scrollbarWidth = 8.0f * main_scale;
        devicePicker.maxVisibleItems = 6;
        audio.dropdowns.push_back(std::move(devicePicker));
    }
    audio.sliders.resize(3);
    OptionRow voiceGateRow;
    voiceGateRow.label = "Voice gate";
    voiceGateRow.items = {"Off", "On"};
    voiceGateRow.gap = 8.0f * main_scale;
    voiceGateRow.cornerRadius = 6.0f * main_scale;
    audio.optionRows.push_back(std::move(voiceGateRow));
    {
        using Kind = DialogItem::Kind;
        audio.order = {
            {Kind::Dropdown, kPlaybackDropdown},  {Kind::Dropdown, kCaptureDropdown},
            {Kind::Slider, kOutputVolumeSlider},  {Kind::Slider, kInputVolumeSlider},
            {Kind::OptionRow, kVoiceGateToggle},  {Kind::Slider, kVoiceGateSlider},
        };
    }

    DialogSection screenshare;
    screenshare.title = "Screenshare";
    screenshare.iconFont = app->nerdFont;
    screenshare.iconGlyph = kMonitorGlyph;

    app->settingsDialog.sections.push_back(std::move(appearance));
    app->settingsDialog.sections.push_back(std::move(audio));
    app->settingsDialog.sections.push_back(std::move(screenshare));
    syncFontDropdown(app.get());
    refreshAudioDevices(app.get());
    syncAudioVolumeSliders(app.get());

    app->connectButton = {{}, "Connect"};

    app->connectDialog.title = "Connect to Server";
    app->connectDialog.cornerRadius = 10.0f * main_scale;
    app->connectDialog.padding = 24.0f * main_scale;
    app->connectDialog.titleArea = 56.0f * main_scale;
    app->connectDialog.labelHeight = 18.0f * main_scale;
    app->connectDialog.fieldHeight = 36.0f * main_scale;
    app->connectDialog.fieldGap = 18.0f * main_scale;
    app->connectDialog.buttonWidth = 120.0f * main_scale;
    app->connectDialog.address.text = app->connect_address;
    app->connectDialog.address.placeholder = "127.0.0.1";
    app->connectDialog.address.font = app->ui.font;
    app->connectDialog.address.padding = 10.0f * main_scale;
    app->connectDialog.address.cornerRadius = 6.0f * main_scale;
    app->connectDialog.username.text = app->username;
    app->connectDialog.username.placeholder = "username";
    app->connectDialog.username.font = app->ui.font;
    app->connectDialog.username.padding = 10.0f * main_scale;
    app->connectDialog.username.cornerRadius = 6.0f * main_scale;
    app->connectDialog.connectButton = {{}, "Connect"};
    app->connectDialog.connectButton.cornerRadius = 6.0f * main_scale;

    app->screenshareButton.iconFont = app->nerdFont;
    app->screenshareButton.iconGlyph = kMonitorGlyph;
    app->screenshareDialog.cornerRadius = 10.0f * main_scale;
    app->screenshareDialog.padding = 24.0f * main_scale;
    app->screenshareDialog.titleArea = 56.0f * main_scale;
    app->screenshareDialog.messageHeight = 44.0f * main_scale;
    app->screenshareDialog.buttonWidth = 120.0f * main_scale;
    app->screenshareDialog.buttonHeight = 36.0f * main_scale;
    app->screenshareDialog.buttonGap = 12.0f * main_scale;
    app->screenshareDialog.startButton = {{}, "Start"};
    app->screenshareDialog.startButton.cornerRadius = 6.0f * main_scale;
    app->screenshareDialog.cancelButton = {{}, "Cancel"};
    app->screenshareDialog.cancelButton.cornerRadius = 6.0f * main_scale;

    app->fullscreenButton = {{}, "Fullscreen"};
    app->fullscreenButton.iconFont = app->nerdFont;
    app->fullscreenButton.iconGlyph = kFullscreenGlyph;
    app->fullscreenButton.cornerRadius = 8.0f * main_scale;
    app->fullscreenButton.background = {20, 20, 24, 190};
    app->fullscreenButton.hoverBackground = {45, 45, 52, 220};

    applyTheme(app.get(), resolveDarkTheme(app->themeMode));
    layoutUi(app.get());

    app->network.setAuthManager(&app->auth);
    app->network.setGUI(&app->gui);
    app->network.setAudio(&app->audio);
    app->network.setVideo(&app->video);
    app->auth.setUsername(app->username);

    app->needsRedraw = true;
    app->redrawEventType = SDL_RegisterEvents(1);
    app->gui.setOnStateChanged([app_raw = app.get()]() {
        SDL_Event event;
        SDL_zero(event);
        event.type = app_raw->redrawEventType;
        SDL_PushEvent(&event);
    });

    createTray(app.get());

    *appstate = app.release();

    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void *appstate) {
    auto app = static_cast<App *>(appstate);

    const bool windowVisible = !(SDL_GetWindowFlags(app->window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
    const bool willRenderVideo = app->viewingScreenshare && windowVisible;
    if (app->video.decodeLoop(willRenderVideo)) {
        app->needsRedraw = true;
    }

    if (!windowVisible) {
        return SDL_APP_CONTINUE;
    }

    if (!app->needsRedraw) {
        return SDL_APP_CONTINUE;
    }
    app->needsRedraw = false;

    if (ensureUiSurface(app)) {
        app->uiDirty = true;
    }
    layoutUi(app);
    updateScreenshareControls(app);

    if (app->uiDirty) {
        SDL_FillSurfaceRect(app->ui.surface, nullptr,
                            SDL_MapSurfaceRGBA(app->ui.surface, app->windowBackground.r, app->windowBackground.g,
                                               app->windowBackground.b, app->windowBackground.a));
        if (!(SDL_GetWindowFlags(app->window) & SDL_WINDOW_FULLSCREEN)) {
            app->gui.channelList.draw(app->ui);
            app->connectButton.draw(app->ui);
            app->screenshareButton.draw(app->ui);
            app->settingsButton.draw(app->ui);
        }
        SDL_UpdateTexture(app->uiTexture, nullptr, app->ui.surface->pixels, app->ui.surface->pitch);
        app->uiDirty = false;
    }

    SDL_SetRenderDrawColor(app->renderer, app->windowBackground.r, app->windowBackground.g, app->windowBackground.b, 255);
    SDL_RenderClear(app->renderer);
    SDL_SetRenderDrawColor(app->renderer, 255, 255, 255, 255);
    SDL_RenderTexture(app->renderer, app->uiTexture, nullptr, nullptr);

    // Main content: screenshare stream takes over the area where chat is rendered.
    if (app->viewingScreenshare) {
        const SDL_FRect content = app->contentRect;
        SDL_SetRenderDrawColor(app->renderer, 0, 0, 0, 255);
        SDL_RenderFillRect(app->renderer, &content);

        SDL_Texture *videoTexture = app->video.GetTexture();
        if (videoTexture) {
            float fullWidth = 0.0f, fullHeight = 0.0f;
            SDL_GetTextureSize(videoTexture, &fullWidth, &fullHeight);
            const float uvLeft = app->video.GetVisibleUvLeft();
            const float uvTop = app->video.GetVisibleUvTop();
            const float uvRight = app->video.GetVisibleUvRight();
            const float uvBottom = app->video.GetVisibleUvBottom();
            SDL_FRect src{uvLeft * fullWidth, uvTop * fullHeight, (uvRight - uvLeft) * fullWidth, (uvBottom - uvTop) * fullHeight};
            if (src.w > 0.0f && src.h > 0.0f && ensureVideoTarget(app, (int)src.w, (int)src.h)) {
                // Blit the YUV frame 1:1 into the RGB target (no scaling => no aliasing),
                // then scale the target down with linear filtering.
                SDL_SetRenderTarget(app->renderer, app->videoTarget);
                SDL_SetRenderDrawColor(app->renderer, 0, 0, 0, 255);
                SDL_RenderClear(app->renderer);
                SDL_SetRenderDrawColor(app->renderer, 255, 255, 255, 255);
                SDL_RenderTexture(app->renderer, videoTexture, &src, nullptr);
                SDL_SetRenderTarget(app->renderer, nullptr);

                const float aspect = src.w / src.h;
                float dstWidth = content.w;
                float dstHeight = dstWidth / aspect;
                if (dstHeight > content.h) {
                    dstHeight = content.h;
                    dstWidth = dstHeight * aspect;
                }
                SDL_FRect dst{content.x + (content.w - dstWidth) * 0.5f, content.y + (content.h - dstHeight) * 0.5f, dstWidth, dstHeight};
                SDL_RenderTexture(app->renderer, app->videoTarget, nullptr, &dst);
            }
        }
    } else if (app->chat.open && app->chatTexture) {
        app->chat.messages = app->gui.getMessages(app->chat.channel);
        SDL_FillSurfaceRect(app->chatSurface, nullptr, 0);
        UIContext chatUi{app->chatSurface, app->ui.font};
        app->chat.draw(chatUi);
        SDL_UpdateTexture(app->chatTexture, nullptr, app->chatSurface->pixels, app->chatSurface->pitch);
        SDL_SetRenderDrawColor(app->renderer, 255, 255, 255, 255);
        SDL_RenderTexture(app->renderer, app->chatTexture, nullptr, &app->chat.rect);
    }

    if (app->viewingScreenshare && app->controlsAlpha > 0.001f && app->controlsSurface && app->controlsTexture) {
        SDL_FillSurfaceRect(app->controlsSurface, nullptr, 0);
        UIContext controlsUi{app->controlsSurface, app->ui.font};
        Button button = app->fullscreenButton;
        button.rect.x -= app->contentRect.x;
        button.rect.y -= app->contentRect.y;
        button.draw(controlsUi);
        SDL_UpdateTexture(app->controlsTexture, nullptr, app->controlsSurface->pixels, app->controlsSurface->pitch);
        SDL_SetRenderDrawBlendMode(app->renderer, SDL_BLENDMODE_BLEND);
        SDL_SetTextureAlphaMod(app->controlsTexture, (Uint8)std::round(std::clamp(app->controlsAlpha, 0.0f, 1.0f) * 255.0f));
        SDL_RenderTexture(app->renderer, app->controlsTexture, nullptr, &app->contentRect);
        SDL_SetTextureAlphaMod(app->controlsTexture, 255);
        SDL_SetRenderDrawBlendMode(app->renderer, SDL_BLENDMODE_NONE);
    }

    const bool settingsOpen = app->settingsDialog.open && app->dialogTexture;
    const bool connectOpen = app->connectDialog.open && app->connectTexture;
    const bool shareOpen = app->screenshareDialog.open && app->shareTexture;
    if (settingsOpen || connectOpen || shareOpen) {
        SDL_Color dim = app->settingsDialog.dimColor;
        SDL_Surface *surface = app->dialogSurface;
        SDL_Texture *texture = app->dialogTexture;
        SDL_FRect dst = app->settingsDialog.rect;
        if (connectOpen) {
            dim = app->connectDialog.dimColor;
            surface = app->connectSurface;
            texture = app->connectTexture;
            dst = app->connectDialog.rect;
        } else if (shareOpen) {
            dim = app->screenshareDialog.dimColor;
            surface = app->shareSurface;
            texture = app->shareTexture;
            dst = app->screenshareDialog.rect;
        }

        SDL_SetRenderDrawBlendMode(app->renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(app->renderer, dim.r, dim.g, dim.b, dim.a);
        SDL_RenderFillRect(app->renderer, nullptr);
        SDL_SetRenderDrawBlendMode(app->renderer, SDL_BLENDMODE_NONE);

        SDL_FillSurfaceRect(surface, nullptr, 0);
        UIContext dialogUi{surface, app->ui.font};
        if (connectOpen) {
            app->connectDialog.draw(dialogUi);
        } else if (shareOpen) {
            app->screenshareDialog.draw(dialogUi);
        } else {
            app->settingsDialog.draw(dialogUi);
        }
        SDL_UpdateTexture(texture, nullptr, surface->pixels, surface->pitch);
        SDL_SetRenderDrawColor(app->renderer, 255, 255, 255, 255);
        SDL_RenderTexture(app->renderer, texture, nullptr, &dst);
    }

    SDL_RenderPresent(app->renderer);

    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void *appstate, SDL_Event *event) {
    auto app = static_cast<App *>(appstate);

    const bool dialogOpenBefore = app->settingsDialog.open || app->connectDialog.open || app->screenshareDialog.open;
    if (!dialogOpenBefore && event->type == SDL_EVENT_KEY_DOWN && event->key.key == SDLK_ESCAPE &&
        (SDL_GetWindowFlags(app->window) & SDL_WINDOW_FULLSCREEN)) {
        toggleFullscreen(app);
    }
    if (app->connectDialog.open) {
        app->connectDialog.handleEvent(*event);
        if (app->connectDialog.connectRequested) {
            app->connectDialog.connectRequested = false;
            app->connect_address = app->connectDialog.address.text;
            app->username = app->connectDialog.username.text;
            app->auth.setUsername(app->username);
            app->network.connectToServer(app->connect_address, app->connect_port);
            app->connectDialog.open = false;
        }
    } else if (app->screenshareDialog.open) {
        app->screenshareDialog.handleEvent(*event);
        if (app->screenshareDialog.startRequested) {
            app->screenshareDialog.startRequested = false;
#ifdef _WIN32
            app->screenshareCapture = std::make_unique<DxgiCapture>(&app->network);
#else
            app->screenshareCapture = std::make_unique<PipewireCapture>(&app->network);
#endif
            app->screenshareCapture->selectScreen();
            app->screenshareCapture->startCapture();
            app->screenshareDialog.open = false;
        }
    } else if (app->settingsDialog.open) {
        app->settingsDialog.handleEvent(*event);
        if (Dropdown *dropdown = fontDropdown(app); dropdown && dropdown->changed) {
            dropdown->changed = false;
            applySelectedFont(app, *dropdown);
        }
        applyAudioDeviceSelection(app);
        applyAudioVolumeSliders(app);
        applyVoiceGateControls(app);
        app->settingsDialog.activatedAction.clear();
        for (auto &section : app->settingsDialog.sections) {
            if (section.title != "Appearance" || section.optionRows.empty()) {
                continue;
            }
            const int selectedTheme = section.optionRows.front().selected;
            if (selectedTheme >= 0 && selectedTheme <= (int)ThemeMode::Auto) {
                const ThemeMode newMode = (ThemeMode)selectedTheme;
                if (newMode != app->themeMode) {
                    app->themeMode = newMode;
                    app->config.setTheme(themeModeToString(newMode));
                    applyTheme(app, resolveDarkTheme(newMode));
                }
            }
        }
    } else {
        if (app->chat.open) {
            app->chat.handleEvent(*event);
            if (app->chat.sendRequested) {
                app->chat.sendRequested = false;
                if (!app->chat.input.text.empty()) {
                    app->network.sendTextMessage(app->chat.channel, app->chat.input.text);
                    app->chat.input.text.clear();
                    app->chat.input.cursor = 0;
                    app->chat.input.selectionAnchor = 0;
                    app->chat.input.focused = true;
                }
            }
            if (!app->chat.open) {
                SDL_StopTextInput(app->window);
                TextInput::resetCursor();
                app->chat.input.hovered = false;
                app->chat.input.selecting = false;
                app->chat.input.focused = false;
            }
        }

        bool insideChat = false;
        if (app->chat.open &&
            (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP || event->type == SDL_EVENT_MOUSE_MOTION)) {
            const float mx = event->type == SDL_EVENT_MOUSE_MOTION ? event->motion.x : event->button.x;
            const float my = event->type == SDL_EVENT_MOUSE_MOTION ? event->motion.y : event->button.y;
            const SDL_FPoint point{mx, my};
            insideChat = SDL_PointInRectFloat(&point, &app->chat.rect);
        }

        if (!insideChat) {
            if (app->connectButton.handleEvent(*event)) {
                app->connectDialog.open = true;
                app->connectDialog.address.focused = true;
                app->connectDialog.address.cursor = (int)app->connectDialog.address.text.size();
                app->connectDialog.address.selectionAnchor = app->connectDialog.address.cursor;
                app->connectDialog.username.focused = false;
                SDL_StartTextInput(app->window);
            } else if (app->settingsButton.handleEvent(*event)) {
                app->settingsDialog.open = true;
                refreshAudioDevices(app);
            } else if (app->screenshareButton.handleEvent(*event)) {
                app->screenshareDialog.open = true;
            }

            std::string clickedChannel;
            std::string clickedUser;
            if (app->gui.channelList.handleEvent(*event, clickedChannel, clickedUser)) {
                if (!clickedUser.empty()) {
                    if (!app->viewingScreenshare || app->screenshareUser != clickedUser) {
                        app->viewingScreenshare = true;
                        app->screenshareUser = clickedUser;
                        app->screenshareControlsVisible = false;
                        app->video.setScreenshareActive(true);
                        app->chat.open = false;
                        SDL_StopTextInput(app->window);
                        TextInput::resetCursor();
                        app->network.joinScreenShare(clickedUser);
                    }
                } else if (!clickedChannel.empty()) {
                    app->viewingScreenshare = false;
                    app->screenshareControlsVisible = false;
                    app->screenshareUser.clear();
                    app->video.setScreenshareActive(false);
                    if (ChannelList::isTextChannel(clickedChannel)) {
                        app->chat.open = true;
                        app->chat.channel = clickedChannel;
                        app->chat.messages = app->gui.getMessages(clickedChannel);
                        app->chat.input.text.clear();
                        app->chat.input.cursor = 0;
                        app->chat.input.selectionAnchor = 0;
                        app->chat.input.focused = true;
                        SDL_StartTextInput(app->window);
                        app->network.requestChannelHistory(clickedChannel, 50);
                    } else {
                        app->network.joinVoiceChannel(clickedChannel);
                    }
                }
            }

            if (app->viewingScreenshare) {
                updateScreenshareControls(app);
                if (app->screenshareControlsVisible) {
                    if (app->fullscreenButton.handleEvent(*event)) {
                        toggleFullscreen(app);
                    }
                } else {
                    app->fullscreenButton.hovered = false;
                    app->fullscreenButton.held = false;
                }
            }
        }
    }
    const bool dialogClosed = dialogOpenBefore && !(app->settingsDialog.open || app->connectDialog.open || app->screenshareDialog.open);
    if (dialogClosed) {
        SDL_StopTextInput(app->window);
        TextInput::resetCursor();
        app->connectDialog.address.hovered = false;
        app->connectDialog.username.hovered = false;
        app->connectDialog.address.selecting = false;
        app->connectDialog.username.selecting = false;
    }

    if (event->type == SDL_EVENT_SYSTEM_THEME_CHANGED && app->themeMode == ThemeMode::Auto) {
        applyTheme(app, resolveDarkTheme(app->themeMode));
    }

    if (event->type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN) {
        app->fullscreenButton.iconGlyph = kRestoreGlyph;
    } else if (event->type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
        app->fullscreenButton.iconGlyph = kFullscreenGlyph;
    }

    switch (event->type) {
    case SDL_EVENT_QUIT:
        return SDL_APP_SUCCESS;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event->window.windowID == SDL_GetWindowID(app->window)) {
            if (app->tray) {
                hideWindowToTray(app);
                break;
            }
            return SDL_APP_SUCCESS;
        }
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_EDITING:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
        app->needsRedraw = true;
        if (!dialogOpenBefore) {
            app->uiDirty = true;
        }
        break;
    case SDL_EVENT_AUDIO_DEVICE_ADDED:
    case SDL_EVENT_AUDIO_DEVICE_REMOVED:
        if (event->type == SDL_EVENT_AUDIO_DEVICE_ADDED) {
            app->audio.handleDeviceAdded(event->adevice.which, event->adevice.recording);
        } else {
            app->audio.handleDeviceRemoved(event->adevice.which, event->adevice.recording);
        }
        refreshAudioDevices(app);
        if (app->settingsDialog.open) {
            app->needsRedraw = true;
        }
        break;
    case SDL_EVENT_DROP_BEGIN:
    case SDL_EVENT_DROP_POSITION:
    case SDL_EVENT_DROP_COMPLETE:
    case SDL_EVENT_DROP_FILE:
    case SDL_EVENT_DROP_TEXT:
    case SDL_EVENT_WINDOW_SHOWN:
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
    case SDL_EVENT_DISPLAY_ADDED:
    case SDL_EVENT_DISPLAY_REMOVED:
    case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
        app->needsRedraw = true;
        app->uiDirty = true;
        break;
    default:
        if (event->type == app->redrawEventType) {
            app->needsRedraw = true;
            app->uiDirty = true;
        }
        break;
    }

    if (dialogClosed) {
        app->needsRedraw = true;
        app->uiDirty = true;
    }

    return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void *appstate, SDL_AppResult result) {
    auto app = static_cast<App *>(appstate);
    app->audio.stopAudio();
    if (app->tray) {
        SDL_DestroyTray(app->tray);
        app->tray = nullptr;
    }
    SDL_DestroyTexture(app->dialogTexture);
    SDL_DestroySurface(app->dialogSurface);
    SDL_DestroyTexture(app->connectTexture);
    SDL_DestroySurface(app->connectSurface);
    SDL_DestroyTexture(app->shareTexture);
    SDL_DestroySurface(app->shareSurface);
    SDL_DestroyTexture(app->videoTarget);
    SDL_DestroyTexture(app->chatTexture);
    SDL_DestroySurface(app->chatSurface);
    SDL_DestroyTexture(app->controlsTexture);
    SDL_DestroySurface(app->controlsSurface);
    SDL_DestroyTexture(app->uiTexture);
    TextInput::cleanupCursors();
    TTF_CloseFont(app->nerdFont);
    TTF_CloseFont(app->ui.font);
    TTF_Quit();
    SDL_DestroySurface(app->ui.surface);
    SDL_DestroyRenderer(app->renderer);
#ifdef SDL_PLATFORM_WIN32
    DestroyD3D12VideoContext(app->video.d3d12_context);
    app->video.d3d12_context = nullptr;
#else
    DestroyVulkanVideoContext(app->video.vulkan_context);
    app->video.vulkan_context = nullptr;
#endif
    SDL_DestroyWindow(app->window);
    SDL_Quit();
}
