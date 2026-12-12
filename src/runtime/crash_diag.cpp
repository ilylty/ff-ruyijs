#include "runtime/crash_diag.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace ruyijs {
namespace {

// Minimal DbgHelp ABI definitions (x64) so we need no static link dependency.
struct MiniSymbolInfo {
  ULONG SizeOfStruct;
  ULONG TypeIndex;
  ULONG64 Reserved[2];
  ULONG Index;
  ULONG Size;
  ULONG64 ModBase;
  ULONG Flags;
  ULONG64 Value;
  ULONG64 Address;
  ULONG Register;
  ULONG Scope;
  ULONG Tag;
  ULONG NameLen;
  ULONG MaxNameLen;
  CHAR Name[1];
};

struct MiniLine64 {
  DWORD SizeOfStruct;
  PVOID Key;
  DWORD LineNumber;
  PCHAR FileName;
  DWORD64 Address;
};

enum MiniAddrMode { AddrMode1616, AddrMode1632, AddrModeReal, AddrModeFlat };

struct MiniAddress64 {
  DWORD64 Offset;
  WORD Segment;
  MiniAddrMode Mode;
};

struct MiniKdHelp64 {
  DWORD64 Thread;
  DWORD ThCallbackStack;
  DWORD ThCallbackBStore;
  DWORD NextCallback;
  DWORD FramePointer;
  DWORD64 KiCallUserMode;
  DWORD64 KeUserCallbackDispatcher;
  DWORD64 SystemRangeStart;
  DWORD64 KiUserExceptionDispatcher;
  DWORD64 StackBase;
  DWORD64 StackLimit;
  DWORD BuildVersion;
  DWORD RetpolineStubFunctionTableSize;
  DWORD64 RetpolineStubFunctionTable;
  DWORD RetpolineStubOffset;
  DWORD RetpolineStubSize;
  DWORD64 Reserved0[2];
};

struct MiniStackFrame64 {
  MiniAddress64 AddrPC;
  MiniAddress64 AddrReturn;
  MiniAddress64 AddrFrame;
  MiniAddress64 AddrStack;
  MiniAddress64 AddrBStore;
  PVOID FuncTableEntry;
  DWORD64 Params[4];
  BOOL Far;
  BOOL Virtual;
  DWORD64 Reserved[3];
  MiniKdHelp64 KdHelp;
};

using SymSetOptionsFn = DWORD(WINAPI*)(DWORD);
using SymInitializeFn = BOOL(WINAPI*)(HANDLE, PCSTR, BOOL);
using SymFromAddrFn = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD64, MiniSymbolInfo*);
using SymGetLineFromAddr64Fn = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD, MiniLine64*);
using SymFunctionTableAccess64Fn = PVOID(WINAPI*)(HANDLE, DWORD64);
using SymGetModuleBase64Fn = DWORD64(WINAPI*)(HANDLE, DWORD64);
using StackWalk64Fn = BOOL(WINAPI*)(DWORD, HANDLE, HANDLE, MiniStackFrame64*, PVOID,
                                    PVOID, PVOID, PVOID, PVOID);

const char* ShortFilePath(const char* path) {
  if (!path) return "";
  if (const char* p = std::strstr(path, "\\src\\")) return p + 1;
  if (const char* p = std::strstr(path, "/src/")) return p + 1;
  if (const char* p = std::strstr(path, "\\firefox\\")) return p + 1;
  if (const char* p = std::strstr(path, "/firefox/")) return p + 1;
  return path;
}

std::string ModuleAndRva(DWORD64 addr) {
  HMODULE mod = nullptr;
  char path[MAX_PATH] = {};
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(static_cast<uintptr_t>(addr)), &mod) &&
      mod && GetModuleFileNameA(mod, path, MAX_PATH)) {
    const char* base = std::strrchr(path, '\\');
    base = base ? base + 1 : path;
    const uintptr_t rva =
        static_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod);
    char buf[320];
    std::snprintf(buf, sizeof(buf), "%s+0x%llx", base,
                  static_cast<unsigned long long>(rva));
    return buf;
  }
  char buf[64];
  std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(addr));
  return buf;
}

