#include "mystral/dom/bindings.h"

#include "mystral/dom/html_template.h"
#include "mystral/js/engine.h"

#include <iostream>
#include <string>

namespace mystral::dom {

namespace {

js::Engine *g_engine = nullptr;
bool g_debug = false;

js::JSValueHandle createJSNode(const ParsedNode &node,
                               js::JSValueHandle parent) {
  auto result = g_engine->newObject();
  g_engine->setProperty(result, "nodeType",
                        g_engine->newNumber(static_cast<int>(node.type)));
  g_engine->setProperty(result, "parentNode", parent);

  if (node.type == NodeType::Element) {
    std::string localName = node.name;
    for (char &character : localName) {
      if (character >= 'A' && character <= 'Z') {
        character = static_cast<char>(character - 'A' + 'a');
      }
    }
    g_engine->setProperty(result, "nodeName",
                          g_engine->newString(node.name.c_str()));
    g_engine->setProperty(result, "tagName",
                          g_engine->newString(node.name.c_str()));
    g_engine->setProperty(result, "localName",
                          g_engine->newString(localName.c_str()));

    auto attributes = g_engine->newObject();
    for (const auto &[name, value] : node.attributes) {
      g_engine->setProperty(attributes, name.c_str(),
                            g_engine->newString(value.c_str()));
      g_engine->setProperty(result, name.c_str(),
                            g_engine->newString(value.c_str()));
      if (name == "class") {
        g_engine->setProperty(result, "className",
                              g_engine->newString(value.c_str()));
      }
    }
    g_engine->setProperty(result, "attributes", attributes);
    g_engine->setProperty(result, "style", g_engine->newObject());
    g_engine->setProperty(result, "dataset", g_engine->newObject());
  } else if (node.type == NodeType::Text || node.type == NodeType::Comment) {
    const char *nodeName = node.type == NodeType::Text ? "#text" : "#comment";
    g_engine->setProperty(result, "nodeName", g_engine->newString(nodeName));
    g_engine->setProperty(result, "data",
                          g_engine->newString(node.text.c_str()));
    g_engine->setProperty(result, "nodeValue",
                          g_engine->newString(node.text.c_str()));
    g_engine->setProperty(result, "textContent",
                          g_engine->newString(node.text.c_str()));
  } else {
    g_engine->setProperty(result, "nodeName",
                          g_engine->newString("#document-fragment"));
  }

  auto childNodes = g_engine->newArray(node.children.size());
  auto children = g_engine->newArray();
  uint32_t elementIndex = 0;
  for (uint32_t index = 0; index < node.children.size(); ++index) {
    auto child = createJSNode(*node.children[index], result);
    g_engine->setPropertyIndex(childNodes, index, child);
    if (node.children[index]->type == NodeType::Element) {
      g_engine->setPropertyIndex(children, elementIndex++, child);
    }
  }
  g_engine->setProperty(result, "childNodes", childNodes);
  g_engine->setProperty(result, "children", children);
  g_engine->setProperty(result, "childElementCount",
                        g_engine->newNumber(elementIndex));
  return result;
}

} // namespace

bool initBindings(js::Engine *engine, bool debug) {
  if (!engine) {
    return false;
  }
  g_engine = engine;
  g_debug = debug;

  engine->setGlobalProperty(
      "__parseHTMLDocument",
      engine->newFunction(
          "__parseHTMLDocument",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            const std::string html =
                args.empty() ? "" : g_engine->toString(args[0]);
            std::string error;
            auto tree = parseHTMLDocument(html, error);
            if (!tree) {
              g_engine->throwException(error.c_str());
              return g_engine->newNull();
            }

            auto root = createJSNode(*tree, g_engine->newNull());
            g_engine->setProperty(root, "__mystralStaticDocument",
                                  g_engine->newBoolean(true));
            auto hydrate =
                g_engine->getGlobalProperty("__mystralHydrateDOMTree");
            if (g_engine->isFunction(hydrate)) {
              return g_engine->call(hydrate, g_engine->newUndefined(), {root});
            }
            return root;
          }));

  engine->setGlobalProperty(
      "__parseHTMLTemplate",
      engine->newFunction(
          "__parseHTMLTemplate",
          [](void *, const std::vector<js::JSValueHandle> &args) {
            const std::string html =
                args.empty() ? "" : g_engine->toString(args[0]);
            std::string error;
            auto tree = parseHTMLTemplate(html, error);
            if (!tree) {
              g_engine->throwException(error.c_str());
              return g_engine->newNull();
            }

            auto root = createJSNode(*tree, g_engine->newNull());
            auto hydrate =
                g_engine->getGlobalProperty("__mystralHydrateDOMTree");
            if (g_engine->isFunction(hydrate)) {
              return g_engine->call(hydrate, g_engine->newUndefined(), {root});
            }
            return root;
          }));

