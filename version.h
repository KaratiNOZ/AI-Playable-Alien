// version.h — единый источник версии мода и версии публичного API.
// dev/package.py берёт отсюда версию релиза (CLI-аргумент обязан совпадать).
#pragma once
#define ALIENMOD_VERSION_MAJOR 0
#define ALIENMOD_VERSION_MINOR 24
#define ALIENMOD_VERSION_PATCH 1
#define ALIENMOD_VERSION_STR "0.24.1-beta"

// Версия публичного C ABI (alienmod_api.h). additive-only: растёт только при ломающем изменении.
#define ALIENMOD_API_VERSION 1u