void PrintFrame(HANDLE proc, bool symsReady, SymFromAddrFn symFromAddr,
                SymGetLineFromAddr64Fn symGetLine, const char* tag, DWORD64 addr) {
  std::string loc = ModuleAndRva(addr);
  if (symsReady && symFromAddr) {
    alignas(MiniSymbolInfo) char symBuf[sizeof(MiniSymbolInfo) + 512];
    auto* sym = reinterpret_cast<MiniSymbolInfo*>(symBuf);
    std::memset(symBuf, 0, sizeof(symBuf));
    sym->SizeOfStruct = sizeof(MiniSymbolInfo);
    sym->MaxNameLen = 500;
    DWORD64 disp = 0;
    if (symFromAddr(proc, addr, &disp, sym)) {
      if (symGetLine) {
        MiniLine64 line{};
        line.SizeOfStruct = sizeof(MiniLine64);
        DWORD lineDisp = 0;
        if (symGetLine(proc, addr, &lineDisp, &line) && line.FileName) {
          std::fprintf(stderr, "  %s %s %s+0x%llx (%s:%lu)\n", tag, loc.c_str(),
                       sym->Name, static_cast<unsigned long long>(disp),
                       ShortFilePath(line.FileName), line.LineNumber);
          return;
        }
      }
      std::fprintf(stderr, "  %s %s %s+0x%llx\n", tag, loc.c_str(), sym->Name,
                   static_cast<unsigned long long>(disp));
      return;
    }
  }
  std::fprintf(stderr, "  %s %s\n", tag, loc.c_str());
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* info) {
  if (!info || !info->ExceptionRecord) return EXCEPTION_EXECUTE_HANDLER;
  const auto* rec = info->ExceptionRecord;
  const DWORD64 faultAddr =
      static_cast<DWORD64>(reinterpret_cast<uintptr_t>(rec->ExceptionAddress));

  HMODULE dbghelp = LoadLibraryA("dbghelp.dll");
  SymSetOptionsFn symSetOptions = nullptr;
  SymInitializeFn symInitialize = nullptr;
  SymFromAddrFn symFromAddr = nullptr;
  SymGetLineFromAddr64Fn symGetLine = nullptr;
  SymFunctionTableAccess64Fn symFuncTable = nullptr;
  SymGetModuleBase64Fn symModBase = nullptr;
  StackWalk64Fn stackWalk64 = nullptr;
  bool symsReady = false;
  HANDLE proc = GetCurrentProcess();
  if (dbghelp) {
    symSetOptions = reinterpret_cast<SymSetOptionsFn>(GetProcAddress(dbghelp, "SymSetOptions"));
    symInitialize = reinterpret_cast<SymInitializeFn>(GetProcAddress(dbghelp, "SymInitialize"));
    symFromAddr = reinterpret_cast<SymFromAddrFn>(GetProcAddress(dbghelp, "SymFromAddr"));
    symGetLine = reinterpret_cast<SymGetLineFromAddr64Fn>(GetProcAddress(dbghelp, "SymGetLineFromAddr64"));
    symFuncTable = reinterpret_cast<SymFunctionTableAccess64Fn>(GetProcAddress(dbghelp, "SymFunctionTableAccess64"));
    symModBase = reinterpret_cast<SymGetModuleBase64Fn>(GetProcAddress(dbghelp, "SymGetModuleBase64"));
    stackWalk64 = reinterpret_cast<StackWalk64Fn>(GetProcAddress(dbghelp, "StackWalk64"));
    if (symSetOptions) symSetOptions(0x00000010 /*SYMOPT_LOAD_LINES*/ | 0x00000002 /*SYMOPT_UNDNAME*/);
    char exePath[MAX_PATH] = {};
    std::string searchPath;
    if (GetModuleFileNameA(nullptr, exePath, MAX_PATH)) {
      std::string dir(exePath);
      const size_t slash = dir.find_last_of("\\/");
      if (slash != std::string::npos) dir.resize(slash);
      searchPath = dir + ";" + dir + "\\..\\build\\runtime";
    }
    if (symInitialize) {
      symsReady = symInitialize(proc, searchPath.empty() ? nullptr : searchPath.c_str(), TRUE) != 0;
    }
  }

  std::fprintf(stderr, "\n[ruyijs-crash] code=0x%08lX addr=0x%llx\n",
               rec->ExceptionCode, static_cast<unsigned long long>(faultAddr));
  if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
    const ULONG_PTR kind = rec->ExceptionInformation[0];
    const ULONG_PTR target = rec->ExceptionInformation[1];
    const char* kindStr = kind == 0 ? "READ" : kind == 1 ? "WRITE" : kind == 8 ? "DEP" : "OTHER";
    std::fprintf(stderr, "[ruyijs-crash] access_violation kind=%s target=0x%llx\n",
                 kindStr, static_cast<unsigned long long>(target));
  }
