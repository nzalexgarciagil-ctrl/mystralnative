#pragma once

#include <string>

namespace mystral::js {
class Engine;
}

namespace mystral::dom {

bool initBindings(js::Engine *engine, bool debug = false);
bool installDocument(js::Engine *engine, const std::string &html,
                     bool debug = false);

} // namespace mystral::dom
