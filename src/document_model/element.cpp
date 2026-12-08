#include "document_model/state.h"
#include "document_model/foreign_adoption.h"
#include "runtime/web_kit.h"
#include "js/Array.h"
#include "js/Conversions.h"
#include "js/PropertyAndElement.h"
namespace ruyijs::document_model {
enum Field { Tag, Local, Prefix, Namespace, Id, Class };
enum Method { GetAttribute, SetAttribute, RemoveAttribute, HasAttribute, Names, HasAttributes,
              GetAttributeNS, SetAttributeNS, RemoveAttributeNS, HasAttributeNS, Toggle,
              Matches, Closest };
enum Adjacent { AdjacentHtml, AdjacentElement, AdjacentText };
static bool Get(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  Wrapper* entry = NodeReceiver(cx, args.thisv(), NodeKind::Element);
  if (!entry) return false;
  State& state = *entry->owner;
  int32_t field = FunctionSlot(args);
  if (field == Id || field == Class) {
    std::optional<DomString> value;
    if (!state.Check(state.model.GetAttribute(entry->key, field == Id ? u"id" : u"class", &value))) return false;
    return Value(cx, value ? DomStringView(*value) : DomStringView(), args.rval());
  }
  std::optional<DomString> value;
  const ElementTagField tag_field = field == Tag ? ElementTagField::TagName
      : field == Local ? ElementTagField::LocalName
      : field == Prefix ? ElementTagField::Prefix : ElementTagField::NamespaceURI;
  if (!state.Check(state.model.ElementTag(entry->key, tag_field, &value))) return false;
  return Value(cx, value, args.rval());
}
static bool Set(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  Wrapper* entry = NodeReceiver(cx, args.thisv(), NodeKind::Element);
  if (!entry) return false;
  DomString value;
  if (!String(cx, args.get(0), &value)) return false;
  State& state = *entry->owner;
  if (!state.Check(state.model.SetAttribute(entry->key, FunctionSlot(args) == Id ? u"id" : u"class", value)))
    return false;
  args.rval().setUndefined(); return true;
}
static bool Call(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  Wrapper* entry = NodeReceiver(cx, args.thisv(), NodeKind::Element);
  if (!entry) return false;
  auto op = Method(FunctionSlot(args));
  if (op == Names || op == HasAttributes) {
    State& state = *entry->owner;
    if (op == HasAttributes) {
      bool has = false;
      if (!state.Check(state.model.HasAttributes(entry->key, &has))) return false;
      args.rval().setBoolean(has); return true;
    }
    std::vector<AttributeSnapshot> values;
    if (!state.Check(state.model.Attributes(entry->key, &values))) return false;
    JS::RootedObject array(cx, JS::NewArrayObject(cx, values.size()));
    JS::RootedValue value(cx);
    if (!array) return false;
    for (size_t index = 0; index < values.size(); ++index)
      if (!Value(cx, DomStringView(values[index].name), &value) ||
          !JS_SetElement(cx, array, uint32_t(index), value)) return false;
    args.rval().setObject(*array); return true;
  }
  if (op == Toggle) {
    if (!argc) return TypeError(cx, "toggleAttribute has too few arguments");
    DomString name;
    if (!String(cx, args[0], &name)) return false;
    State& state = *entry->owner;
    bool result = false;
    if (!state.Check(state.model.ToggleAttribute(entry->key, name, JS::ToBoolean(args.get(1)),
                                                 argc > 1, &result))) return false;
    args.rval().setBoolean(result); return true;
  }
  if (op == Matches || op == Closest) {
    if (!argc) return TypeError(cx, "Element method has too few arguments");
    DomString text;
    if (!String(cx, args[0], &text)) return false;
    State& state = *entry->owner;
    if (op == Matches) {
      bool result = false;
      if (!state.Check(state.model.Matches(entry->key, text, &result))) return false;
      args.rval().setBoolean(result); return true;
    }
    NodeKey found;
    if (!state.Check(state.model.Closest(entry->key, text, &found))) return false;
    return state.Wrap(found, args.rval());
  }

  if (op == GetAttributeNS || op == SetAttributeNS || op == RemoveAttributeNS || op == HasAttributeNS) {
    if (argc < (op == SetAttributeNS ? 3u : 2u))
      return TypeError(cx, "Element method has too few arguments");
    DomString namespace_uri, local, value;
    if (!String(cx, args[0], &namespace_uri, true) || !String(cx, args[1], &local)) return false;
    State& state = *entry->owner;
    if (op == SetAttributeNS) {
      bool ttChecked = false;
      if (web_trusted_types::RequiresTrustedTypes(cx, state.page)) {
        NodeSnapshot snap;
        if (state.model.Inspect(entry->key, &snap).code == ErrorCode::None &&
            snap.kind == NodeKind::Element && snap.local_name) {
          DomString tag = *snap.local_name;
          DomString attr = local;
          for (auto& c : tag) if (c >= u'A' && c <= u'Z') c = char16_t(c + 32);
          for (auto& c : attr) if (c >= u'A' && c <= u'Z') c = char16_t(c + 32);
          const bool html = !snap.namespace_uri || *snap.namespace_uri == u"http://www.w3.org/1999/xhtml";
          const bool svg = snap.namespace_uri && *snap.namespace_uri == u"http://www.w3.org/2000/svg";
          const bool mathml = snap.namespace_uri && *snap.namespace_uri == u"http://www.w3.org/1998/Math/MathML";
          const bool xlink = namespace_uri == u"http://www.w3.org/1999/xlink";
          if (namespace_uri.empty() && (html || svg || mathml) &&
              web_trusted_types::IsEventHandlerAttribute(attr)) {
            std::string sink = "Element ";
            for (char16_t c : attr) sink.push_back(char(c));
            if (!TrustedString(cx, state, args[2], web_trusted_types::ValueKind::Script,
                               sink.c_str(), &value))
              return false;
            ttChecked = true;
          } else if (html && tag == u"iframe" && namespace_uri.empty() && attr == u"srcdoc") {
            if (!TrustedString(cx, state, args[2], web_trusted_types::ValueKind::HTML,
                               "HTMLIFrameElement srcdoc", &value))
              return false;
            ttChecked = true;
          } else if (html && tag == u"script" && namespace_uri.empty() && attr == u"src") {
            if (!TrustedString(cx, state, args[2], web_trusted_types::ValueKind::ScriptURL,
                               "HTMLScriptElement src", &value))
              return false;
            ttChecked = true;
          } else if (svg && tag == u"script" && (namespace_uri.empty() || xlink) && attr == u"href") {
            if (!TrustedString(cx, state, args[2], web_trusted_types::ValueKind::ScriptURL,
                               "SVGScriptElement href", &value))
              return false;
            ttChecked = true;
          }
        }
      }
      if (!ttChecked && !String(cx, args[2], &value)) return false;
      if (!state.Check(state.model.SetAttributeNS(entry->key, namespace_uri, local, value))) return false;
      args.rval().setUndefined(); return true;
    }
    if (op == RemoveAttributeNS) {
      if (!state.Check(state.model.RemoveAttributeNS(entry->key, namespace_uri, local))) return false;
      args.rval().setUndefined(); return true;
    }
    std::optional<DomString> result;
    if (!state.Check(state.model.GetAttributeNS(entry->key, namespace_uri, local, &result))) return false;
    if (op == GetAttributeNS) return Value(cx, result, args.rval());
    args.rval().setBoolean(result.has_value()); return true;
  }
  if (argc < (op == SetAttribute ? 2u : 1u)) return TypeError(cx, "Element method has too few arguments");
  DomString name, value;
  if (!String(cx, args[0], &name)) return false;
  State& state = *entry->owner;
  if (op == SetAttribute) {
    bool ttChecked = false;
    if (web_trusted_types::RequiresTrustedTypes(cx, state.page)) {
      NodeSnapshot snap;
      if (state.model.Inspect(entry->key, &snap).code == ErrorCode::None &&
          snap.kind == NodeKind::Element && snap.local_name) {
        DomString tag = *snap.local_name;
        DomString attr = name;
        for (auto& c : tag) if (c >= u'A' && c <= u'Z') c = char16_t(c + 32);
        for (auto& c : attr) if (c >= u'A' && c <= u'Z') c = char16_t(c + 32);
        const bool html = !snap.namespace_uri || *snap.namespace_uri == u"http://www.w3.org/1999/xhtml";
        const bool svg = snap.namespace_uri && *snap.namespace_uri == u"http://www.w3.org/2000/svg";
        const bool mathml = snap.namespace_uri && *snap.namespace_uri == u"http://www.w3.org/1998/Math/MathML";
        if ((html || svg || mathml) && web_trusted_types::IsEventHandlerAttribute(attr)) {
          std::string sink = "Element ";
          for (char16_t c : attr) sink.push_back(char(c));
          if (!TrustedString(cx, state, args[1], web_trusted_types::ValueKind::Script,
                             sink.c_str(), &value))
            return false;
          ttChecked = true;
        } else if (html && tag == u"iframe" && attr == u"srcdoc") {
          if (!TrustedString(cx, state, args[1], web_trusted_types::ValueKind::HTML,
                             "HTMLIFrameElement srcdoc", &value))
            return false;
          ttChecked = true;
        } else if (html && tag == u"script" && attr == u"src") {
          if (!TrustedString(cx, state, args[1], web_trusted_types::ValueKind::ScriptURL,
                             "HTMLScriptElement src", &value))
            return false;
          ttChecked = true;
        } else if (svg && tag == u"script" && attr == u"href") {
          if (!TrustedString(cx, state, args[1], web_trusted_types::ValueKind::ScriptURL,
                             "SVGScriptElement href", &value))
            return false;
          ttChecked = true;
        }
      }
    }
    if (!ttChecked && !String(cx, args[1], &value)) return false;
    if (!state.Check(state.model.SetAttribute(entry->key, name, value))) return false;
  } else if (op == RemoveAttribute) {
    if (!state.Check(state.model.RemoveAttribute(entry->key, name))) return false;
  } else {
    std::optional<DomString> result;
    if (!state.Check(state.model.GetAttribute(entry->key, name, &result))) return false;
    if (op == GetAttribute) return Value(cx, result, args.rval());
    args.rval().setBoolean(result.has_value()); return true;
  }
  args.rval().setUndefined(); return true;
}
static bool GetMarkup(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  Wrapper* entry = NodeReceiver(cx, args.thisv(), NodeKind::Element);
  if (!entry) return false;
  State& state = *entry->owner;
  DomString value;
  const bool outer = FunctionSlot(args) == 1;
  return state.Check(outer ? state.model.OuterHtml(entry->key, &value)
                                    : state.model.InnerHtml(entry->key, &value)) &&
         Value(cx, DomStringView(value), args.rval());
}
static bool SetMarkup(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  Wrapper* entry = NodeReceiver(cx, args.thisv(), NodeKind::Element);
  if (!entry) return false;
  State& state = *entry->owner;
  const bool outer = FunctionSlot(args) == 1;
  DomString value;  // [LegacyNullToEmptyString]: null clears the children or markup.
  if (!TrustedString(cx, state, args.get(0), web_trusted_types::ValueKind::HTML,
                     outer ? "Element outerHTML" : "Element innerHTML", &value, true))
    return false;
  Status status = outer ? state.model.ReplaceOuter(entry->key, value)
                        : state.model.SetInnerHtml(entry->key, value);
  if (!state.Check(status)) return false;
  args.rval().setUndefined(); return true;
}
static int32_t AdjacentPosition(const DomString& text) {
  return text == u"beforebegin" ? 0 : text == u"afterbegin" ? 1
      : text == u"beforeend" ? 2 : text == u"afterend" ? 3 : -1;
}
// insertAdjacent* are Element methods: WebIDL brand and interface-kind
// failures both use the callee's own name and "Element".
static Wrapper* InsertReceiver(JSContext* cx, const JS::CallArgs& args) {
  Wrapper* entry = NodeReceiver(cx, args.thisv());
  if (!entry) JS_ClearPendingException(cx);
  if (entry) {
    State& owner = *entry->owner;
    NodeSnapshot node;
    JSAutoRealm realm(cx, owner.page);
    if (owner.model.Inspect(entry->key, &node).code == ErrorCode::None &&
        node.kind == NodeKind::Element) return entry;
  }
  std::string text;
  if (WebKit::BrandText(cx, args, "Element", &text)) TypeError(cx, text.c_str());
  else TypeError(cx, "Element receiver is incompatible");
  return nullptr;
}
static bool InsertCall(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  Wrapper* entry = InsertReceiver(cx, args);
  if (!entry) return false;
  if (argc < 2) return TypeError(cx, "insertAdjacent method has too few arguments");
  DomString text;
  if (!String(cx, args[0], &text)) return false;
  const int32_t position = AdjacentPosition(text);
  const Adjacent op = Adjacent(FunctionSlot(args));
  if (op == AdjacentHtml) {
    State& state = *entry->owner;
    DomString markup;
    if (!TrustedString(cx, state, args[1], web_trusted_types::ValueKind::HTML,
                       "Element insertAdjacentHTML", &markup))
      return false;
    if (!state.Check(state.model.InsertAdjacent(entry->key, position, markup))) return false;
    args.rval().setUndefined(); return true;
  }
  State& state = *entry->owner;
  if (position < 0) return ThrowDOM(state, "SyntaxError", "Invalid insertAdjacent position");
  const InsertMode mode = position == 0 ? InsertMode::Before : position == 1 ? InsertMode::Prepend
      : position == 2 ? InsertMode::Append : InsertMode::After;
  if (position == 0 || position == 3) {
    NodeSnapshot self;
    if (!state.Check(state.model.Inspect(entry->key, &self))) return false;
    if (self.parent.document == 0) {  // No parent: the element methods report null.
      if (op == AdjacentElement) args.rval().setNull(); else args.rval().setUndefined();
      return true;
    }
  }
  std::vector<Item> items(1);
  if (op == AdjacentElement) {
    Wrapper* source = NodeReceiver(cx, args[1], NodeKind::Element);
    if (!source) return false;
    if (source->owner != &state) {
      NodeSnapshot self;
      if (!state.Check(state.model.Inspect(entry->key, &self))) return false;
      const bool inside = position == 1 || position == 2;
      JS::RootedValue parent(cx);
      if (!state.Wrap(inside ? entry->key : self.parent, &parent)) return false;
      Wrapper* destination = NodeReceiver(cx, parent);
      const NodeKey before = position == 0 ? entry->key : position == 1 ? self.first_child
          : position == 3 ? self.next_sibling : NodeKey{};
      if (!destination || !InsertForeign(*destination, *source, before, {})) return false;
      args.rval().set(args[1]); return true;
    }
    if (!NodeArgument(state, args[1], &items[0].node)) return false;
  } else if (!String(cx, args[1], &items[0].text)) return false;
  State& current = *entry->owner;
  std::vector<std::pair<NodeKey, NodeKey>> rekey;
  const Status status = current.model.InsertItems(entry->key, mode, items, &rekey);
  current.Rekey(rekey);
  if (!current.Check(status)) return false;
  if (op == AdjacentElement) args.rval().set(args[1]); else args.rval().setUndefined();
  return true;
}
bool InstallElement(State& state) {
  if (!state.Accessor("Element", "innerHTML", GetMarkup, 0, SetMarkup)) return false;
  if (!state.Accessor("Element", "outerHTML", GetMarkup, 1, SetMarkup)) return false;
  const char* fields[] = {"tagName", "localName", "prefix", "namespaceURI", "id", "className"};
  for (int32_t index = 0; index < 6; ++index)
    if (!state.Accessor("Element", fields[index], Get, index, index >= Id ? Set : nullptr)) return false;
  struct Operation { const char* name; Method method; unsigned length; };
  static const Operation methods[] = {
    {"getAttribute", GetAttribute, 1}, {"setAttribute", SetAttribute, 2},
    {"removeAttribute", RemoveAttribute, 1}, {"hasAttribute", HasAttribute, 1},
    {"getAttributeNames", Names, 0}, {"hasAttributes", HasAttributes, 0},
    {"getAttributeNS", GetAttributeNS, 2}, {"setAttributeNS", SetAttributeNS, 3},
    {"removeAttributeNS", RemoveAttributeNS, 2}, {"hasAttributeNS", HasAttributeNS, 2},
    {"toggleAttribute", Toggle, 1}, {"matches", Matches, 1}, {"closest", Closest, 1}
  };
  for (const auto& method : methods)
    if (!state.Method("Element", method.name, Call, method.length, method.method)) return false;
  struct Insertion { const char* name; Adjacent adjacent; };
  static const Insertion insertions[] = {
    {"insertAdjacentHTML", AdjacentHtml}, {"insertAdjacentElement", AdjacentElement},
    {"insertAdjacentText", AdjacentText}
  };
  for (const auto& insertion : insertions)
    if (!state.Method("Element", insertion.name, InsertCall, 2, insertion.adjacent)) return false;
  return InstallElementView(state) && InstallShadowDOM(state) && InstallPart(state) &&
      InstallElementHTML(state) && InstallElementARIA(state);
}
}
