// Host user input (ARCHITECTURE.md, host user input). The sequences follow
// Firefox 158 as recorded on a real Google session: a pointer entering from
// outside, down/up/click with click as a PointerEvent (pointerId 0), and per
// character typing (user_keyboard.cpp).
#include "runtime/user_input.h"
#include "runtime/runtime.h"
#include "runtime/user_input_internal.h"
#include "runtime/browsing_context.h"
#include "runtime/resource_schema.h"
#include "runtime/scheduling_control.h"
#include "runtime/top_level.h"
#include "document_model/realm.h"
#include "interaction/realm.h"
#include "web_geometry/realm.h"
#include "jsapi.h"
#include "js/CharacterEncoding.h"
#include "js/PropertyAndElement.h"
#include "js/Realm.h"
#include "js/StableStringChars.h"
#include "js/Wrapper.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace ruyijs {
namespace {
using user_input::Init;
bool SameKey(document_model::NodeKey a, document_model::NodeKey b) {
  return a.document == b.document && a.node == b.node;
}
BrowsingContext* ResolveContext(BrowsingContext& active, JS::HandleObject target) {
  document_model::Realm* doc = active.document->InputDocument(target);
  if (!doc || doc == active.document.get()) return &active;
  if (active.frames) {
    if (BrowsingContext* found = active.frames->FindDocument(*doc)) return found;
  }
  return &active;
}
// The active window's mozInnerScreenX/Y for the current host action: a real
// pointer's screenX/Y is its client position plus this origin (Firefox trace
// 20261021-160155: screenX - clientX = mozInnerScreenX = 30).
thread_local struct { double x = 0, y = 0; } gScreen;
// A browser's mouse pointerId is 1, not 0: pointerId 0 is reserved for a device
// that has no stable identity (Firefox: mouse is 1; Chrome: mouse is 1).
constexpr double kMousePointerId = 1;
bool Pointer(JSContext* cx, JS::HandleObject target, const char* type, double x, double y,
             int button, int buttons, bool bubbles, SchedulingControl& clock, bool* allowed = nullptr) {
  Init init(cx);
  const std::string name(type);
  const bool isEnter = name == "pointerenter";
  // pointerenter/pointerleave do not bubble and are not composed, so they stop
  // at the shadow boundary they are dispatched across.
  const bool isClick = name == "click";
  init.Number("clientX", x).Number("clientY", y).Number("screenX", x + gScreen.x).Number("screenY", y + gScreen.y)
      .Number("button", button).Number("buttons", buttons).Flag("bubbles", bubbles)
      .Flag("cancelable", bubbles).Flag("composed", !isEnter).Number("pointerId", kMousePointerId)
      .Text("pointerType", u"mouse").Flag("isPrimary", !isClick).Number("width", 1).Number("height", 1)
      .Number("pressure", buttons ? 0.5 : 0).Number("detail", isClick ? 1 : 0);
  return init.Send(target, type, clock, allowed);
}
bool Mouse(JSContext* cx, JS::HandleObject target, const char* type, double x, double y,
           int buttons, int detail, bool bubbles, SchedulingControl& clock, bool* allowed = nullptr) {
  Init init(cx);
  const std::string name(type);
  const bool isEnter = name == "mouseenter";
  // A free move reports no button (button -1, which 0); a move while a button is
  // held reports the primary button, as do down, up and click.
  const bool isButtonAction = name == "mousedown" || name == "mouseup" || name == "click";
  const int button = (isButtonAction || buttons) ? 0 : -1;
  init.Number("clientX", x).Number("clientY", y).Number("screenX", x + gScreen.x).Number("screenY", y + gScreen.y)
      .Number("button", button).Number("buttons", buttons).Number("detail", detail)
      .Flag("bubbles", bubbles).Flag("cancelable", bubbles).Flag("composed", !isEnter);
  return init.Send(target, type, clock, allowed);
}
bool Click(JSContext* cx, BrowsingContext& active, JS::HandleObject target, double hold, double offsetX,
           double offsetY, SchedulingControl& clock) {
  if (!active.environment->InnerScreenOrigin(&gScreen.x, &gScreen.y)) return false;
  BrowsingContext* ownerCtx = ResolveContext(active, target);
  // If the caller already targeted an element inside a child frame, accumulate
  // ancestor iframe content-box offsets into gScreen so screenX/Y stays accurate.
  for (BrowsingContext* c = ownerCtx; c && c->parent; c = c->parent) {
    JSAutoRealm parentRealm(cx, c->parent->page);
    JS::RootedObject frameObj(cx);
    if (c->parent->document->WrapNode(c->frame_element, &frameObj) && frameObj) {
      std::array<double, 4> fRect{};
      bool fPresent = false;
      if (c->parent->geometry && !c->parent->geometry->MeasureElement(frameObj, &fRect, &fPresent, true))
        JS_ClearPendingException(cx);
      if (fPresent) {
        gScreen.x += fRect[0];
        gScreen.y += fRect[1];
      }
    } else {
      JS_ClearPendingException(cx);
    }
  }

  double x = 0, y = 0;
  BrowsingContext* hitChild = nullptr;
  JS::RootedObject dispatchTarget(cx, target);
  BrowsingContext* dispatchCtx = ownerCtx;
  JS::RootedObject parentFrameObj(cx);
  BrowsingContext* parentFrameCtx = nullptr;

  {
    JSAutoRealm ownerRealm(cx, ownerCtx->page);
    if (!JS_WrapObject(cx, &dispatchTarget)) return false;
    document_model::NodeKey targetKey{};
    {
      JS::RootedValue tv(cx, JS::ObjectValue(*dispatchTarget));
      if (!ownerCtx->document->NodeIdentity(tv, &targetKey)) {
        JS_ClearPendingException(cx);
        targetKey = {};
      }
    }
    if (targetKey.node && ownerCtx->frames) {
      hitChild = ownerCtx->frames->FindFrame(*ownerCtx, targetKey);
    }
    std::array<double, 4> rect{};
    bool present = false;
    if (hitChild) {
      if (ownerCtx->geometry && !ownerCtx->geometry->MeasureElement(dispatchTarget, &rect, &present, true)) {
        JS_ClearPendingException(cx);
        present = false;
      }
      if (!present && ownerCtx->geometry) {
        if (!ownerCtx->geometry->MeasureElement(dispatchTarget, &rect, &present, false)) {
          JS_ClearPendingException(cx);
          present = false;
        }
      }
      x = present ? std::round(rect[0] + rect[2] / 2 + offsetX) : 0;
      y = present ? std::round(rect[1] + rect[3] / 2 + offsetY) : 0;
    } else {
      if (ownerCtx->geometry && !ownerCtx->geometry->MeasureElement(dispatchTarget, &rect, &present, false)) {
        JS_ClearPendingException(cx);
        present = false;
      }
      x = present ? std::round(rect[0] + rect[2] / 2 + offsetX) : 0;
      y = present ? std::round(rect[1] + rect[3] / 2 + offsetY) : 0;
      if (present && ownerCtx->frames && ownerCtx->geometry) {
        JS::RootedObject rootEl(cx);
        if (!ownerCtx->document->DocumentElement(&rootEl)) {
          JS_ClearPendingException(cx);
          rootEl = nullptr;
        }
        std::vector<document_model::NodeKey> hits;
        if (rootEl && !ownerCtx->geometry->HitTestPoint(rootEl, x, y, false, &hits)) {
          JS_ClearPendingException(cx);
          hits.clear();
        }
        if (!hits.empty()) {
          hitChild = ownerCtx->frames->FindFrame(*ownerCtx, hits[0]);
        }
        // When clicking a non-root container (e.g., a full-width wrapper or shadow
        // host) whose geometric center hits only the container itself while a live
        // rendered child iframe sits in its composed subtree, hit-test the iframe's
        // center so the click enters the visible iframe instead of empty margin.
        // A caller-supplied offset names the landing point explicitly, so it must
        // not be replaced by the iframe's center.
        if (!hitChild && rootEl && targetKey.node && offsetX == 0 && offsetY == 0) {
          bool isRootOrBody = false;
          if (!ownerCtx->document->IsRootOrBody(targetKey, &isRootOrBody)) {
            JS_ClearPendingException(cx);
            isRootOrBody = true;
          }
          if (!isRootOrBody) {
            for (BrowsingContext* child : ownerCtx->frames->DirectChildren(*ownerCtx)) {
              bool inSubtree = false;
              if (!ownerCtx->document->ComposedAncestorOrSelf(
                      targetKey, child->frame_element, &inSubtree)) {
                JS_ClearPendingException(cx);
                continue;
              }
              if (!inSubtree) continue;
              if (!hits.empty()) {
                bool hitIsAncestor = false;
                if (!ownerCtx->document->ComposedAncestorOrSelf(
                        hits[0], child->frame_element, &hitIsAncestor)) {
                  JS_ClearPendingException(cx);
                  continue;
                }
                if (!hitIsAncestor) continue;
              }
              JS::RootedObject frameObj(cx);
              if (!ownerCtx->document->WrapNode(child->frame_element, &frameObj) || !frameObj) {
                JS_ClearPendingException(cx);
                continue;
              }
              std::array<double, 4> fRect{};
              bool fPresent = false;
              if (!ownerCtx->geometry->MeasureElement(frameObj, &fRect, &fPresent, true)) {
                JS_ClearPendingException(cx);
                continue;
              }
              if (!fPresent || fRect[2] <= 0 || fRect[3] <= 0) continue;
              const double fx = std::round(fRect[0] + fRect[2] / 2);
              const double fy = std::round(fRect[1] + fRect[3] / 2);
              std::vector<document_model::NodeKey> fHits;
              if (!ownerCtx->geometry->HitTestPoint(rootEl, fx, fy, false, &fHits)) {
                JS_ClearPendingException(cx);
                continue;
              }
              if (!fHits.empty() && SameKey(fHits[0], child->frame_element)) {
                hitChild = child;
                x = fx;
                y = fy;
                break;
              }
            }
          }
        }
      }
    }
  }

  // Descend across child browsing contexts (including nested iframes),
  // translating pointer coordinates into each child viewport and hit-testing.
  for (int depth = 0; hitChild && depth < 16; ++depth) {
    JS::RootedObject frameObj(cx);
    {
      JSAutoRealm parentRealm(cx, dispatchCtx->page);
      if (!dispatchCtx->document->WrapNode(hitChild->frame_element, &frameObj) || !frameObj) {
        JS_ClearPendingException(cx);
        break;
      }
      std::array<double, 4> contentRect{};
      bool present = false;
      if (!dispatchCtx->geometry || !dispatchCtx->geometry->MeasureElement(frameObj, &contentRect, &present, true)) {
        JS_ClearPendingException(cx);
        present = false;
      }
      if (!present || contentRect[2] <= 0 || contentRect[3] <= 0) break;
      gScreen.x += contentRect[0];
      gScreen.y += contentRect[1];
      const double localX = std::round(x - contentRect[0]);
      const double localY = std::round(y - contentRect[1]);
      const double maxX = std::max(0.0, std::round(contentRect[2]) - 1.0);
      const double maxY = std::max(0.0, std::round(contentRect[3]) - 1.0);
      x = std::clamp(localX, 0.0, maxX);
      y = std::clamp(localY, 0.0, maxY);
    }
    parentFrameCtx = dispatchCtx;
    parentFrameObj = frameObj;
    dispatchCtx = hitChild;
    hitChild = nullptr;

    JSAutoRealm childRealm(cx, dispatchCtx->page);
    JS::RootedObject childRoot(cx);
    if (!dispatchCtx->document->DocumentElement(&childRoot)) return false;
    JS::RootedObject childTarget(cx, childRoot);
    if (childRoot && dispatchCtx->geometry) {
      std::vector<document_model::NodeKey> childHits;
      if (!dispatchCtx->geometry->HitTestPoint(childRoot, x, y, false, &childHits)) {
        JS_ClearPendingException(cx);
        childHits.clear();
      }
      if (!childHits.empty()) {
        if (dispatchCtx->frames) {
          hitChild = dispatchCtx->frames->FindFrame(*dispatchCtx, childHits[0]);
        }
        JS::RootedObject hitObj(cx);
        if (dispatchCtx->document->WrapNode(childHits[0], &hitObj) && hitObj) {
          childTarget = hitObj;
        }
      }
    }
    if (!childTarget) childTarget = dispatchCtx->document->document();
    dispatchTarget = childTarget;
  }

  JSAutoRealm dispatchRealm(cx, dispatchCtx->page);
  if (!JS_WrapObject(cx, &dispatchTarget)) return false;
  bool isElement = false;
  {
    JS::RootedValue tv(cx, JS::ObjectValue(*dispatchTarget));
    if (!dispatchCtx->document->IsElementValue(tv, &isElement)) return false;
  }
  JS::RootedObjectVector path(cx);
  if (isElement && !document_model::ElementPath(cx, dispatchTarget, &path)) return false;
  JS::RootedObject node(cx);
  if (!Pointer(cx, dispatchTarget, "pointerover", x, y, -1, 0, true, clock)) return false;
  for (size_t i = 0; i < path.length(); ++i) {
    node = path[i];
    if (!Pointer(cx, node, "pointerenter", x, y, -1, 0, false, clock)) return false;
  }
  if (!Mouse(cx, dispatchTarget, "mouseover", x, y, 0, 0, true, clock)) return false;
  for (size_t i = 0; i < path.length(); ++i) {
    node = path[i];
    if (!Mouse(cx, node, "mouseenter", x, y, 0, 0, false, clock)) return false;
  }
  bool pointerAllowed = true, mouseAllowed = true, clickAllowed = true;
  if (!Pointer(cx, dispatchTarget, "pointermove", x, y, -1, 0, true, clock) ||
      !Mouse(cx, dispatchTarget, "mousemove", x, y, 0, 0, true, clock) ||
      !Pointer(cx, dispatchTarget, "pointerdown", x, y, 0, 1, true, clock, &pointerAllowed)) return false;
  // A cancelled pointerdown suppresses the compatibility mouse events.
  if (pointerAllowed && !Mouse(cx, dispatchTarget, "mousedown", x, y, 1, 1, true, clock, &mouseAllowed)) return false;
  if (pointerAllowed && mouseAllowed) {
    if (parentFrameCtx && parentFrameObj) {
      JSAutoRealm parentRealm(cx, parentFrameCtx->page);
      if (!document_model::PointerFocus(cx, parentFrameObj)) return false;
    }
    if (isElement && !document_model::PointerFocus(cx, dispatchTarget)) return false;
  }
  // A real press does not sit perfectly still: the pointer reports at least one
  // move while the button is held, with buttons=1 and pressure 0.5. Without it a
  // listener that watches for movement during the press sees a synthetic click.
  if (pointerAllowed && mouseAllowed && hold > 0) {
    if (!Pointer(cx, dispatchTarget, "pointermove", x, y, -1, 1, true, clock) ||
        !Mouse(cx, dispatchTarget, "mousemove", x, y, 1, 0, true, clock)) return false;
  }
  clock.Pass(hold);
  if (!Pointer(cx, dispatchTarget, "pointerup", x, y, 0, 0, true, clock) ||
      (pointerAllowed && !Mouse(cx, dispatchTarget, "mouseup", x, y, 0, 1, true, clock)) ||
      !Pointer(cx, dispatchTarget, "click", x, y, 0, 0, true, clock, &clickAllowed)) return false;
  return !clickAllowed || !isElement || document_model::Activate(cx, dispatchTarget);
}
bool Delay(JSContext* cx, JS::HandleObject request, const char* name, double* value) {
  bool present = false;
  JS::RootedValue v(cx);
  if (!JS_HasProperty(cx, request, name, &present)) return false;
  if (!present) return true;
  if (!JS_GetProperty(cx, request, name, &v) || !v.isNumber() || !(v.toNumber() >= 0) || v.toNumber() > 10000)
    return resource_wire::Error(cx, "Input delay must be a number from 0 to 10000 ms", true);
  *value = v.toNumber();
  return true;
}
// A click offset is signed: it moves the landing point away from the element's
// geometric center, so it cannot reuse Delay's non-negative range check.
bool Offset(JSContext* cx, JS::HandleObject request, const char* name, double* value) {
  bool present = false;
  JS::RootedValue v(cx);
  if (!JS_HasProperty(cx, request, name, &present)) return false;
  if (!present) return true;
  if (!JS_GetProperty(cx, request, name, &v) || !v.isNumber() || !std::isfinite(v.toNumber()) ||
      std::fabs(v.toNumber()) > 100000)
    return resource_wire::Error(cx, "Click offset must be a finite number within +/-100000 px", true);
  *value = v.toNumber();
  return true;
}
}  // namespace

