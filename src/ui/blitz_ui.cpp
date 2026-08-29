#include "mystral/ui/blitz_ui.h"
#include "mystral/webgl/context.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(MYSTRAL_HAS_BLITZ_UI)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>

namespace mystral::ui {
namespace {

using Bridge = void;
using CreateBridge = Bridge *(*)(const char *, size_t, const char *, size_t,
                                 uint32_t, uint32_t);
using SharedHandle = intptr_t (*)(const Bridge *);
using FenceValue = uint64_t (*)(const Bridge *);
using GetBoundsById = bool (*)(Bridge *, const char *, size_t, double *);
using ElementsFromPoint = size_t (*)(Bridge *, float, float, char *, size_t);
using CreateElement = uint64_t (*)(Bridge *, const char *, size_t);
using AppendNode = bool (*)(Bridge *, uint64_t, uint64_t);
using AppendNodeById = bool (*)(Bridge *, const char *, size_t, uint64_t);
using InsertNodeBefore = bool (*)(Bridge *, uint64_t, uint64_t);
using SetNodeAttribute = bool (*)(Bridge *, uint64_t, const char *, size_t,
                                  const char *, size_t);
using SetNodeText = bool (*)(Bridge *, uint64_t, const char *, size_t);
using RemoveNode = bool (*)(Bridge *, uint64_t);
using SetTextById = bool (*)(Bridge *, const char *, size_t, const char *,
                             size_t);
using SetStyleById = bool (*)(Bridge *, const char *, size_t, const char *,
                              size_t, const char *, size_t);
using PollResources = bool (*)(Bridge *);
using RenderBridge = double (*)(Bridge *);
using DestroyBridge = void (*)(Bridge *);

struct Api {
  CreateBridge create = nullptr;
  SharedHandle sharedHandle = nullptr;
  SharedHandle fenceHandle = nullptr;
  FenceValue fenceValue = nullptr;
  GetBoundsById getBoundsById = nullptr;
  ElementsFromPoint elementsFromPoint = nullptr;
  CreateElement createElement = nullptr;
  CreateElement createTextNode = nullptr;
  AppendNode appendNode = nullptr;
  AppendNodeById appendNodeById = nullptr;
  AppendNodeById appendNodeByTag = nullptr;
  InsertNodeBefore insertNodeBefore = nullptr;
  SetNodeAttribute setNodeAttribute = nullptr;
  SetNodeText setNodeInnerHtml = nullptr;
  SetNodeAttribute setNodeStyle = nullptr;
  SetNodeText setTextNode = nullptr;
  SetNodeText setNodeText = nullptr;
  RemoveNode removeNode = nullptr;
  SetTextById setTextById = nullptr;
  SetTextById setInnerHtmlById = nullptr;
  SetStyleById setAttributeById = nullptr;
  SetStyleById setStyleById = nullptr;
  PollResources pollResources = nullptr;
  RenderBridge render = nullptr;
  DestroyBridge destroy = nullptr;

