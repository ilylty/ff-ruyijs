"""Debug-mode API log & Cobalt site-profile introspection/export."""

import json
from pathlib import Path


class InspectorControl:
    """Read the debug monitor's record of install-registered member accesses,
    and inspect or export Cobalt-style capability profiles.

    The API log is empty unless the Context was created with ``mode="debug"``.
    """

    def _api_log(self, action, **fields):
        self._callbacks.guard()
        with self._lock:
            return self._request("api_log", action=action, **fields)

    def peek_api_log(self, filter=None):
        """Return recorded entries without draining them."""
        return self._api_log("peek", **({} if filter is None else {"filter": filter}))

    def get_api_log(self, filter=None):
        """Return recorded entries and drain the log."""
        return self._api_log("get", **({} if filter is None else {"filter": filter}))

    def clear_api_log(self):
        """Drop every recorded entry and report the remaining count."""
        return self._api_log("clear")

    def capabilities_report(self):
        """Return this session's active capability configuration and materialized domains.

        When a Context runs with ``profile="lazy"``, ``materialized`` lists the
        domains actually touched by the page while ``unmaterialized_lazy`` lists
        the domains that were never needed and can safely be pruned for a
        target-specific Cobalt profile.
        """
        self._callbacks.guard()
        with self._lock:
            return self._request("capabilities")

    def export_site_profile(
        self,
        path=None,
        *,
        mode="off",
        block_resources=None,
        skip_prototype_ordering=False,
    ):
        """Generate a Cobalt-style minimal site profile dict from this session's actual usage.

        Run the target workflow once with ``Context(profile="lazy")``, then call
        ``ctx.export_site_profile("site.json")``. Every lazy domain that was
        never materialized is set to ``mode`` (``"off"`` by default, or
        ``"lazy"`` if anti-bot enumeration parity must be preserved).
        """
        if mode not in ("off", "lazy"):
            raise ValueError("mode must be 'off' or 'lazy'")
        report = self.capabilities_report()
        domains = {}
        materialized = set(report.get("materialized", ()))
        for name, cfg in report.get("configured", {}).items():
            if name in materialized:
                domains[name] = "full"
            elif cfg == "off":
                domains[name] = "off"
            else:
                domains[name] = mode
        profile = {
            "preset": "full",
            "domains": domains,
            "skip_prototype_ordering": bool(skip_prototype_ordering),
        }
        if block_resources is not None:
            profile["block_resources"] = list(block_resources)
        elif report.get("blocked_resources"):
            profile["block_resources"] = list(report["blocked_resources"])
        if path is not None:
            target = Path(path)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(json.dumps(profile, indent=2, sort_keys=True), encoding="utf-8")
        return profile