#if defined(_M_AMD64) || defined(__x86_64__)
  if (info->ContextRecord) {
    const CONTEXT& c = *info->ContextRecord;
    std::fprintf(stderr,
                 "[ruyijs-crash] RIP=0x%llx RSP=0x%llx RBP=0x%llx RAX=0x%llx RCX=0x%llx RDX=0x%llx\n",
                 static_cast<unsigned long long>(c.Rip),
                 static_cast<unsigned long long>(c.Rsp),
                 static_cast<unsigned long long>(c.Rbp),
                 static_cast<unsigned long long>(c.Rax),
                 static_cast<unsigned long long>(c.Rcx),
                 static_cast<unsigned long long>(c.Rdx));
  }
#endif
  PrintFrame(proc, symsReady, symFromAddr, symGetLine, "#EX", faultAddr);

  unsigned printed = 0;
#if defined(_M_AMD64) || defined(__x86_64__)
  if (info->ContextRecord && stackWalk64 && symFuncTable && symModBase) {
    CONTEXT walkCtx = *info->ContextRecord;
    MiniStackFrame64 frame{};
    frame.AddrPC.Offset = walkCtx.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = walkCtx.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = walkCtx.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    HANDLE thread = GetCurrentThread();
    for (unsigned i = 0; i < 24; ++i) {
      if (!stackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &frame, &walkCtx,
                       nullptr, reinterpret_cast<PVOID>(symFuncTable),
                       reinterpret_cast<PVOID>(symModBase), nullptr)) {
        break;
      }
      if (frame.AddrPC.Offset == 0) break;
      char tag[8];
      std::snprintf(tag, sizeof(tag), "#%02u", i);
      PrintFrame(proc, symsReady, symFromAddr, symGetLine, tag, frame.AddrPC.Offset);
      ++printed;
    }
  }
#endif
  if (printed <= 1) {
    void* frames[24] = {};
    const USHORT count = CaptureStackBackTrace(0, 24, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
      char tag[8];
      std::snprintf(tag, sizeof(tag), "B%02u", unsigned(i));
      PrintFrame(proc, symsReady, symFromAddr, symGetLine, tag,
                 static_cast<DWORD64>(reinterpret_cast<uintptr_t>(frames[i])));
    }
  }
  std::fflush(stderr);
  TerminateProcess(GetCurrentProcess(), rec->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

void InstallCrashDiagnostics() {
  static bool installed = false;
  if (installed) return;
  installed = true;
  SetUnhandledExceptionFilter(&CrashFilter);
}

}  // namespace ruyijs
#else
namespace ruyijs {
void InstallCrashDiagnostics() {}
}  // namespace ruyijs
#endif