  bool complete() const {
    return create && sharedHandle && fenceHandle && fenceValue &&
           getBoundsById && elementsFromPoint && createElement &&
           createTextNode && appendNode &&
           appendNodeById && appendNodeByTag && insertNodeBefore && setNodeAttribute &&
           setNodeInnerHtml && setNodeStyle && setTextNode && setNodeText &&
           removeNode &&
           setTextById &&
           setInnerHtmlById && setAttributeById && setStyleById &&
           pollResources && render && destroy;
  }
};

HMODULE g_module = nullptr;
Api g_api;
Bridge *g_bridge = nullptr;
js::Engine *g_engine = nullptr;
uint32_t g_width = 0;
uint32_t g_height = 0;
bool g_dirty = false;
bool g_debug = false;
double g_overlayContainingBlockHeight = 0.0;
ID3D11Texture2D *g_sharedTexture = nullptr;
ID3D11Fence *g_sharedFence = nullptr;
ID3D11DeviceContext4 *g_fenceContext = nullptr;
uint32_t g_glTexture = 0;

template <typename Function>
Function loadExport(const char *name) {
  return reinterpret_cast<Function>(GetProcAddress(g_module, name));
}

std::string readFile(const char *path) {
  if (!path || !*path) {
    return {};
  }
  std::ifstream input(path, std::ios::binary);
  std::ostringstream output;
  output << input.rdbuf();
  return output.str();
}

std::wstring bridgePath() {
  if (const char *configured = std::getenv("MYSTRAL_BLITZ_UI_DLL")) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, configured, -1, nullptr,
                                           0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, configured, -1, result.data(), length);
    if (!result.empty() && result.back() == L'\0') {
      result.pop_back();
    }
    return result;
  }
  wchar_t executable[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
  std::wstring result(executable, length);
  const size_t separator = result.find_last_of(L"\\/");
  result.resize(separator == std::wstring::npos ? 0 : separator + 1);
  result += L"blitz_ui_bridge.dll";
  return result;
}

bool prepareCompositor(webgl::Context &context) {
  if (g_glTexture) {
    return true;
  }
  if (!g_bridge) {
    return false;
  }
  auto *device = static_cast<ID3D11Device *>(context.nativeD3D11Device());
  if (!device) {
    return false;
  }
  ID3D11Device1 *device1 = nullptr;
  ID3D11Device5 *device5 = nullptr;
  ID3D11DeviceContext *immediateContext = nullptr;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device1))) ||
      FAILED(device->QueryInterface(IID_PPV_ARGS(&device5)))) {
    if (device1) device1->Release();
    if (device5) device5->Release();
    return false;
  }
  const HANDLE textureHandle =
      reinterpret_cast<HANDLE>(g_api.sharedHandle(g_bridge));
  const HANDLE fenceHandle =
      reinterpret_cast<HANDLE>(g_api.fenceHandle(g_bridge));
  const HRESULT textureResult = device1->OpenSharedResource1(
      textureHandle, IID_PPV_ARGS(&g_sharedTexture));
  const HRESULT fenceResult =
      device5->OpenSharedFence(fenceHandle, IID_PPV_ARGS(&g_sharedFence));
  device->GetImmediateContext(&immediateContext);
  const HRESULT contextResult = immediateContext
      ? immediateContext->QueryInterface(IID_PPV_ARGS(&g_fenceContext))
      : E_NOINTERFACE;
  if (immediateContext) immediateContext->Release();
  device1->Release();
  device5->Release();
  if (FAILED(textureResult) || FAILED(fenceResult) || FAILED(contextResult)) {
    return false;
  }
  g_glTexture = context.importD3D11Texture(g_sharedTexture);
  return g_glTexture != 0;
}

std::string argumentString(const std::vector<js::JSValueHandle> &args,
                           size_t index) {
  return index < args.size() ? g_engine->toString(args[index]) : std::string{};
}

bool createBridge(const std::string &html, const std::string &css) {
  if (g_bridge) {
    return true;
  }
  // This document is composited over the game framebuffer. Browser page
  // backgrounds sit behind the WebGL canvas and must not become an opaque UI
  // layer when rendered into the shared texture.
  const std::string overlayCss =
      css +
      "\nhtml,body{background:transparent!important;background-image:none!important;}"
      "#loadingBg,#loadingBg1,#instructionsFadeBG{display:none!important;}";
  g_bridge = g_api.create(html.data(), html.size(), overlayCss.data(),
                          overlayCss.size(), g_width, g_height);
  g_dirty = g_bridge != nullptr;
  return g_bridge != nullptr;
}

