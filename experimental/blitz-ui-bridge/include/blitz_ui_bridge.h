#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#define BLITZ_UI_API __declspec(dllimport)
#else
#define BLITZ_UI_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BlitzUiBridge BlitzUiBridge;

BLITZ_UI_API BlitzUiBridge *blitz_ui_create(
    const char *html,
    size_t html_len,
    const char *css,
    size_t css_len,
    uint32_t width,
    uint32_t height);

BLITZ_UI_API intptr_t blitz_ui_shared_handle(const BlitzUiBridge *bridge);
BLITZ_UI_API intptr_t blitz_ui_fence_handle(const BlitzUiBridge *bridge);
BLITZ_UI_API uint64_t blitz_ui_fence_value(const BlitzUiBridge *bridge);
BLITZ_UI_API double blitz_ui_render(BlitzUiBridge *bridge);
BLITZ_UI_API void blitz_ui_destroy(BlitzUiBridge *bridge);

#ifdef __cplusplus
}
#endif