bool UserInputRequest(JSContext* cx, TopLevel& top, JS::HandleObject request,
                      SchedulingControl& scheduling, JS::MutableHandleValue result) {
  std::string action, text, key, expression;
  double hold = 80, interval = 60, offsetX = 0, offsetY = 0;
  bool hasTarget = false;
  if (!resource_wire::Fields(cx, request, {"id", "op", "action", "target", "text", "key", "hold_ms", "interval_ms",
                                           "offset_x", "offset_y"}) ||
      !resource_wire::Property(cx, request, "action", &action, 16, resource_wire::TextKind::ASCII) ||
      !JS_HasProperty(cx, request, "target", &hasTarget) ||
      (hasTarget && !resource_wire::Property(cx, request, "target", &expression, 65536)) ||
      !Delay(cx, request, "hold_ms", &hold) || !Delay(cx, request, "interval_ms", &interval) ||
      !Offset(cx, request, "offset_x", &offsetX) || !Offset(cx, request, "offset_y", &offsetY)) return false;
  BrowsingContext& active = top.Active();
  JSAutoRealm realm(cx, active.page);
  JS::RootedObject target(cx);
  if (hasTarget) {
    JS::RootedString text(cx, JS_NewStringCopyUTF8N(cx, JS::UTF8Chars(expression.data(), expression.size())));
    JS::AutoStableStringChars characters(cx);
    JS::RootedValue value(cx);
    if (!text || !characters.initTwoByte(cx, text) ||
        !EvaluateHostExpression(cx, "<user-target>", characters.twoByteChars(), characters.length(), &value))
      return false;
    if (!value.isObject()) return resource_wire::Error(cx, "User input target is not an element");
    target = &value.toObject();
  }
  scheduling.Freeze();
  if (action == "click") {
    if (!target) return resource_wire::Error(cx, "click needs a target");
    if (!Click(cx, active, target, hold, offsetX, offsetY, scheduling)) return false;
  } else if (action == "type" || action == "press") {
    if (target && !document_model::FocusElement(cx, target)) return false;
    JS::RootedObject focused(cx);
    if (!active.document->ActiveElement(&focused)) return false;
    if (!focused) return resource_wire::Error(cx, "No element has focus");
    if (action == "press") {
      if (!resource_wire::Property(cx, request, "key", &key, 32, resource_wire::TextKind::ASCII) ||
          !user_input::Press(cx, focused, key, scheduling)) return false;
    } else {
      JS::RootedValue raw(cx);
      if (!JS_GetProperty(cx, request, "text", &raw) || !raw.isString())
        return resource_wire::Error(cx, "type needs text");
      JS::RootedString string(cx, raw.toString());
      std::u16string chars(JS_GetStringLength(string), u'\0');
      if (chars.size() > 4096) return resource_wire::Error(cx, "type text exceeds 4096 characters", true);
      if (!JS_CopyStringChars(cx, mozilla::Range<char16_t>(chars.data(), chars.size()), string)) return false;
      for (size_t i = 0; i < chars.size(); ++i) {
        if (i) scheduling.Pass(interval);
        if (!active.document->ActiveElement(&focused) || !focused) break;
        if (!user_input::Character(cx, focused, chars[i], scheduling)) return false;
      }
    }
  } else {
    return resource_wire::Error(cx, "Unknown user input action");
  }
  result.setBoolean(true);
  return true;
}
}  // namespace ruyijs
