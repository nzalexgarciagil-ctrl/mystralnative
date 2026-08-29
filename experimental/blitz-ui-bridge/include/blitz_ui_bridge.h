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
BLITZ_UI_API bool blitz_ui_get_bounds_by_id(
    BlitzUiBridge *bridge,
    const char *id,
    size_t id_len,
    double output[4]);
BLITZ_UI_API size_t blitz_ui_elements_from_point(
    BlitzUiBridge *bridge,
    float x,
    float y,
    char *output,
    size_t output_capacity);
BLITZ_UI_API uint64_t blitz_ui_create_element(
    BlitzUiBridge *bridge,
    const char *tag_name,
    size_t tag_name_len);
BLITZ_UI_API uint64_t blitz_ui_create_text_node(
    BlitzUiBridge *bridge,
    const char *text,
    size_t text_len);
BLITZ_UI_API bool blitz_ui_append_node(
    BlitzUiBridge *bridge,
    uint64_t parent_handle,
    uint64_t child_handle);
BLITZ_UI_API bool blitz_ui_append_node_by_id(
    BlitzUiBridge *bridge,
    const char *parent_id,
    size_t parent_id_len,
    uint64_t child_handle);
BLITZ_UI_API bool blitz_ui_append_node_by_tag(
    BlitzUiBridge *bridge,
    const char *parent_tag,
    size_t parent_tag_len,
    uint64_t child_handle);
BLITZ_UI_API bool blitz_ui_insert_node_before(
    BlitzUiBridge *bridge,
    uint64_t child_handle,
    uint64_t reference_handle);
BLITZ_UI_API bool blitz_ui_set_node_attribute(
    BlitzUiBridge *bridge,
    uint64_t handle,
    const char *name,
    size_t name_len,
    const char *value,
    size_t value_len);
BLITZ_UI_API bool blitz_ui_set_node_inner_html(
    BlitzUiBridge *bridge,
    uint64_t handle,
    const char *html,
    size_t html_len);
BLITZ_UI_API bool blitz_ui_set_node_style(
    BlitzUiBridge *bridge,
    uint64_t handle,
    const char *name,
    size_t name_len,
    const char *value,
    size_t value_len);
BLITZ_UI_API bool blitz_ui_set_text_node(
    BlitzUiBridge *bridge,
    uint64_t handle,
    const char *text,
    size_t text_len);
BLITZ_UI_API bool blitz_ui_set_node_text(
    BlitzUiBridge *bridge,
    uint64_t handle,
    const char *text,
    size_t text_len);
BLITZ_UI_API bool blitz_ui_remove_node(BlitzUiBridge *bridge, uint64_t handle);
BLITZ_UI_API bool blitz_ui_set_text_by_id(
    BlitzUiBridge *bridge,
    const char *id,
    size_t id_len,
    const char *text,
    size_t text_len);
BLITZ_UI_API bool blitz_ui_set_attribute_by_id(
    BlitzUiBridge *bridge,
    const char *id,
    size_t id_len,
    const char *name,
    size_t name_len,
    const char *value,
    size_t value_len);
BLITZ_UI_API bool blitz_ui_set_inner_html_by_id(
    BlitzUiBridge *bridge,
    const char *id,
    size_t id_len,
    const char *html,
    size_t html_len);
BLITZ_UI_API bool blitz_ui_set_style_by_id(
    BlitzUiBridge *bridge,
    const char *id,
    size_t id_len,
    const char *name,
    size_t name_len,
    const char *value,
    size_t value_len);
BLITZ_UI_API bool blitz_ui_poll_resources(BlitzUiBridge *bridge);
BLITZ_UI_API double blitz_ui_render(BlitzUiBridge *bridge);
BLITZ_UI_API void blitz_ui_destroy(BlitzUiBridge *bridge);

#ifdef __cplusplus
}
#endif
