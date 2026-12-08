#include "document_model/model_internal.h"

namespace ruyijs::document_model {
namespace {
// Find the assigned <slot> inside |shadow_root| for a slottable child |node|
// (DOM "find a slot", named assignment mode).
domain::NodeId FindAssignedSlot(const domain::DocumentAggregate& owner,
                                domain::NodeId node, domain::NodeId shadow_root) {
  const auto* shadow = owner.shadow_node(shadow_root);
  if (!shadow || shadow->options().manual_slots) return 0;
  const auto& child = owner.require(node);
  if (child.node_type() != domain::NodeType::Element && child.node_type() != domain::NodeType::Text) return 0;
  DomString wanted;
  if (const auto* el = owner.get_element(node)) {
    if (auto attr = el->get_attribute16(u"slot")) wanted = *attr;
  }
  std::vector<domain::NodeId> stack;
  const auto& top = shadow->child_ids();
  for (auto it = top.rbegin(); it != top.rend(); ++it) stack.push_back(*it);
  while (!stack.empty()) {
    const auto cur = stack.back();
    stack.pop_back();
    if (const auto* el = owner.get_element(cur)) {
      if (el->tag_name().html() && el->tag_name().local16() == u"slot") {
        DomString slot_name;
        if (auto attr = el->get_attribute16(u"name")) slot_name = *attr;
        if (slot_name == wanted) return cur;
      }
    }
    const auto& children = owner.require(cur).child_ids();
    for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back(*it);
  }
  return 0;
}
}  // namespace

Status Model::EventPath(NodeKey key, bool composed,
                        std::vector<NodeKey>* result, std::vector<uint8_t>* flags) const noexcept {
  return Protect([&] {
    const auto& state = State();
    const auto& owner = state.owner(key);
    const auto originalRoot = owner.root_id(key.node);
    std::vector<NodeKey> path;
    std::vector<uint8_t> metadata;
    for (auto node = key.node; node;) {
      if (path.size() >= state.limits.nodes)
        throw domain::DomError(domain::DomErrorCode::LimitExceeded,
                               "Event path exceeds the DOM node limit");
      const auto& value = owner.require(node);
      const auto* shadow = owner.shadow_node(node);
      path.push_back(Key(key.document, node));
      metadata.push_back(shadow && shadow->options().closed ? 1 : 0);
      if (value.parent_id()) {
        const auto parent = value.parent_id();
        domain::NodeId slot = 0;
        if (const auto* host = owner.get_element(parent); host && host->shadow_root_id())
          slot = FindAssignedSlot(owner, node, host->shadow_root_id());
        node = slot ? slot : parent;
      } else if (shadow && (composed || node != originalRoot))
        node = shadow->shadow_host_id();
      else break;
    }
    // The JS adapter may append the owning Window without allocating outside
    // this exception-bounded Model query.
    metadata.reserve(path.size() + 1);
    result->swap(path);
    flags->swap(metadata);
  });
}

Status Model::Retarget(NodeKey key, const Model* againstModel, NodeKey against,
                       NodeKey* result, bool* inShadowTree) const noexcept {
  return Protect([&] {
    const auto& owner = State().owner(key);
    const domain::DocumentAggregate* againstOwner = nullptr;
    if (againstModel && !Null(against)) {
      againstOwner = &againstModel->State().owner(against);
      againstOwner->require(against.node);
    }
    auto current = key.node;
    for (;;) {
      const auto root = owner.root_id(current);
      const auto* shadow = owner.shadow_node(root);
      if (!shadow) break;
      bool inside = false;
      if (againstOwner == &owner) {
        for (auto node = against.node; node;) {
          if (node == root) { inside = true; break; }
          const auto& value = owner.require(node);
          node = value.parent_id() ? value.parent_id() : value.shadow_host_id();
        }
      }
      if (inside) break;
      current = shadow->shadow_host_id();
    }
    *result = Key(key.document, current);
    *inShadowTree = owner.shadow_node(owner.root_id(current)) != nullptr;
  });
}
}
