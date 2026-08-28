#pragma once

#include "mystral/js/engine.h"

#include <cstdint>

namespace mystral::webgl {
class Context;
}

namespace mystral::ui {

bool initBlitzUi(js::Engine *engine, uint32_t width, uint32_t height,
                 bool debug = false);
void processBlitzUiFrame();
bool compositeBlitzUi(webgl::Context &context);
void shutdownBlitzUi();
bool isBlitzUiActive();

} // namespace mystral::ui