void registerBindings() {
  g_engine->setGlobalProperty(
      "__blitzUiCreate",
      g_engine->newFunction(
          "__blitzUiCreate",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            return g_engine->newBoolean(
                createBridge(argumentString(args, 0), argumentString(args, 1)));
          }));

  const auto registerIdValue = [](const char *globalName,
                                  SetTextById function) {
    g_engine->setGlobalProperty(
        globalName,
        g_engine->newFunction(
            globalName,
            [function](void *, const std::vector<js::JSValueHandle> &args) {
              if (!g_bridge) {
                return g_engine->newBoolean(false);
              }
              const std::string id = argumentString(args, 0);
              const std::string value = argumentString(args, 1);
              const bool changed = function(g_bridge, id.data(), id.size(),
                                            value.data(), value.size());
              g_dirty |= changed;
              return g_engine->newBoolean(changed);
            }));
  };
  registerIdValue("__blitzUiSetTextById", g_api.setTextById);
  registerIdValue("__blitzUiSetInnerHtmlById", g_api.setInnerHtmlById);

  g_engine->setGlobalProperty(
      "__blitzUiGetBoundsById",
      g_engine->newFunction(
          "__blitzUiGetBoundsById",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.empty()) {
              return g_engine->newNull();
            }
            const std::string id = argumentString(args, 0);
            double bounds[4] = {};
            if (!g_api.getBoundsById(g_bridge, id.data(), id.size(), bounds)) {
              return g_engine->newNull();
            }
            auto result = g_engine->newArray(4);
            for (uint32_t index = 0; index < 4; ++index) {
              g_engine->setPropertyIndex(result, index,
                                         g_engine->newNumber(bounds[index]));
            }
            return result;
          }));
  g_engine->setGlobalProperty(
      "__blitzUiElementsFromPoint",
      g_engine->newFunction(
          "__blitzUiElementsFromPoint",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newString("");
            }
            const float x = static_cast<float>(g_engine->toNumber(args[0]));
            const float y = static_cast<float>(g_engine->toNumber(args[1]));
            std::vector<char> output(4096);
            const size_t required = g_api.elementsFromPoint(
                g_bridge, x, y, output.data(), output.size());
            if (required >= output.size()) {
              output.resize(required + 1);
              g_api.elementsFromPoint(g_bridge, x, y, output.data(), output.size());
            }
            return g_engine->newString(output.data());
          }));

  const auto registerIdProperty = [](const char *globalName,
                                     SetStyleById function) {
    g_engine->setGlobalProperty(
        globalName,
        g_engine->newFunction(
            globalName,
            [function](void *, const std::vector<js::JSValueHandle> &args) {
              if (!g_bridge) {
                return g_engine->newBoolean(false);
              }
              const std::string id = argumentString(args, 0);
              const std::string name = argumentString(args, 1);
              const std::string value = argumentString(args, 2);
              const bool changed = function(
                  g_bridge, id.data(), id.size(), name.data(), name.size(),
                  value.data(), value.size());
              g_dirty |= changed;
              return g_engine->newBoolean(changed);
            }));
  };
  registerIdProperty("__blitzUiSetAttributeById", g_api.setAttributeById);
  registerIdProperty("__blitzUiSetStyleById", g_api.setStyleById);

  g_engine->setGlobalProperty(
      "__blitzUiCreateElement",
      g_engine->newFunction(
          "__blitzUiCreateElement",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge) {
              return g_engine->newNumber(0);
            }
            const std::string tagName = argumentString(args, 0);
            return g_engine->newNumber(static_cast<double>(g_api.createElement(
                g_bridge, tagName.data(), tagName.size())));
          }));
  g_engine->setGlobalProperty(
      "__blitzUiCreateTextNode",
      g_engine->newFunction(
          "__blitzUiCreateTextNode",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge) {
              return g_engine->newNumber(0);
            }
            const std::string text = argumentString(args, 0);
            return g_engine->newNumber(static_cast<double>(g_api.createTextNode(
                g_bridge, text.data(), text.size())));
          }));
  g_engine->setGlobalProperty(
      "__blitzUiAppendNode",
      g_engine->newFunction(
          "__blitzUiAppendNode",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newBoolean(false);
            }
            const auto parent =
                static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const auto child =
                static_cast<uint64_t>(g_engine->toNumber(args[1]));
            const bool changed = g_api.appendNode(g_bridge, parent, child);
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiAppendNodeById",
      g_engine->newFunction(
          "__blitzUiAppendNodeById",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newBoolean(false);
            }
            const std::string parentId = argumentString(args, 0);
            const auto handle = static_cast<uint64_t>(g_engine->toNumber(args[1]));
            const bool changed = g_api.appendNodeById(
                g_bridge, parentId.data(), parentId.size(), handle);
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiAppendNodeByTag",
      g_engine->newFunction(
          "__blitzUiAppendNodeByTag",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newBoolean(false);
            }
            const std::string parentTag = argumentString(args, 0);
            const auto handle = static_cast<uint64_t>(g_engine->toNumber(args[1]));
            const bool changed = g_api.appendNodeByTag(
                g_bridge, parentTag.data(), parentTag.size(), handle);
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiInsertNodeBefore",
      g_engine->newFunction(
          "__blitzUiInsertNodeBefore",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newBoolean(false);
            }
            const auto child = static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const auto reference = static_cast<uint64_t>(g_engine->toNumber(args[1]));
            const bool changed =
                g_api.insertNodeBefore(g_bridge, child, reference);
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiSetNodeInnerHtml",
      g_engine->newFunction(
          "__blitzUiSetNodeInnerHtml",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newBoolean(false);
            }
            const auto handle = static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const std::string html = argumentString(args, 1);
            const bool changed = g_api.setNodeInnerHtml(
                g_bridge, handle, html.data(), html.size());
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiSetNodeStyle",
      g_engine->newFunction(
          "__blitzUiSetNodeStyle",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 3) {
              return g_engine->newBoolean(false);
            }
            const auto handle = static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const std::string name = argumentString(args, 1);
            const std::string value = argumentString(args, 2);
            const bool changed = g_api.setNodeStyle(
                g_bridge, handle, name.data(), name.size(), value.data(),
                value.size());
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiSetTextNode",
      g_engine->newFunction(
          "__blitzUiSetTextNode",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newBoolean(false);
            }
            const auto handle =
                static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const std::string text = argumentString(args, 1);
            const bool changed = g_api.setTextNode(
                g_bridge, handle, text.data(), text.size());
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiSetNodeText",
      g_engine->newFunction(
          "__blitzUiSetNodeText",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 2) {
              return g_engine->newBoolean(false);
            }
            const auto handle = static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const std::string text = argumentString(args, 1);
            const bool changed = g_api.setNodeText(
                g_bridge, handle, text.data(), text.size());
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiSetNodeAttribute",
      g_engine->newFunction(
          "__blitzUiSetNodeAttribute",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.size() < 3) {
              return g_engine->newBoolean(false);
            }
            const auto handle = static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const std::string name = argumentString(args, 1);
            const std::string value = argumentString(args, 2);
            const bool changed = g_api.setNodeAttribute(
                g_bridge, handle, name.data(), name.size(), value.data(),
                value.size());
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiRemoveNode",
      g_engine->newFunction(
          "__blitzUiRemoveNode",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            if (!g_bridge || args.empty()) {
              return g_engine->newBoolean(false);
            }
            const auto handle = static_cast<uint64_t>(g_engine->toNumber(args[0]));
            const bool changed = g_api.removeNode(g_bridge, handle);
            g_dirty |= changed;
            return g_engine->newBoolean(changed);
          }));
  g_engine->setGlobalProperty(
      "__blitzUiRender",
      g_engine->newFunction(
          "__blitzUiRender",
          [](void *, const std::vector<js::JSValueHandle> &) {
            if (!g_bridge) {
              return g_engine->newNumber(-1);
            }
            g_dirty = false;
            return g_engine->newNumber(g_api.render(g_bridge));
          }));
}

} // namespace

