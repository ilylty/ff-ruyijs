#!/usr/bin/env bash
# Alpine Linux (musl) build of ruyijs against the Firefox 160.0 source in firefox/.
# Intended for python:3.14-alpine3.21 containers on x86_64 or aarch64:
#   ci/linux/build-musl.sh deps|donor|shell|necko|wheel|test
set -euo pipefail
step="${1:?usage: build-musl.sh deps|donor|shell|necko|wheel|test}"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$root"
firefox="${FIREFOX_SOURCE:-$root/firefox}"
donor="${RUYIJS_DONOR_OBJ:-$root/obj/js-musl}"
jobs="${JOBS:-$(nproc)}"
export PATH="/root/.cargo/bin:/usr/local/bin:$PATH"
export CC="${CC:-clang}" CXX="${CXX:-clang++}"
objdump="${LLVM_OBJDUMP:-llvm-objdump}"
python="${PYTHON:-$(command -v python3)}"

case "$step" in
  deps)
    apk add --no-cache \
      bash curl git tar xz cmake ninja pkgconf patchelf make perl \
      clang g++ llvm lld llvm-dev clang-dev \
      rustup \
      libffi-dev zlib-dev fontconfig-dev freetype-dev harfbuzz-dev \
      openssl-dev libwebp-dev lcms2-dev linux-headers
    if [ ! -x /root/.cargo/bin/rustc ]; then
      rustup-init -y --default-toolchain stable --profile minimal --no-modify-path
    fi
    if [ ! -x /root/.cargo/bin/cbindgen ]; then
      cargo install cbindgen --version 0.29.4 --locked
    fi
    arch="$(uname -m)"
    for d in /usr/include/c++/*/"${arch}-alpine-linux-musl" /usr/lib/gcc/"${arch}-alpine-linux-musl"; do
      if [ -e "$d" ]; then
        ln -sfn "$(basename "$d")" "$(dirname "$d")/${arch}-unknown-linux-musl"
      fi
    done
    if [ ! -f /usr/include/stb/stb_image.h ]; then
      mkdir -p /usr/include/stb
      curl -fsSL https://raw.githubusercontent.com/nothings/stb/master/stb_image.h -o /usr/include/stb/stb_image.h
    fi
    "$CXX" --target="${arch}-unknown-linux-musl" -std=gnu++20 -x c++ -E - >/dev/null <<< '#include <version>'
    "$python" --version
    "$CXX" --version | head -1; rustc --version; cbindgen --version; cmake --version | head -1 ;;
  donor)
    mkdir -p "$donor"
    cd "$donor"
    PYTHON3="${DONOR_PYTHON:-$python}" LLVM_OBJDUMP="$objdump" \
      "$firefox/js/src/configure" --enable-project=js \
      --disable-bootstrap \
      --enable-optimize --disable-debug --disable-tests --disable-jemalloc \
      --enable-shared-js --with-system-zlib
    make -j"$jobs" ;;
  shell)
    "$python" -B tools/build_linux.py --donor-obj "$donor" --jobs "$jobs"
    ls -l dist/js dist/libruyijs_client.so ;;
  necko)
    RUSTFLAGS="-C target-feature=-crt-static ${RUSTFLAGS:-}" "$python" -B tools/build_necko_linux.py --firefox-source "$firefox" --jobs "$jobs" --http3
    cat vendor/necko-derived/python/backend.json ;;
  wheel)
    "$python" -m pip install --quiet "setuptools>=77" wheel "packaging>=24"
    "$python" -m pip wheel --no-deps --no-build-isolation -w wheelhouse .
    ls -l wheelhouse ;;
  test)
    venv="${RUNNER_TEMP:-/tmp}/wheel-test-musl"
    rm -rf "$venv"
    "$python" -m venv "$venv"
    "$venv/bin/python" -m pip install --quiet --no-index wheelhouse/*.whl
    cd "${RUNNER_TEMP:-/tmp}"
    clean=(env -u PYTHONPATH -u RUYIJS_SHELL -u LD_LIBRARY_PATH)
    "${clean[@]}" "$venv/bin/python" -c "import ruyijs; print(ruyijs.__version__, ruyijs.get_runtime_path())"
    "${clean[@]}" "$venv/bin/python" "$root/ci/smoke_test.py"
    "${clean[@]}" "$venv/bin/python" "$root/ci/helper_check.py" ;;
  *)
    echo "unknown step: $step" >&2; exit 1 ;;
esac
