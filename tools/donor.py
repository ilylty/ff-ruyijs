"""Read a configured standalone SpiderMonkey build without invoking make."""

import json
import re
import shlex
from pathlib import Path


class Donor:
    def __init__(self, objdir):
        self.obj = Path(objdir).resolve()
        self.config_path = self.obj / "config.status.json"
        self.config = json.loads(self.config_path.read_text(encoding="utf-8"))
        self.substs = self.config["substs"]
        self.src = Path(self.config["topsrcdir"]).resolve()
        self.shell = self.obj / "js/src/shell"
        self.backend_path = self.shell / "backend.mk"
        self.backend = self.backend_path.read_text(encoding="utf-8")
        if str(self.substs.get("JS_STANDALONE")) != "1":
            raise ValueError("donor requires JS_STANDALONE=1")
        self.os_arch = str(self.substs.get("OS_ARCH", ""))
        self.target_triple = str(self.substs.get("target", ""))
        if self.os_arch == "WINNT":
            if "x86_64" in self.target_triple:
                self.rust_target = "x86_64-pc-windows-msvc"
            elif "aarch64" in self.target_triple or "arm64" in self.target_triple:
                self.rust_target = "aarch64-pc-windows-msvc"
            else:
                raise ValueError(f"unsupported Windows donor target: {self.target_triple}")
            if "-MD" not in self.flags("COMPUTED_CXXFLAGS"):
                raise ValueError("donor must use the shared MSVC CRT (-MD)")
            self.windows = True
            self.shell_name = "js.exe"
            self.glue_name = "mozglue.dll"
            self.object_suffix = ".obj"
            self.static_suffix = ".lib"
        elif self.os_arch == "Darwin":
            if "aarch64" not in self.target_triple and "arm64" not in self.target_triple:
                raise ValueError("mac donor must target aarch64")
            self.windows = False
            self.shell_name = "js"
            self.glue_name = "libmozglue.dylib"
            self.rust_target = "aarch64-apple-darwin"
            self.object_suffix = ".o"
            self.static_suffix = ".a"
        elif self.os_arch == "Linux":
            # Read by tools/build_linux.py and tools/prepare_linux.py; the shell
            # is linked by CMakeLists.txt, and mozglue is static in a JS build.
            abi = "musl" if "musl" in self.target_triple else "gnu"
            if "x86_64" in self.target_triple:
                self.rust_target = f"x86_64-unknown-linux-{abi}"
            elif "aarch64" in self.target_triple or "arm64" in self.target_triple:
                self.rust_target = f"aarch64-unknown-linux-{abi}"
            elif "riscv64" in self.target_triple:
                self.rust_target = f"riscv64gc-unknown-linux-{abi}"
            else:
                raise ValueError(f"unsupported Linux donor target: {self.target_triple}")
            self.windows = False
            self.shell_name = "js"
            self.glue_name = None
            self.object_suffix = ".o"
            self.static_suffix = ".a"
        else:
            raise ValueError(f"donor OS_ARCH is not supported: {self.os_arch}")

    def values(self, variable):
        pattern = rf"^{re.escape(variable)}\s*(?:\+=|:=|=)\s*(.*)$"
        return re.findall(pattern, self.backend, re.MULTILINE)

    def flags(self, variable):
        # shlex is slow and the donor configuration is fixed for the process.
        cache = self.__dict__.setdefault("_flags", {})
        if variable not in cache:
            cache[variable] = shlex.split(" ".join(self.values(variable)))
        return list(cache[variable])

    def expand(self, text):
        for variable, value in (("DEPTH", self.obj), ("topobjdir", self.obj),
                                ("topsrcdir", self.src)):
            text = text.replace(f"$({variable})", value.as_posix())
        if "$(" in text:
            raise ValueError(f"unresolved make variable: {text}")
        return text

    def libraries(self):
        return [Path(self.expand(item)).resolve()
                for key in ("STATIC_LIBS", "SHARED_LIBS")
                for item in self.flags(key)]

    def shell_list(self):
        # Windows donors publish js_exe.list. Firefox 159's Mac shell publishes js.list.
        preferred = self.shell / "js_exe.list"
        if preferred.is_file():
            return preferred
        alternate = self.shell / "js.list"
        if alternate.is_file():
            return alternate
        raise ValueError("donor shell object list is missing")

    def objects(self):
        text = self.shell_list().read_text(encoding="utf-8")
        return [(self.shell / line.strip().strip('"')).resolve()
                for line in text.splitlines() if line.strip()]

    def libpaths(self, vs_root=None):
        if not self.windows:
            result = []
            for value in self.substs.get("HOST_LINKER_LIBPATHS") or []:
                text = str(value).strip("'\"")
                result.append(text if text.startswith("-L") else "-L" + text)
            return result
        result = []
        for value in self.substs["HOST_LINKER_LIBPATHS"]:
            path = value.split(":", 1)[1].strip("'\"")
            result.append("-LIBPATH:" + self.remap_vs(path, vs_root))
        return result

    def include(self, vs_root=None):
        if not self.windows:
            return ""
        paths = []
        for path in self.substs["INCLUDE"].split(";"):
            mapped = self.remap_vs(path, vs_root)
            if ".partial" in mapped:
                complete = mapped.replace(".partial", "")
                if Path(complete).is_dir():
                    mapped = complete
            paths.append(mapped)
        return ";".join(paths)

    @staticmethod
    def remap_vs(path, vs_root):
        marker = "/.mozbuild/vs/"
        if vs_root is None:
            return path
        normalized = path.replace("\\", "/")
        if marker not in normalized:
            raise ValueError(f"unexpected VS path: {path}")
        return (Path(vs_root) / normalized.split(marker, 1)[1]).as_posix()

    def source_inputs(self):
        return [self.config_path, self.backend_path, self.shell_list(),
                self.shell / "Unified_cpp_js_src_shell0.cpp",
                self.obj / "js/src/js-confdefs.h", self.src / "js/src/shell/js.cpp"]