bool initBlitzUi(js::Engine *engine, uint32_t width, uint32_t height,
                 bool debug) {
  if (!engine) {
    return false;
  }
  g_engine = engine;
  g_width = width;
  g_height = height;
  g_debug = debug;
  g_module = LoadLibraryW(bridgePath().c_str());
  if (!g_module) {
    if (g_debug) {
      std::cout << "[BlitzUI] Bridge DLL not found; integration disabled"
                << std::endl;
    }
    return true;
  }

  g_api.create = loadExport<CreateBridge>("blitz_ui_create");
  g_api.sharedHandle = loadExport<SharedHandle>("blitz_ui_shared_handle");
  g_api.fenceHandle = loadExport<SharedHandle>("blitz_ui_fence_handle");
  g_api.fenceValue = loadExport<FenceValue>("blitz_ui_fence_value");
  g_api.getBoundsById = loadExport<GetBoundsById>("blitz_ui_get_bounds_by_id");
  g_api.elementsFromPoint =
      loadExport<ElementsFromPoint>("blitz_ui_elements_from_point");
  g_api.createElement = loadExport<CreateElement>("blitz_ui_create_element");
  g_api.createTextNode =
      loadExport<CreateElement>("blitz_ui_create_text_node");
  g_api.appendNode = loadExport<AppendNode>("blitz_ui_append_node");
  g_api.appendNodeById = loadExport<AppendNodeById>("blitz_ui_append_node_by_id");
  g_api.appendNodeByTag =
      loadExport<AppendNodeById>("blitz_ui_append_node_by_tag");
  g_api.insertNodeBefore =
      loadExport<InsertNodeBefore>("blitz_ui_insert_node_before");
  g_api.setNodeAttribute =
      loadExport<SetNodeAttribute>("blitz_ui_set_node_attribute");
  g_api.setNodeInnerHtml =
      loadExport<SetNodeText>("blitz_ui_set_node_inner_html");
  g_api.setNodeStyle =
      loadExport<SetNodeAttribute>("blitz_ui_set_node_style");
  g_api.setTextNode = loadExport<SetNodeText>("blitz_ui_set_text_node");
  g_api.setNodeText = loadExport<SetNodeText>("blitz_ui_set_node_text");
  g_api.removeNode = loadExport<RemoveNode>("blitz_ui_remove_node");
  g_api.setTextById = loadExport<SetTextById>("blitz_ui_set_text_by_id");
  g_api.setInnerHtmlById =
      loadExport<SetTextById>("blitz_ui_set_inner_html_by_id");
  g_api.setAttributeById =
      loadExport<SetStyleById>("blitz_ui_set_attribute_by_id");
  g_api.setStyleById =
      loadExport<SetStyleById>("blitz_ui_set_style_by_id");
  g_api.pollResources =
      loadExport<PollResources>("blitz_ui_poll_resources");
  g_api.render = loadExport<RenderBridge>("blitz_ui_render");
  g_api.destroy = loadExport<DestroyBridge>("blitz_ui_destroy");
  if (!g_api.complete()) {
    std::cerr << "[BlitzUI] Bridge DLL exports are incomplete" << std::endl;
    return false;
  }
  registerBindings();

  const char *htmlPath = std::getenv("MYSTRAL_BLITZ_UI_HTML");
  const char *cssPath = std::getenv("MYSTRAL_BLITZ_UI_CSS");
  if (htmlPath && *htmlPath) {
    if (!createBridge(readFile(htmlPath), readFile(cssPath))) {
      std::cerr << "[BlitzUI] Could not create bridge from configured HTML"
                << std::endl;
      return false;
    }
  }
  std::cout << "[BlitzUI] Shared UI bridge initialized" << std::endl;
  return true;
}