  const bool initialized = engine->evalScript(R"JS(
if (typeof globalThis.Node === 'undefined') globalThis.Node = class Node {};
if (typeof globalThis.Element === 'undefined') globalThis.Element = class Element extends Node {};
if (typeof globalThis.HTMLElement === 'undefined') globalThis.HTMLElement = class HTMLElement extends Element {};
if (typeof globalThis.Text === 'undefined') globalThis.Text = class Text extends Node {};
if (typeof globalThis.Comment === 'undefined') globalThis.Comment = class Comment extends Node {};
if (typeof globalThis.DocumentFragment === 'undefined') globalThis.DocumentFragment = class DocumentFragment extends Node {};
if (typeof globalThis.Event === 'undefined') {
    globalThis.Event = class Event {
        constructor(type, init = {}) {
            this.type = String(type);
            this.bubbles = Boolean(init.bubbles);
            this.cancelable = Boolean(init.cancelable);
            this.composed = Boolean(init.composed);
            this.defaultPrevented = false;
            this.cancelBubble = false;
            this.cancelImmediate = false;
            this.target = null;
            this.currentTarget = null;
            this.timeStamp = performance.now();
        }
        preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
        stopPropagation() { this.cancelBubble = true; }
        stopImmediatePropagation() { this.cancelBubble = true; this.cancelImmediate = true; }
    };
}
if (typeof globalThis.CustomEvent === 'undefined') {
    globalThis.CustomEvent = class CustomEvent extends Event {
        constructor(type, init = {}) {
            super(type, init);
            this.detail = init.detail === undefined ? null : init.detail;
        }
    };
}
if (typeof globalThis.queueMicrotask === 'undefined') {
    const resolvedMicrotaskPromise = Promise.resolve();
    globalThis.queueMicrotask = callback => {
        if (typeof callback !== 'function') throw new TypeError('queueMicrotask callback must be a function');
        resolvedMicrotaskPromise.then(callback).catch(error => setTimeout(() => { throw error; }, 0));
    };
}

const activeMutationObservers = new Set();
const isObservedDescendant = (target, observedTarget) => {
    for (let current = target; current; current = current.parentNode) {
        if (current === observedTarget) return true;
    }
    return false;
};
const queueDOMMutation = record => {
    for (const observer of activeMutationObservers) {
        for (const registration of observer._registrations) {
            const options = registration.options;
            if (record.target !== registration.target &&
                !(options.subtree && isObservedDescendant(record.target, registration.target))) continue;
            if (record.type === 'attributes' && !options.attributes) continue;
            if (record.type === 'childList' && !options.childList) continue;
            if (record.type === 'characterData' && !options.characterData) continue;
            if (record.type === 'attributes' && options.attributeFilter &&
                !options.attributeFilter.map(String).includes(record.attributeName)) continue;
            observer._records.push({
                addedNodes: [], removedNodes: [], previousSibling: null, nextSibling: null,
                attributeName: null, attributeNamespace: null, oldValue: null,
                ...record,
                oldValue: (record.type === 'attributes' && options.attributeOldValue) ||
                          (record.type === 'characterData' && options.characterDataOldValue)
                    ? record.oldValue : null
            });
            observer._schedule();
            break;
        }
    }
};
if (typeof globalThis.MutationObserver === 'undefined') {
    globalThis.MutationObserver = class MutationObserver {
        constructor(callback) {
            if (typeof callback !== 'function') throw new TypeError('MutationObserver callback must be a function');
            this._callback = callback;
            this._registrations = [];
            this._records = [];
            this._scheduled = false;
        }
        observe(target, options = {}) {
            if (!target || typeof target !== 'object') throw new TypeError('MutationObserver target must be a Node');
            options = { ...options };
            if (options.attributeOldValue || options.attributeFilter) options.attributes ??= true;
            if (options.characterDataOldValue) options.characterData ??= true;
            if (!options.attributes && !options.childList && !options.characterData) {
                throw new TypeError('MutationObserver options must enable at least one mutation type');
            }
            const existing = this._registrations.find(entry => entry.target === target);
            if (existing) existing.options = options;
            else this._registrations.push({ target, options });
            activeMutationObservers.add(this);
        }
        disconnect() {
            this._registrations.length = 0;
            this._records.length = 0;
            activeMutationObservers.delete(this);
        }
        takeRecords() { return this._records.splice(0); }
        _schedule() {
            if (this._scheduled) return;
            this._scheduled = true;
            queueMicrotask(() => {
                this._scheduled = false;
                const records = this.takeRecords();
                if (records.length) this._callback(records, this);
            });
        }
    };
}

const nodePrototypeFor = node => {
    if (node.nodeType === 1) return HTMLElement.prototype;
    if (node.nodeType === 3) return Text.prototype;
    if (node.nodeType === 8) return Comment.prototype;
    return DocumentFragment.prototype;
};

const cloneDOMNode = (node, deep = false) => {
    const clone = Object.create(nodePrototypeFor(node));
    for (const key of ['nodeType', 'nodeName', 'tagName', 'localName', 'data', 'nodeValue', 'textContent', 'id', 'className']) {
        if (key in node) clone[key] = node[key];
    }
    clone.attributes = { ...(node.attributes || {}) };
    clone.style = { ...(node.style || {}) };
    clone.dataset = { ...(node.dataset || {}) };
    clone.childNodes = [];
    clone.children = [];
    clone.parentNode = null;
    if (deep) {
        for (const child of node.childNodes || []) {
            const childClone = cloneDOMNode(child, true);
            childClone.parentNode = clone;
            clone.childNodes.push(childClone);
            if (childClone.nodeType === 1) clone.children.push(childClone);
        }
    }
    return installDOMMethods(clone);
};
)JS" R"JS(
const installDOMMethods = (node, suppressBridge = false) => {
    Object.setPrototypeOf(node, nodePrototypeFor(node));
    node.childNodes ||= [];
    node.children ||= [];
    if (node.__mystralDomInstalled) return node;
    Object.defineProperty(node, '__mystralDomInstalled', { value: true });
    suppressBridge ||= Boolean(node.__mystralStaticDocument);
    if (!suppressBridge && !node.__blitzHandle) {
        if (node.nodeType === 1 && typeof __blitzUiCreateElement === 'function') {
            node.__blitzHandle = __blitzUiCreateElement(node.localName || node.tagName || 'div');
            for (const [name, value] of Object.entries(node.attributes || {})) {
                __blitzUiSetNodeAttribute?.(node.__blitzHandle, name, String(value));
            }
        } else if (node.nodeType === 3 && typeof __blitzUiCreateTextNode === 'function') {
            node.__blitzHandle = __blitzUiCreateTextNode(String(node.data || ''));
        }
    }
    const bridgeId = () => String(node.id || node.attributes?.id || '');
    const bridgeHandle = () => Number(node.__blitzHandle || 0);
    const exposeNamedElement = candidate => {
        if (!candidate) return;
        const id = String(candidate.id || candidate.attributes?.id || '');
        if (id && !(id in globalThis)) globalThis[id] = candidate;
        for (const child of candidate.childNodes || []) exposeNamedElement(child);
    };
    const hideNamedElement = candidate => {
        if (!candidate) return;
        const id = String(candidate.id || candidate.attributes?.id || '');
        if (id && globalThis[id] === candidate) delete globalThis[id];
        for (const child of candidate.childNodes || []) hideNamedElement(child);
    };
    exposeNamedElement(node);
    node.ownerDocument = document;
    if (node.assignedSlot === undefined) node.assignedSlot = null;
    if (node.nodeType === 1 && String(node.localName || '').toLowerCase() === 'canvas' &&
        typeof __mystralRequestPointerLock === 'function') {
        node.requestPointerLock ||= function(options) {
            return __mystralRequestPointerLock(this, options);
        };
    }
    node.getRootNode = function() {
        let root = this;
        while (root.parentNode) root = root.parentNode;
        return root === document.documentElement || root === document.body ? document : root;
    };
    const matchesSelector = (candidate, selector) => {
        if (!candidate || candidate.nodeType !== 1) return false;
        selector = String(selector).trim();
        if (selector.startsWith('#')) return String(candidate.id || '') === selector.slice(1);
        if (selector.startsWith('.')) return candidate.classList?.contains(selector.slice(1)) || false;
        return String(candidate.tagName || candidate.nodeName || '').toLowerCase() === selector.toLowerCase();
    };
    node.matches = function(selector) { return matchesSelector(this, selector); };
    node.querySelectorAll = function(selector) {
        const matches = [];
        const visit = candidate => {
            for (const child of candidate.childNodes || []) {
                if (matchesSelector(child, selector)) matches.push(child);
                visit(child);
            }
        };
        visit(this);
        return matches;
    };
    node.querySelector = function(selector) { return this.querySelectorAll(selector)[0] || null; };
    node.contains = function(candidate) {
        for (let current = candidate; current; current = current.parentNode) {
            if (current === this) return true;
        }
        return false;
    };
    const eventListeners = new Map();
    node.addEventListener = function(type, callback, options) {
        if (typeof callback !== 'function' && typeof callback?.handleEvent !== 'function') return;
        type = String(type);
        const listeners = eventListeners.get(type) || [];
        if (!listeners.some(listener => listener.callback === callback)) {
            listeners.push({ callback, once: Boolean(typeof options === 'object' && options?.once) });
            eventListeners.set(type, listeners);
        }
    };
    node.removeEventListener = function(type, callback) {
        type = String(type);
        const listeners = eventListeners.get(type) || [];
        eventListeners.set(type, listeners.filter(listener => listener.callback !== callback));
    };
    node.dispatchEvent = function(event) {
        if (!event || !event.type) throw new TypeError('Event with a type is required');
        try { Object.defineProperty(event, 'target', { configurable: true, value: event.target || this }); } catch (_) {}
        try { Object.defineProperty(event, 'currentTarget', { configurable: true, value: this }); } catch (_) {}
        const listeners = [...(eventListeners.get(String(event.type)) || [])];
        for (const listener of listeners) {
            if (typeof listener.callback === 'function') listener.callback.call(this, event);
            else listener.callback.handleEvent(event);
            if (listener.once) this.removeEventListener(event.type, listener.callback);
            if (event.cancelImmediate) break;
        }
        const handler = this[`on${event.type}`];
        if (!event.cancelImmediate && typeof handler === 'function') handler.call(this, event);
        if (event.bubbles && !event.cancelBubble && this.parentNode?.dispatchEvent) {
            this.parentNode.dispatchEvent(event);
        }
        return !event.defaultPrevented;
    };
    Object.defineProperty(node, '__mystralDispatchEvent', {
        configurable: false,
        enumerable: false,
        writable: false,
        value: node.dispatchEvent
    });
    Object.defineProperty(node, '__mystralEventListenerTypes', {
        configurable: false,
        enumerable: false,
        get() { return [...eventListeners.keys()]; }
    });
    node.click = function() {
        const event = typeof MouseEvent === 'function'
            ? new MouseEvent('click', { bubbles: true, cancelable: true })
            : { type: 'click', bubbles: true, cancelable: true };
        return this.dispatchEvent(event);
    };
    node.animate = function(keyframes, options = {}) {
        if (typeof options === 'number') options = { duration: options };
        const frames = Array.isArray(keyframes) ? keyframes : [keyframes || {}];
        const duration = Math.max(0, Number(options.duration) || 0);
        const delay = Math.max(0, Number(options.delay) || 0);
        let startedAt = performance.now() + delay;
        let timer = null;
        let settled = false;
        let resolveFinished;
        const finished = new Promise(resolve => { resolveFinished = resolve; });
        const applyFrame = frame => {
            if (!frame || !node.style) return;
            for (const [name, value] of Object.entries(frame)) {
                if (!['offset', 'easing', 'composite'].includes(name)) node.style[name] = value;
            }
        };
        const animation = {
            onfinish: null,
            oncancel: null,
            playState: delay > 0 ? 'pending' : 'running',
            playbackRate: 1,
            finished,
            cancel() {
                if (timer !== null) clearTimeout(timer);
                this.playState = 'idle';
                if (!settled) { settled = true; resolveFinished(this); }
                if (typeof this.oncancel === 'function') this.oncancel({ type: 'cancel', target: this });
            },
            finish() {
                if (timer !== null) clearTimeout(timer);
                applyFrame(frames[frames.length - 1]);
                this.playState = 'finished';
                if (!settled) { settled = true; resolveFinished(this); }
                if (typeof this.onfinish === 'function') this.onfinish({ type: 'finish', target: this });
            },
            play() { if (this.playState !== 'finished') this.playState = 'running'; },
            pause() { this.playState = 'paused'; }
        };
        Object.defineProperty(animation, 'currentTime', {
            configurable: true,
            get() {
                if (this.playState === 'finished') return duration;
                if (this.playState === 'idle') return null;
                return Math.max(0, Math.min(duration, performance.now() - startedAt));
            },
            set(value) { startedAt = performance.now() - Math.max(0, Number(value) || 0); }
        });
        if (options.fill === 'backwards' || options.fill === 'both') applyFrame(frames[0]);
        timer = setTimeout(() => animation.finish(), delay + duration);
        return animation;
    };
    node.scroll = function(optionsOrX = 0, y = 0) {
        const options = typeof optionsOrX === 'object'
            ? optionsOrX
            : { left: Number(optionsOrX) || 0, top: Number(y) || 0 };
        this.scrollLeft = Number(options.left) || 0;
        this.scrollTop = Number(options.top) || 0;
        this.dispatchEvent({ type: 'scroll', target: this });
    };
    node.scrollTo = node.scroll;
    node.scrollBy = function(optionsOrX = 0, y = 0) {
        const options = typeof optionsOrX === 'object'
            ? optionsOrX
            : { left: Number(optionsOrX) || 0, top: Number(y) || 0 };
        this.scroll({
            left: (Number(this.scrollLeft) || 0) + (Number(options.left) || 0),
            top: (Number(this.scrollTop) || 0) + (Number(options.top) || 0)
        });
    };
    node.focus = function() { document.activeElement = this; this.dispatchEvent({ type: 'focus' }); };
    node.blur = function() {
        if (document.activeElement === this) document.activeElement = null;
        this.dispatchEvent({ type: 'blur' });
    };
)JS" R"JS(
    node.appendChild = function(child) {
        if (!child) return child;
        if (child.nodeType === 11) {
            const children = [...(child.childNodes || [])];
            for (const fragmentChild of children) this.appendChild(fragmentChild);
            return child;
        }
        if (child.parentNode?.removeChild) {
            child.__blitzMoving = true;
            child.parentNode.removeChild(child);
            child.__blitzMoving = false;
        }
        const previousSibling = this.childNodes[this.childNodes.length - 1] || null;
        child.parentNode = this;
        this.childNodes.push(child);
        if (child.nodeType === 1) this.children.push(child);
        exposeNamedElement(child);
        queueDOMMutation({
            type: 'childList', target: this, addedNodes: [child], removedNodes: [],
            previousSibling, nextSibling: null
        });
        const parentId = String(this.id || this.attributes?.id || '');
        if (this.__blitzHandle && child.__blitzHandle && typeof __blitzUiAppendNode === 'function') {
            __blitzUiAppendNode(this.__blitzHandle, child.__blitzHandle);
        } else if (parentId && child.__blitzHandle && typeof __blitzUiAppendNodeById === 'function') {
            __blitzUiAppendNodeById(parentId, child.__blitzHandle);
        } else if (child.__blitzHandle && ['head', 'body'].includes(String(this.localName || '').toLowerCase()) && typeof __blitzUiAppendNodeByTag === 'function') {
            __blitzUiAppendNodeByTag(this.localName, child.__blitzHandle);
        }
        return child;
    };
    node.append = function(...children) { for (const child of children) this.appendChild(child); };
    node.insertBefore = function(child, reference) {
        if (!reference) return this.appendChild(child);
        if (child?.nodeType === 11) {
            const children = [...(child.childNodes || [])];
            for (const fragmentChild of children) this.insertBefore(fragmentChild, reference);
            return child;
        }
        const index = this.childNodes.indexOf(reference);
        if (index < 0) return this.appendChild(child);
        if (child.parentNode?.removeChild) {
            child.__blitzMoving = true;
            child.parentNode.removeChild(child);
            child.__blitzMoving = false;
        }
        const previousSibling = this.childNodes[index - 1] || null;
        child.parentNode = this;
        this.childNodes.splice(index, 0, child);
        exposeNamedElement(child);
        queueDOMMutation({
            type: 'childList', target: this, addedNodes: [child], removedNodes: [],
            previousSibling, nextSibling: reference
        });
        if (child.nodeType === 1) {
            const elementIndex = this.childNodes.slice(0, index).filter(node => node.nodeType === 1).length;
            this.children.splice(elementIndex, 0, child);
        }
        let inserted = false;
        if (child.__blitzHandle && reference.__blitzHandle && typeof __blitzUiInsertNodeBefore === 'function') {
            inserted = __blitzUiInsertNodeBefore(child.__blitzHandle, reference.__blitzHandle);
        }
        if (!inserted && this.__blitzHandle && child.__blitzHandle && typeof __blitzUiAppendNode === 'function') {
            __blitzUiAppendNode(this.__blitzHandle, child.__blitzHandle);
        } else if (!inserted) {
            const parentId = String(this.id || this.attributes?.id || '');
            if (parentId && child.__blitzHandle && typeof __blitzUiAppendNodeById === 'function') {
                __blitzUiAppendNodeById(parentId, child.__blitzHandle);
            } else if (child.__blitzHandle && ['head', 'body'].includes(String(this.localName || '').toLowerCase()) && typeof __blitzUiAppendNodeByTag === 'function') {
                __blitzUiAppendNodeByTag(this.localName, child.__blitzHandle);
            }
        }
        return child;
    };
    node.removeChild = function(child) {
        const index = this.childNodes.indexOf(child);
        const previousSibling = index > 0 ? this.childNodes[index - 1] : null;
        const nextSibling = index >= 0 ? this.childNodes[index + 1] || null : null;
        this.childNodes = this.childNodes.filter(value => value !== child);
        this.children = this.children.filter(value => value !== child);
        if (child && !child.__blitzMoving && child.__blitzHandle && typeof __blitzUiRemoveNode === 'function') {
            __blitzUiRemoveNode(child.__blitzHandle);
            child.__blitzHandle = 0;
        }
        if (child) {
            hideNamedElement(child);
            child.parentNode = null;
            if (index >= 0) {
                queueDOMMutation({
                    type: 'childList', target: this, addedNodes: [], removedNodes: [child],
                    previousSibling, nextSibling
                });
            }
        }
        return child;
    };
    node.remove = function() { this.parentNode?.removeChild?.(this); };
    node.before = function(...nodes) {
        if (!this.parentNode) return;
        for (const value of nodes) this.parentNode.insertBefore(value, this);
    };
    node.after = function(...nodes) {
        if (!this.parentNode) return;
        const siblings = this.parentNode.childNodes;
        let reference = siblings[siblings.indexOf(this) + 1] || null;
        for (const value of nodes) {
            this.parentNode.insertBefore(value, reference);
            reference = siblings[siblings.indexOf(value) + 1] || null;
        }
    };
    node.replaceWith = function(...nodes) {
        if (!this.parentNode) return;
        const parent = this.parentNode;
        for (const value of nodes) parent.insertBefore(value, this);
        parent.removeChild(this);
    };
    if (node.nodeType === 3 || node.nodeType === 8) {
        let currentData = String(node.data || '');
        Object.defineProperty(node, 'data', {
            configurable: true,
            get() { return currentData; },
            set(value) {
                const oldValue = currentData;
                currentData = String(value);
                if (node.__blitzHandle && typeof __blitzUiSetTextNode === 'function') {
                    __blitzUiSetTextNode(node.__blitzHandle, currentData);
                }
                queueDOMMutation({ type: 'characterData', target: node, oldValue });
            }
        });
        Object.defineProperty(node, 'nodeValue', {
            configurable: true,
            get() { return currentData; },
            set(value) { node.data = value; }
        });
        Object.defineProperty(node, 'textContent', {
            configurable: true,
            get() { return currentData; },
            set(value) { node.data = value; }
        });
    }
)JS" R"JS(
    node.insertAdjacentElement = function(position, element) {
        position = String(position).toLowerCase();
        if (position === 'beforebegin') {
            if (!this.parentNode) return null;
            this.parentNode.insertBefore(element, this);
        } else if (position === 'afterbegin') {
            this.insertBefore(element, this.firstChild);
        } else if (position === 'beforeend') {
            this.appendChild(element);
        } else if (position === 'afterend') {
            if (!this.parentNode) return null;
            this.parentNode.insertBefore(element, this.nextSibling);
        } else {
            throw new TypeError('Invalid insertAdjacentElement position');
        }
        return element;
    };
    node.insertAdjacentText = function(position, text) {
        this.insertAdjacentElement(position, document.createTextNode(String(text)));
    };
    node.insertAdjacentHTML = function(position, html) {
        const fragment = __parseHTMLTemplate(String(html));
        const nodes = [...(fragment?.childNodes || [])];
        if (position === 'afterbegin' || position === 'afterend') nodes.reverse();
        for (const child of nodes) this.insertAdjacentElement(position, child);
    };
    node.cloneNode = function(deep = false) { return cloneDOMNode(this, deep); };
    if (node.nodeType === 1) {
        let currentId = String(node.id || node.attributes?.id || '');
        let currentClass = String(node.className || node.attributes?.class || '');
        const mirrorAttribute = function(name, value, previousId = currentId) {
            if (bridgeHandle() && typeof __blitzUiSetNodeAttribute === 'function') {
                __blitzUiSetNodeAttribute(bridgeHandle(), name, value);
            } else if (previousId && typeof __blitzUiSetAttributeById === 'function') {
                __blitzUiSetAttributeById(previousId, name, value);
            }
        };
        node.setAttribute = function(name, value) {
            name = String(name);
            value = String(value);
            const previousId = currentId;
            const oldValue = this.attributes[name] ?? null;
            this.attributes[name] = value;
            mirrorAttribute(name, value, previousId);
            if (name === 'id') {
                if (previousId && globalThis[previousId] === this) delete globalThis[previousId];
                currentId = value;
                exposeNamedElement(this);
            } else if (name === 'class') currentClass = value;
            else if (name === 'style' && this.style && typeof this.style === 'object') {
                for (const declaration of value.split(';')) {
                    const separator = declaration.indexOf(':');
                    if (separator < 0) continue;
                    const property = declaration.slice(0, separator).trim();
                    if (property) this.style.setProperty(property, declaration.slice(separator + 1).trim());
                }
            } else this[name] = value;
            queueDOMMutation({ type: 'attributes', target: this, attributeName: name, oldValue });
        };
        node.getAttribute = function(name) { return this.attributes[name] ?? null; };
        node.removeAttribute = function(name) {
            name = String(name);
            const previousId = currentId;
            const oldValue = this.attributes[name] ?? null;
            if (oldValue === null) return;
            delete this.attributes[name];
            mirrorAttribute(name, '', previousId);
            if (name === 'id') {
                if (previousId && globalThis[previousId] === this) delete globalThis[previousId];
                currentId = '';
            } else if (name === 'class') currentClass = '';
            else delete this[name];
            queueDOMMutation({ type: 'attributes', target: this, attributeName: name, oldValue });
        };
        Object.defineProperty(node, 'id', {
            configurable: true,
            get() { return currentId; },
            set(value) { this.setAttribute('id', value); }
        });
        Object.defineProperty(node, 'className', {
            configurable: true,
            get() { return currentClass; },
            set(value) { this.setAttribute('class', value); }
        });
        const classTokens = () => currentClass.trim() ? currentClass.trim().split(/\s+/) : [];
        node.classList = {
            add(...tokens) {
                const next = new Set(classTokens());
                for (const token of tokens) next.add(String(token));
                node.className = [...next].join(' ');
            },
            remove(...tokens) {
                const removed = new Set(tokens.map(String));
                node.className = classTokens().filter(token => !removed.has(token)).join(' ');
            },
            toggle(token, force) {
                token = String(token);
                const contains = this.contains(token);
                const shouldContain = force === undefined ? !contains : Boolean(force);
                if (shouldContain && !contains) this.add(token);
                else if (!shouldContain && contains) this.remove(token);
                return shouldContain;
            },
            contains(token) { return classTokens().includes(String(token)); },
            replace(oldToken, newToken) {
                if (!this.contains(oldToken)) return false;
                this.remove(oldToken);
                this.add(newToken);
                return true;
            },
            item(index) { return classTokens()[Number(index)] || null; },
            get length() { return classTokens().length; },
            get value() { return currentClass; },
            toString() { return currentClass; },
            [Symbol.iterator]() { return classTokens()[Symbol.iterator](); }
        };
        let currentText = String(node.textContent || '');
        Object.defineProperty(node, 'textContent', {
            configurable: true,
            get() {
                return node.childNodes.length
                    ? node.childNodes.map(child => child.textContent || child.data || '').join('')
                    : currentText;
            },
            set(value) {
                currentText = String(value);
                const removedNodes = [...node.childNodes];
                for (const child of removedNodes) hideNamedElement(child);
                node.childNodes = [];
                node.children = [];
                const addedNodes = [];
                if (currentText) {
                    const child = document.createTextNode(currentText);
                    child.parentNode = node;
                    node.childNodes.push(child);
                    addedNodes.push(child);
                }
                queueDOMMutation({
                    type: 'childList', target: node, addedNodes, removedNodes,
                    previousSibling: null, nextSibling: null
                });
                if (bridgeHandle() && typeof __blitzUiSetNodeText === 'function') {
                    __blitzUiSetNodeText(bridgeHandle(), currentText);
                } else if (bridgeId() && typeof __blitzUiSetTextById === 'function') {
                    __blitzUiSetTextById(bridgeId(), currentText);
                }
            }
        });
        let currentHtml = String(node.__innerHTML || '');
        Object.defineProperty(node, 'innerHTML', {
            configurable: true,
            get() { return currentHtml; },
            set(value) {
                currentHtml = String(value);
                node.__innerHTML = currentHtml;
                const fragment = __parseHTMLTemplate(currentHtml);
                const removedNodes = [...(node.childNodes || [])];
                for (const child of removedNodes) hideNamedElement(child);
                node.childNodes = [...(fragment?.childNodes || [])];
                node.children = node.childNodes.filter(child => child.nodeType === 1);
                for (const child of node.childNodes) child.parentNode = node;
                for (const child of node.childNodes) exposeNamedElement(child);
                queueDOMMutation({
                    type: 'childList', target: node, addedNodes: [...node.childNodes], removedNodes,
                    previousSibling: null, nextSibling: null
                });
                if (bridgeHandle() && typeof __blitzUiSetNodeInnerHtml === 'function') {
                    __blitzUiSetNodeInnerHtml(bridgeHandle(), currentHtml);
                } else if (bridgeId() && typeof __blitzUiSetInnerHtmlById === 'function') {
                    __blitzUiSetInnerHtmlById(bridgeId(), currentHtml);
                }
            }
        });
        const styleTarget = node.style && typeof node.style === 'object' ? node.style : {};
        for (const declaration of String(node.attributes?.style || '').split(';')) {
            const separator = declaration.indexOf(':');
            if (separator < 0) continue;
            const name = declaration.slice(0, separator).trim();
            const value = declaration.slice(separator + 1).trim();
            if (!name) continue;
            styleTarget[name] = value;
            styleTarget[name.replace(/-([a-z])/g, (_, letter) => letter.toUpperCase())] = value;
        }
        const mirrorStyle = function(name, value) {
            if (bridgeHandle() && typeof __blitzUiSetNodeStyle === 'function') {
                __blitzUiSetNodeStyle(bridgeHandle(), name, value);
            } else if (bridgeId() && typeof __blitzUiSetStyleById === 'function') {
                __blitzUiSetStyleById(bridgeId(), name, value);
            }
        };
        styleTarget.setProperty = function(name, value) {
            node.style[String(name)] = String(value);
        };
        styleTarget.removeProperty = function(name) {
            name = String(name);
            if (!(name in styleTarget)) return '';
            const previous = styleTarget[name] || '';
            delete styleTarget[name];
            mirrorStyle(name, '');
            return previous;
        };
        node.style = new Proxy(styleTarget, {
            set(target, name, value) {
                if (typeof name !== 'string' || name === 'setProperty' || name === 'removeProperty') {
                    target[name] = value;
                    return true;
                }
                const normalized = String(value);
                if (target[name] === normalized) return true;
                target[name] = normalized;
                mirrorStyle(name, normalized);
                return true;
            }
        });
    }
    for (const child of node.childNodes) {
        installDOMMethods(child, suppressBridge);
        child.parentNode = node;
        if (!suppressBridge && node.__blitzHandle && child.__blitzHandle &&
            typeof __blitzUiAppendNode === 'function') {
            __blitzUiAppendNode(node.__blitzHandle, child.__blitzHandle);
        }
    }
    node.children = node.childNodes.filter(child => child.nodeType === 1);
    return node;
};

globalThis.__mystralHydrateDOMTree = installDOMMethods;
globalThis.__mystralWrapCreateElement = () => {
    if (typeof document.createElement !== 'function' || document.createElement.__mystralDomWrapper) return;
    const nativeCreateElement = document.createElement.bind(document);
    const wrappedCreateElement = tagName => {
        const element = nativeCreateElement(tagName);
        return String(tagName).toLowerCase() === 'canvas'
            ? installDOMMethods(element)
            : element;
    };
    Object.defineProperty(wrappedCreateElement, '__mystralDomWrapper', { value: true });
    document.createElement = wrappedCreateElement;
    document.createElementNS = (_namespace, tagName) => document.createElement(tagName);
};
__mystralWrapCreateElement();
)JS" R"JS(
document.createTextNode ||= value => installDOMMethods({
    nodeType: 3,
    nodeName: '#text',
    data: String(value),
    nodeValue: String(value),
    textContent: String(value),
    childNodes: [],
    children: [],
    parentNode: null
});
document.createComment ||= value => installDOMMethods({
    nodeType: 8,
    nodeName: '#comment',
    data: String(value),
    nodeValue: String(value),
    textContent: String(value),
    childNodes: [],
    children: [],
    parentNode: null
});
document.createDocumentFragment ||= () => installDOMMethods({
    nodeType: 11,
    nodeName: '#document-fragment',
    childNodes: [],
    children: [],
    parentNode: null
});
document.importNode ||= (node, deep = false) => node.cloneNode(Boolean(deep));

if (!Object.getOwnPropertyDescriptor(Node.prototype, 'firstChild')) {
    Object.defineProperties(Node.prototype, {
        firstChild: { get() { return this.childNodes?.[0] || null; } },
        lastChild: { get() { return this.childNodes?.[this.childNodes.length - 1] || null; } },
        nextSibling: { get() {
            const siblings = this.parentNode?.childNodes || [];
            const index = siblings.indexOf(this);
            return index >= 0 ? siblings[index + 1] || null : null;
        } },
        previousSibling: { get() {
            const siblings = this.parentNode?.childNodes || [];
            const index = siblings.indexOf(this);
            return index > 0 ? siblings[index - 1] : null;
        } },
        firstElementChild: { get() { return this.children?.[0] || null; } },
        lastElementChild: { get() { return this.children?.[this.children.length - 1] || null; } }
    });
}

if (typeof globalThis.HTMLTemplateElement === 'undefined') {
    globalThis.HTMLTemplateElement = class HTMLTemplateElement extends HTMLElement {
        get innerHTML() { return this.__innerHTML || ''; }
        set innerHTML(value) {
            this.__innerHTML = String(value);
            this.content = __parseHTMLTemplate(this.__innerHTML);
        }
    };
}
globalThis.__mystralSetTemplatePrototype = value => {
    Object.setPrototypeOf(value, HTMLTemplateElement.prototype);
    value.content ||= __parseHTMLTemplate('');
    return value;
};

const walkDOMTree = (root, visitor) => {
    const results = [];
    const visit = node => {
        if (!node) return;
        if (visitor(node)) results.push(node);
        for (const child of node.childNodes || []) visit(child);
    };
    visit(root);
    return results;
};

const textContentOf = node => {
    if (!node) return '';
    if (node.nodeType === 3 || node.nodeType === 8) return String(node.data || '');
    return (node.childNodes || []).map(textContentOf).join('');
};

globalThis.__mystralInstallHTMLDocument = html => {
    __mystralWrapCreateElement();
    const root = __parseHTMLDocument(String(html));
    if (!root || String(root.tagName).toUpperCase() !== 'HTML') return false;

    const head = root.children.find(node => String(node.tagName).toUpperCase() === 'HEAD') || null;
    const body = root.children.find(node => String(node.tagName).toUpperCase() === 'BODY') || null;
    if (!head || !body) return false;

    const canvases = walkDOMTree(root, node =>
        node.nodeType === 1 && String(node.tagName).toUpperCase() === 'CANVAS');
    for (let index = 0; index < canvases.length; ++index) {
        const parsedCanvas = canvases[index];
        const replacement = index === 0 && globalThis.canvas
            ? globalThis.canvas
            : document.createElement('canvas');
        replacement.nodeType ||= 1;
        replacement.nodeName ||= 'CANVAS';
        replacement.tagName ||= 'CANVAS';
        replacement.localName ||= 'canvas';
        replacement.attributes ||= {};
        replacement.childNodes ||= [];
        replacement.children ||= [];
        replacement.dataset ||= {};
        replacement.style ||= {};
        replacement.style.setProperty ||= function(name, value) {
            this[String(name)] = String(value);
        };
        replacement.style.removeProperty ||= function(name) {
            const key = String(name);
            const previous = this[key] || '';
            delete this[key];
            return previous;
        };
        replacement.style.getPropertyValue ||= function(name) {
            return this[String(name)] || '';
        };
        for (const [name, value] of Object.entries(parsedCanvas.attributes || {})) {
            replacement.attributes[name] = String(value);
            if (name === 'id') replacement.id = String(value);
            else if (name === 'class') replacement.className = String(value);
            else if (name === 'style') {
                for (const declaration of String(value).split(';')) {
                    const colon = declaration.indexOf(':');
                    if (colon > 0) {
                        replacement.style.setProperty(
                            declaration.slice(0, colon).trim(),
                            declaration.slice(colon + 1).trim());
                    }
                }
            } else replacement[name] = String(value);
        }
        const parent = parsedCanvas.parentNode;
        replacement.parentNode = parent;
        if (parent?.childNodes) {
            const childIndex = parent.childNodes.indexOf(parsedCanvas);
            if (childIndex >= 0) parent.childNodes[childIndex] = replacement;
        }
        if (parent?.children) {
            const elementIndex = parent.children.indexOf(parsedCanvas);
            if (elementIndex >= 0) parent.children[elementIndex] = replacement;
        }
        if (replacement.id &&
            (!(replacement.id in globalThis) || globalThis[replacement.id] === parsedCanvas)) {
            globalThis[replacement.id] = replacement;
        }
    }

    document.documentElement = root;
    document.head = head;
    document.body = body;
    document.getElementById = id => {
        const value = String(id);
        return walkDOMTree(root, node => String(node.id || node.attributes?.id || '') === value)[0] || null;
    };
    document.getElementsByTagName = tagName => {
        const tag = String(tagName || '*').toUpperCase();
        return walkDOMTree(root, node => node.nodeType === 1 &&
            (tag === '*' || String(node.tagName || node.nodeName).toUpperCase() === tag));
    };
    document.getElementsByClassName = className => {
        const value = String(className);
        return walkDOMTree(root, node => node.nodeType === 1 &&
            String(node.className || node.attributes?.class || '').split(/\s+/).includes(value));
    };
    document.querySelectorAll = selector => {
        const value = String(selector);
        if (value.startsWith('#')) {
            const element = document.getElementById(value.slice(1));
            return element ? [element] : [];
        }
        if (value.startsWith('.')) return document.getElementsByClassName(value.slice(1));
        return document.getElementsByTagName(value);
    };
    document.querySelector = selector => document.querySelectorAll(selector)[0] || null;
    document.scripts = document.getElementsByTagName('script');
    document.currentScript = null;
    document.title = textContentOf(document.getElementsByTagName('title')[0]);
    document.readyState = 'loading';
    document.activeElement ||= body;
    globalThis.getComputedStyle ||= element => {
        const values = Object.create(null);
        const inlineText = String(element?.attributes?.style || '');
        for (const declaration of inlineText.split(';')) {
            const separator = declaration.indexOf(':');
            if (separator < 0) continue;
            const name = declaration.slice(0, separator).trim();
            const value = declaration.slice(separator + 1).trim();
            if (!name) continue;
            values[name] = value;
            values[name.replace(/-([a-z])/g, (_, letter) => letter.toUpperCase())] = value;
        }
        for (const [name, value] of Object.entries(element?.style || {})) {
            if (typeof value !== 'function') values[name] = String(value);
        }
        const defaults = {
            opacity: '1', transform: 'none',
            paddingTop: '0px', paddingRight: '0px',
            paddingBottom: '0px', paddingLeft: '0px',
            'padding-top': '0px', 'padding-right': '0px',
            'padding-bottom': '0px', 'padding-left': '0px'
        };
        const computed = {
            getPropertyValue(name) {
                name = String(name);
                const camelName = name.replace(/-([a-z])/g, (_, letter) => letter.toUpperCase());
                return values[name] ?? values[camelName] ?? defaults[name] ?? defaults[camelName] ?? '';
            }
        };
        return new Proxy(computed, {
            get(target, name) {
                if (name in target) return target[name];
                return target.getPropertyValue(name);
            }
        });
    };
    return true;
};
)JS",
                                              "<dom-bindings>");

  if (g_debug && initialized) {
    std::cout << "[DOM] Lexbor HTML template bindings initialized" << std::endl;
  }
  return initialized;
}

bool installDocument(js::Engine *engine, const std::string &html, bool debug) {
  if (!engine) {
    return false;
  }
  auto installer = engine->getGlobalProperty("__mystralInstallHTMLDocument");
  if (!engine->isFunction(installer)) {
    return false;
  }
  auto result = engine->call(installer, engine->newUndefined(),
                             {engine->newString(html.c_str())});
  const bool installed = engine->toBoolean(result);
  if (debug && installed) {
    std::cout << "[DOM] Installed HTML document (" << html.size()
              << " bytes)" << std::endl;
  }
  return installed;
}

} // namespace mystral::dom
