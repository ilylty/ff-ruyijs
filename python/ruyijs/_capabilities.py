"""Capability & resource pruning profiles for Cobalt-style per-site optimization."""

import json
from pathlib import Path

PRESETS = frozenset({"full", "default", "lazy", "balanced", "automation", "cobalt", "minimal"})
RESOURCE_CATEGORIES = frozenset({
    "stylesheet", "stylesheets", "css",
    "image", "images", "img",
    "font", "fonts",
    "media", "audio", "video",
    "iframe", "iframes", "subdocument",
    "script", "scripts",
})


def encode_profile(
    profile=None,
    *,
    capabilities=None,
    block_resources=None,
    block_urls=None,
    allow_urls=None,
    allow_only=None,
    skip_prototype_ordering=None,
    max_heap_mb=None,
):
    """Validate and serialize capability/resource options to a runtime profile spec string.

    Accepts:
      - ``profile``: preset name (``"full"``, ``"lazy"``, ``"balanced"``, ``"cobalt"``),
        a dict / ``SiteProfile`` payload, a JSON file path (``Path`` or ``*.json``),
        or ``None`` (default ``"full"``).
      - ``capabilities``: optional dict mapping domain names to ``bool`` or
        ``"off" | "lazy" | "full"``.
      - ``block_resources``: optional iterable of categories
        (``"stylesheet"``, ``"image"``, ``"font"``, ``"media"``, ``"iframe"``, ``"script"``).
      - ``block_urls`` / ``allow_urls``: optional iterables of URL substring/glob patterns.
      - ``allow_only``: if True, block every network URL not matched by ``allow_urls``.
      - ``max_heap_mb``: optional SpiderMonkey GC heap ceiling in MiB (default 256).
    """
    has_overrides = any(
        x is not None
        for x in (capabilities, block_resources, block_urls, allow_urls, allow_only,
                  skip_prototype_ordering, max_heap_mb)
    )
    if profile is None and not has_overrides:
        return ""

    spec = {}
    if isinstance(profile, Path):
        spec = json.loads(profile.read_text(encoding="utf-8"))
        if not isinstance(spec, dict):
            raise TypeError("profile JSON file must contain an object")
    elif isinstance(profile, str):
        text = profile.strip()
        if not text:
            pass
        elif text.startswith("{"):
            spec = json.loads(text)
            if not isinstance(spec, dict):
                raise TypeError("profile JSON must be an object")
        elif text.lower().endswith(".json") and Path(text).is_file():
            spec = json.loads(Path(text).read_text(encoding="utf-8"))
            if not isinstance(spec, dict):
                raise TypeError("profile JSON file must contain an object")
        else:
            if text.lower() not in PRESETS:
                raise ValueError(
                    f"unknown profile preset {profile!r}; choose one of {sorted(PRESETS)}"
                )
            if not has_overrides:
                return text.lower()
            spec["preset"] = text.lower()
    elif isinstance(profile, dict):
        spec = dict(profile)
    elif profile is not None:
        raise TypeError("profile must be a preset name, dict, Path, or None")

    if capabilities is not None:
        if not isinstance(capabilities, dict):
            raise TypeError("capabilities must be a dict")
        merged = dict(spec.get("domains") or spec.get("capabilities") or {})
        for k, v in capabilities.items():
            if not isinstance(k, str):
                raise TypeError("capability domain names must be strings")
            if not (isinstance(v, bool) or (isinstance(v, str) and v.lower() in ("off", "none", "lazy", "full", "on"))):
                raise ValueError(f"invalid mode {v!r} for capability {k!r}")
            merged[k] = v
        spec.pop("capabilities", None)
        spec["domains"] = merged

    if block_resources is not None:
        if isinstance(block_resources, (str, bytes)):
            raise TypeError("block_resources must be an iterable of resource category strings")
        items = []
        for item in block_resources:
            if not isinstance(item, str) or item.lower() not in RESOURCE_CATEGORIES:
                raise ValueError(f"unknown block_resources category {item!r}")
            items.append(item.lower())
        spec["block_resources"] = items

    if block_urls is not None:
        if isinstance(block_urls, (str, bytes)):
            raise TypeError("block_urls must be an iterable of URL pattern strings")
        spec["block_urls"] = [str(u) for u in block_urls]

    if allow_urls is not None:
        if isinstance(allow_urls, (str, bytes)):
            raise TypeError("allow_urls must be an iterable of URL pattern strings")
        spec["allow_urls"] = [str(u) for u in allow_urls]

    if allow_only is not None:
        if type(allow_only) is not bool:
            raise TypeError("allow_only must be a boolean")
        spec["allow_only"] = allow_only

    if skip_prototype_ordering is not None:
        if type(skip_prototype_ordering) is not bool:
            raise TypeError("skip_prototype_ordering must be a boolean")
        spec["skip_prototype_ordering"] = skip_prototype_ordering

    if max_heap_mb is not None:
        if isinstance(max_heap_mb, bool) or not isinstance(max_heap_mb, int) or max_heap_mb < 0:
            raise ValueError("max_heap_mb must be a nonnegative integer")
        spec["max_heap_mb"] = max_heap_mb

    if not spec:
        return ""
    return json.dumps(spec, ensure_ascii=True, separators=(",", ":"))