bool processBlitzUiFrame() {
  if (g_bridge) {
    g_dirty |= g_api.pollResources(g_bridge);
    double bounds[4] = {};
    if (g_dirty && g_api.getBoundsById(g_bridge, "uiBase", 6, bounds) &&
        bounds[3] > 0.0) {
      if (std::abs(bounds[3] - g_overlayContainingBlockHeight) > 0.5) {
        g_overlayContainingBlockHeight = bounds[3];
      }
      const std::string height =
          std::to_string(g_overlayContainingBlockHeight) + "px";
      constexpr const char *containers[] = {
          "menuHolder", "mMenuHolDef", "menuHider", "mainMenuUIMount",
          "instructionHider"};
      for (const char *id : containers) {
        g_dirty |= g_api.setStyleById(g_bridge, id, std::char_traits<char>::length(id),
                                      "height", 6, height.data(), height.size());
      }
    }
  }
  if (g_bridge && g_dirty) {
    const double milliseconds = g_api.render(g_bridge);
    if (g_debug) {
      std::cout << "[BlitzUI] Rendered dirty UI in " << milliseconds << " ms"
                << std::endl;
    }
    g_dirty = false;
    return true;
  }
  return false;
}

bool compositeBlitzUi(webgl::Context &context) {
  if (!g_bridge || !prepareCompositor(context)) {
    return false;
  }
  const uint64_t fenceValue = g_api.fenceValue(g_bridge);
  if (fenceValue > 0) {
    g_fenceContext->Wait(g_sharedFence, fenceValue);
  }
  return context.compositeTexture(g_glTexture);
}

void shutdownBlitzUi() {
  if (g_fenceContext) g_fenceContext->Release();
  if (g_sharedFence) g_sharedFence->Release();
  if (g_sharedTexture) g_sharedTexture->Release();
  g_fenceContext = nullptr;
  g_sharedFence = nullptr;
  g_sharedTexture = nullptr;
  g_glTexture = 0;
  if (g_bridge && g_api.destroy) {
    g_api.destroy(g_bridge);
  }
  g_bridge = nullptr;
  g_engine = nullptr;
  g_dirty = false;
  g_overlayContainingBlockHeight = 0.0;
  // The bridge DLL owns one process-lifetime WGPU graph. Do not unload it.
}

bool isBlitzUiActive() { return g_bridge != nullptr; }

} // namespace mystral::ui

#else

namespace mystral::ui {
bool initBlitzUi(js::Engine *, uint32_t, uint32_t, bool) { return true; }
bool processBlitzUiFrame() { return false; }
bool compositeBlitzUi(webgl::Context &) { return false; }
void shutdownBlitzUi() {}
bool isBlitzUiActive() { return false; }
} // namespace mystral::ui

#endif
