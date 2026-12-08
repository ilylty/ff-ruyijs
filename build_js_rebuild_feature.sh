#!/usr/bin/env bash
set -eu
export MSYSTEM=MSYS
export MOZILLABUILD='C:/mozilla-build'
export MOZBUILD_STATE_PATH='J:\mozbuild'
export USERPROFILE='C:\Users\jin'
export HOMEDRIVE='C:'
export HOMEPATH='\Users\jin'
export HOME='/c/Users/jin'
export PROCESSOR_ARCHITECTURE=AMD64
export PATH='/c/mozilla-build/bin:/c/mozilla-build/kdiff3:/c/mozilla-build/python3:/c/mozilla-build/python3/Scripts:/c/mozilla-build/msys2/mingw64/bin:/c/mozilla-build/msys2/usr/bin:/c/Windows/system32:/c/Windows'
export MACH_NO_TERMINAL_FOOTER=1
export MOZ_CRASHREPORTER_DISABLE=1
# 用户已装 Windows SDK 10.0.26100.0；mach no-update 模式检测不到注册表时显式指定
export WINDOWSSDKDIR='C:\Program Files (x86)\Windows Kits\10'
# 完整版 MSVC 14.51.36231；缺此变量时 mach 选到 14.51.36231.partial，xutility 报
# _STATIC_CALL_OPERATOR 未知类型名（tools/donor.py 有兜底，但 mach 路径不走它）
export VC_PATH='J:\mozbuild\vs\VC\Tools\MSVC\14.51.36231'
cd /j/workspace/ff-ruyijs-feature/firefox
export MOZCONFIG="J:\workspace\ff-ruyijs-feature\ci\firefox\windows\mozconfig.js"
/c/mozilla-build/python3/python3.exe -u ./mach --no-interactive build </dev/null
