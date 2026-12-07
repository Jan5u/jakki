#pragma once

#include <SDL3/SDL_log.h>

#include <cstddef>
#include <format>
#include <utility>

template <class... Args> void logDebug(std::format_string<Args...> fmt, Args &&...args) {
    SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "%s", std::format(fmt, std::forward<Args>(args)...).c_str());
}

template <class... Args> void logInfo(std::format_string<Args...> fmt, Args &&...args) {
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "%s", std::format(fmt, std::forward<Args>(args)...).c_str());
}

template <class... Args> void logWarn(std::format_string<Args...> fmt, Args &&...args) {
    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "%s", std::format(fmt, std::forward<Args>(args)...).c_str());
}

template <class... Args> void logError(std::format_string<Args...> fmt, Args &&...args) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s", std::format(fmt, std::forward<Args>(args)...).c_str());
}

inline int logOpenSslError(const char *str, size_t len, void *) {
    if (len > 0 && str[len - 1] == '\n') {
        --len;
    }
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "OpenSSL: %.*s", static_cast<int>(len), str);
    return 1;
}
