#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>

#include <nlohmann/json.hpp>

namespace folia {

inline std::string jsonStr(const nlohmann::json& obj, const char* key, const std::string& fallback = {}) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return fallback;
    if (it->is_string()) return it->get<std::string>();
    return fallback;
}

inline std::string jsonIdStr(const nlohmann::json& obj, const char* key, const std::string& fallback = {}) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return fallback;
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    if (it->is_number_unsigned()) return std::to_string(it->get<unsigned long long>());
    return fallback;
}

inline int jsonInt(const nlohmann::json& obj, const char* key, int fallback = 0) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return fallback;
    if (it->is_number_integer()) return static_cast<int>(it->get<long long>());
    if (it->is_number_unsigned()) return static_cast<int>(it->get<unsigned long long>());
    if (it->is_number_float()) return static_cast<int>(it->get<double>());
    if (it->is_string()) return std::atoi(it->get<std::string>().c_str());
    return fallback;
}

inline std::uint32_t jsonUInt(const nlohmann::json& obj, const char* key, std::uint32_t fallback = 0) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return fallback;
    if (it->is_number_unsigned()) return static_cast<std::uint32_t>(it->get<unsigned long long>());
    if (it->is_number_integer()) {
        long long v = it->get<long long>();
        return v >= 0 ? static_cast<std::uint32_t>(v) : fallback;
    }
    if (it->is_number_float()) {
        double v = it->get<double>();
        return v >= 0.0 ? static_cast<std::uint32_t>(v) : fallback;
    }
    return fallback;
}

inline double jsonDouble(const nlohmann::json& obj, const char* key, double fallback = 0.0) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return fallback;
    if (it->is_number()) return it->get<double>();
    if (it->is_string()) return std::atof(it->get<std::string>().c_str());
    return fallback;
}

inline bool jsonBool(const nlohmann::json& obj, const char* key, bool fallback = false) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return fallback;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number_integer()) return it->get<long long>() != 0;
    return fallback;
}

inline const nlohmann::json* jsonObj(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return nullptr;
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_object()) return nullptr;
    return &(*it);
}

inline const nlohmann::json* jsonArr(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return nullptr;
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_array()) return nullptr;
    return &(*it);
}

} // namespace folia
