#pragma once

// GSimmouse 依赖方可使用的稳定版本接口。
#define GSIMMOUSE_VERSION_MAJOR 0
#define GSIMMOUSE_VERSION_MINOR 1
#define GSIMMOUSE_VERSION_PATCH 0
#define GSIMMOUSE_VERSION_STRING "0.1.0"

namespace gsim {
inline constexpr int versionMajor = GSIMMOUSE_VERSION_MAJOR;
inline constexpr int versionMinor = GSIMMOUSE_VERSION_MINOR;
inline constexpr int versionPatch = GSIMMOUSE_VERSION_PATCH;
inline constexpr const char* versionString = GSIMMOUSE_VERSION_STRING;
}
