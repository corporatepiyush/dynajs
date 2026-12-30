#!/bin/sh
# Builds dynajs with dyna:sdl + dyna:ui (and dyna:raylib when present in the host build) into an
# iOS .app bundle (iphonesimulator by default, or iphoneos) and runs it on an iOS Simulator.
# Everything lands in .obj-ios/ (gitignored). Requires macOS with Xcode command-line tools.
#
#   tools/ios/build-ios.sh build APP.js      SDL3 (+ raylib) for iOS, engine, DynaJS.app
#   tools/ios/build-ios.sh preboot           start booting an available iPhone simulator asynchronously
#   tools/ios/build-ios.sh sim               boot (or wait for) an available iPhone simulator
#   tools/ios/build-ios.sh run APP.js        build, install, and launch on the booted simulator
#   tools/ios/build-ios.sh log               print the running app's Documents/dynajs.log
#   tools/ios/build-ios.sh smoke             build, install and verify demo.js on the simulator (smoke.js)
#
# Env: IOS_SDK (default iphonesimulator; also iphoneos), IOS_ARCH (default arm64; also x86_64),
#      IOS_MIN (default 15.0), IOS_RAYLIB (auto|1|0), IOS_SIGN (default -), IOS_OUT.
# Needs: a host build with SDL3=1 UI=1 [RAYLIB=1] ./build.sh release done once (.obj/repl_src.inc
# and .obj/release/rules.mk come from it), Xcode (xcrun, codesign), cmake, and ninja.
set -eu

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${IOS_OUT:-$ROOT/.obj-ios}
IOS_SDK=${IOS_SDK:-iphonesimulator}
IOS_ARCH=${IOS_ARCH:-arm64}
IOS_MIN=${IOS_MIN:-15.0}
IOS_SIGN=${IOS_SIGN:--}
PKG=org.dynajs.app
SDL_VER=3.4.22
SDL_SHA=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
SDL_URL=https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL3-$SDL_VER.tar.gz
SDL_SRC=$ROOT/third_party/ios/SDL3-$SDL_VER
RAYLIB_VER=6.2
RAYLIB_COMMIT=02566453880e06bec97f5b8160fa6fe1e98397ca
RAYLIB_SRC=$ROOT/third_party/ios/raylib-$RAYLIB_VER
WITH_RAYLIB=0

die(){ echo "ios: $*" >&2; exit 1; }

sha256_of(){
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    sha256sum "$1" | awk '{print $1}'
  fi
}

sim_tools_find(){
  [ "$(uname -s)" = Darwin ] || die "iOS Simulator requires macOS with Xcode installed"
  command -v xcrun >/dev/null 2>&1 || die "xcrun not found (install Xcode and run xcode-select --install)"
}

tools_find(){
  sim_tools_find
  command -v cmake >/dev/null 2>&1 || die "cmake not found (brew install cmake)"
  SDK_PATH=$(xcrun --sdk "$IOS_SDK" --show-sdk-path 2>/dev/null) || die "no Xcode SDK for '$IOS_SDK'"
  CLANG=$(xcrun --sdk "$IOS_SDK" --find clang 2>/dev/null) || die "clang not found in $IOS_SDK SDK"
  AR=$(xcrun --sdk "$IOS_SDK" --find ar 2>/dev/null) || die "ar not found in $IOS_SDK SDK"
  case "$IOS_SDK" in
    iphonesimulator) MIN_FLAG="-mios-simulator-version-min=$IOS_MIN" ;;
    iphoneos)        MIN_FLAG="-miphoneos-version-min=$IOS_MIN" ;;
    *) die "unsupported IOS_SDK: $IOS_SDK (use iphonesimulator or iphoneos)" ;;
  esac
  CC="$CLANG -arch $IOS_ARCH -isysroot $SDK_PATH $MIN_FLAG"
  GEN=""
  command -v ninja >/dev/null 2>&1 && GEN="-G Ninja"
}

detect_raylib(){
  case "${IOS_RAYLIB:-auto}" in
    1) WITH_RAYLIB=1 ;;
    0) WITH_RAYLIB=0 ;;
    auto)
      if [ -f "$ROOT/.obj/release/flags.env" ] && grep -q -- '-DCONFIG_RAYLIB' "$ROOT/.obj/release/flags.env"; then
        WITH_RAYLIB=1
      else
        WITH_RAYLIB=0
      fi ;;
    *) die "IOS_RAYLIB must be auto, 1, or 0" ;;
  esac
}

sdl_build(){
  [ -f "$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH/lib/libSDL3.a" ] && return 0
  if [ ! -d "$SDL_SRC" ]; then
    mkdir -p "$ROOT/third_party/ios/dl"
    tgz=$ROOT/third_party/ios/dl/SDL3-$SDL_VER.tar.gz
    [ -f "$tgz" ] || curl -fsSL -o "$tgz" "$SDL_URL"
    got=$(sha256_of "$tgz")
    [ "$got" = "$SDL_SHA" ] || die "SDL3-$SDL_VER.tar.gz sha256 is $got, expected $SDL_SHA"
    tar -xzf "$tgz" -C "$ROOT/third_party/ios"
  fi
  echo "ios: building SDL3 $SDL_VER for $IOS_SDK ($IOS_ARCH, iOS $IOS_MIN+)"
  # shellcheck disable=SC2086
  cmake -S "$SDL_SRC" -B "$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH-build" $GEN \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$SDK_PATH" \
    -DCMAKE_OSX_ARCHITECTURES="$IOS_ARCH" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$IOS_MIN" \
    -DCMAKE_BUILD_TYPE=Release \
    -DSDL_SHARED=OFF -DSDL_STATIC=ON \
    -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
    -DCMAKE_INSTALL_PREFIX="$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH" > "$OUT/sdl3.log" 2>&1 \
    && cmake --build "$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH-build" -j "$(sysctl -n hw.ncpu)" >> "$OUT/sdl3.log" 2>&1 \
    && cmake --install "$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH-build" >> "$OUT/sdl3.log" 2>&1 \
    || { tail -40 "$OUT/sdl3.log"; die "SDL3 build failed -- log: $OUT/sdl3.log"; }
}

raylib_build(){
  [ "$WITH_RAYLIB" -eq 1 ] || return 0
  [ -f "$OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH/lib/libraylib.a" ] && return 0
  if [ ! -d "$RAYLIB_SRC" ]; then
    mkdir -p "$ROOT/third_party/ios"
    git clone --quiet --depth 1 --branch "$RAYLIB_VER" https://github.com/raysan5/raylib.git "$RAYLIB_SRC" \
      || die "could not clone raylib $RAYLIB_VER"
  fi
  got=$(git -C "$RAYLIB_SRC" rev-parse HEAD)
  [ "$got" = "$RAYLIB_COMMIT" ] || die "raylib tag $RAYLIB_VER resolved to $got, not pinned $RAYLIB_COMMIT"
  echo "ios: building raylib $RAYLIB_VER (PLATFORM=SDL, GLES2) for $IOS_SDK ($IOS_ARCH)"
  mkdir -p "$OUT/raylib-ios-wrap"
  cat > "$OUT/raylib-ios-wrap/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.22)
project(raylib_ios_wrap C OBJC)
add_subdirectory("${RAYLIB_SRC_DIR}" raylib_sub)
set_source_files_properties("${RAYLIB_SRC_DIR}/src/raudio.c" TARGET_DIRECTORY raylib
  PROPERTIES COMPILE_OPTIONS "-x;objective-c;-DMA_NO_RUNTIME_LINKING")
EOF
  # shellcheck disable=SC2086
  cmake -S "$OUT/raylib-ios-wrap" -B "$OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH-build" $GEN \
    -DRAYLIB_SRC_DIR="$RAYLIB_SRC" \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$SDK_PATH" \
    -DCMAKE_OSX_ARCHITECTURES="$IOS_ARCH" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$IOS_MIN" \
    -DCMAKE_BUILD_TYPE=Release \
    -DPLATFORM=SDL -DOPENGL_VERSION="ES 2.0" -DBUILD_SHARED_LIBS=OFF -DBUILD_EXAMPLES=OFF \
    -DSDL3_DIR="$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH/lib/cmake/SDL3" \
    -DCMAKE_FIND_ROOT_PATH="$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH" \
    -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=BOTH \
    -DCMAKE_INSTALL_PREFIX="$OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH" > "$OUT/raylib.log" 2>&1 \
    && cmake --build "$OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH-build" -j "$(sysctl -n hw.ncpu)" >> "$OUT/raylib.log" 2>&1 \
    && cmake --install "$OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH-build" >> "$OUT/raylib.log" 2>&1 \
    || { tail -40 "$OUT/raylib.log"; die "raylib build failed -- log: $OUT/raylib.log"; }
}

KEEP_MODULES="file libc metrics net-tcp http netip sdl ui"
SKIP_TOP="dyna-tls dyna-uring dyna-aio-uring dyna-bench dyna-ui-raylib"
SKIP_CORE="src/core/dyn-pqk.c src/core/dyn-wgcrypto.c"
SKIP_CORE_DIRS="pty tty kv audiok canvask imgk pdfk svg crawlkit ctapk dkim ftpk grpck imapk mailk meshk mqttk mysqlk natsk otelk pop3k s3k smppk webauthnk arrowk decnum docdb fstk ftsk graphk lak mlk mmapds nnk parquetk sketchk tensork textk trfk tsk vec"
MODULE_DEFINES="-DCONFIG_NATIVE_MODULE_FILE -DCONFIG_NATIVE_MODULE_NET -DDYN_POOL_FORCE_GENERIC"
ENGINE_REBUILT=1

engine_build(){
  [ -f "$ROOT/.obj/repl_src.inc" ] && [ -f "$ROOT/.obj/release/flags.env" ] \
    || die ".obj/repl_src.inc and compile lines come from the host build: run SDL3=1 UI=1 ./build.sh release first"
  OBJ_DIR="$OUT/obj-$IOS_SDK-$IOS_ARCH"
  mkdir -p "$OBJ_DIR"
  (cd "$ROOT" && ./dynajs tools/cc-lines.js .obj/release) > "$OUT/cc-lines.txt" || die "tools/cc-lines.js failed"
  grep -q -- '-DCONFIG_SDL3' "$OUT/cc-lines.txt" && grep -q -- '-DCONFIG_UI' "$OUT/cc-lines.txt" && grep -q ' src/modules/sdl/' "$OUT/cc-lines.txt" \
    || die "the last host build has no dyna:sdl/dyna:ui: run SDL3=1 UI=1 ./build.sh release first"
  if [ "$WITH_RAYLIB" -eq 1 ]; then
    grep -q -- '-DCONFIG_RAYLIB' "$OUT/cc-lines.txt" && grep -q ' src/modules/raylib/' "$OUT/cc-lines.txt" \
      || die "IOS_RAYLIB=1 needs a host build with RAYLIB=1: run SDL3=1 RAYLIB=1 UI=1 ./build.sh release first"
    KEEP_MODULES="$KEEP_MODULES raylib"
    SKIP_TOP="dyna-tls dyna-uring dyna-aio-uring dyna-bench"
  fi
  rl_inc=""
  [ "$WITH_RAYLIB" -eq 1 ] && rl_inc="-isystem $OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH/include"
  : > "$OUT/objs.txt"; : > "$OUT/all-jobs.txt"
  awk \
    -v cc="$CC" \
    -v out="$OBJ_DIR" \
    -v inc="$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH/include" \
    -v rl_inc="$rl_inc" \
    -v with_rl="$WITH_RAYLIB" \
    -v mod_defs="$MODULE_DEFINES" \
    -v keep_mods_s="$KEEP_MODULES" \
    -v skip_top_s="$SKIP_TOP" \
    -v skip_core_s="$SKIP_CORE" \
    -v skip_core_dirs_s="$SKIP_CORE_DIRS" \
    -v objs_file="$OUT/objs.txt" \
    -v jobs_file="$OUT/all-jobs.txt" '
    BEGIN {
      n = split(keep_mods_s, a, " "); for (i = 1; i <= n; i++) keep_mods[a[i]] = 1
      n = split(skip_top_s, a, " "); for (i = 1; i <= n; i++) skip_top[a[i]] = 1
      n = split(skip_core_s, a, " "); for (i = 1; i <= n; i++) skip_core[a[i]] = 1
      n = split(skip_core_dirs_s, a, " "); for (i = 1; i <= n; i++) skip_core_dirs[a[i]] = 1
    }
    {
      src = $NF
      if (src in seen) next
      if (src in skip_core) next
      nparts = split(src, parts, "/")
      if (nparts < 2 || parts[1] != "src") next
      if (nparts >= 3 && parts[2] == "modules") {
        if (!(parts[3] in keep_mods)) next
      } else if (nparts >= 3 && parts[2] == "core") {
        if (parts[3] in skip_core_dirs) next
      } else if (nparts == 2) {
        base = substr(parts[2], 1, length(parts[2]) - 2)
        if (base in skip_top) next
      }
      rel_o = substr(src, 1, length(src) - 2) ".o"
      if (NF < 3 || $(NF - 2) != "-o" || $(NF - 1) != ".obj/release/" rel_o) next
      seen[src] = 1
      obj = out "/" rel_o
      extra = mod_defs
      post = ""
      if (src == "src/dyna-cli.c") {
        extra = "-Dmain=dyn_cli_main " mod_defs
        post = " -Wno-missing-prototypes"
      }
      cmd = cc " -isystem " inc (rl_inc != "" ? " " rl_inc : "") " " extra
      for (i = 2; i <= NF; i++) {
        t = $i
        if (t ~ /^-DCONFIG_NATIVE_MODULE_/ || t == "-DCONFIG_SQLITE" || t == "-DCONFIG_ZSTD" || t == "-DCONFIG_BROTLI" || t == "-DCONFIG_OPENSSL" || t == "-DCONFIG_TLS" || t == "-DCONFIG_IO_URING" || t == "-DCONFIG_SYSTEMLIBM") continue
        if (with_rl != 1 && t == "-DCONFIG_RAYLIB") continue
        if (t ~ /^-fcf-protection/ || t == "-fstack-clash-protection" || t ~ /^-fzero-call-used-regs/ || t == "-fPIE" || t == "-Werror") continue
        if (t ~ /^-I\/(opt\/homebrew|usr\/local|home\/[^\/]+\/\.brew|home\/linuxbrew|home\/[^\/]+\/\.local)/) continue
        if (t == "-isystem" && (i + 1) <= NF && $(i + 1) ~ /^\/(opt\/homebrew|usr\/local|home\/[^\/]+\/\.brew|home\/linuxbrew|home\/[^\/]+\/\.local)/) { i++; continue }
        if (t ~ /^\.obj\/release\//) t = out "/" substr(t, 14)
        cmd = cmd " " t
      }
      if (post != "") cmd = cmd post
      print obj > objs_file
      print src "\t" obj "\t" cmd > jobs_file
    }
    END {
      close(objs_file)
      close(jobs_file)
      if (!("src/dyna-cli.c" in seen)) { print "ios: tools/cc-lines.js printed no line for src/dyna-cli.c" > "/dev/stderr"; exit 1 }
      if (!("src/dyna-repl.c" in seen)) { print "ios: tools/cc-lines.js printed no line for src/dyna-repl.c" > "/dev/stderr"; exit 1 }
    }
  ' "$OUT/cc-lines.txt" || die "failed to generate iOS compile jobs"

  sed 's|/[^/]*$||' "$OUT/objs.txt" | sort -u | xargs mkdir -p

  flags_hash=$(sha256_of "$ROOT/.obj/release/flags.env")
  config_stamp="$CC|$WITH_RAYLIB|$SDL_VER|$RAYLIB_VER|$IOS_SDK|$IOS_ARCH|$MODULE_DEFINES|$flags_hash"
  stamp_file="$OBJ_DIR/.config.stamp"
  stamp_ok=0
  if [ -f "$stamp_file" ] && [ "$(cat "$stamp_file")" = "$config_stamp" ]; then
    if [ -z "$(find "$ROOT/src" "$ROOT/third_party/ui" \( -name '*.h' -o -name '*.inc.c' -o -name '*.inc' \) -newer "$stamp_file" 2>/dev/null | sed -n '1p')" ]; then
      stamp_ok=1
    fi
  fi

  total=$(wc -l < "$OUT/all-jobs.txt" | tr -d ' ')
  : > "$OUT/jobs.txt"
  if [ "$stamp_ok" -eq 0 ]; then
    cut -f3- "$OUT/all-jobs.txt" > "$OUT/jobs.txt"
    dirty=$total
  else
    dirty=0
    TAB=$(printf '\t')
    while IFS="$TAB" read -r src obj cmd; do
      if [ -f "$obj" ] && [ "$obj" -nt "$ROOT/$src" ] \
         && { [ "$src" != "src/dyna-repl.c" ] || [ "$obj" -nt "$ROOT/.obj/repl_src.inc" ]; }; then
        continue
      fi
      printf '%s\n' "$cmd" >> "$OUT/jobs.txt"
      dirty=$((dirty + 1))
    done < "$OUT/all-jobs.txt"
  fi

  ENGINE_REBUILT=0
  if [ "$dirty" -gt 0 ]; then
    ENGINE_REBUILT=1
    echo "ios: compiling $dirty/$total engine objects ($IOS_SDK/$IOS_ARCH, raylib=$WITH_RAYLIB)"
    : > "$OUT/compile.log"
    tr '\n' '\0' < "$OUT/jobs.txt" \
      | xargs -0 -n 1 -P "$(sysctl -n hw.ncpu)" sh -c 'cd "$1" || exit 255; eval "$3" 2>> "$2" || { echo "FAILED: $3" >> "$2"; exit 255; }' _ "$ROOT" "$OUT/compile.log" \
      || { tail -40 "$OUT/compile.log"; die "engine compile failed -- log: $OUT/compile.log"; }
  fi

  if [ "$stamp_ok" -eq 0 ] || [ ! -f "$OBJ_DIR/ios-main.o" ] || [ "$ROOT/tools/ios/main.m" -nt "$OBJ_DIR/ios-main.o" ]; then
    ENGINE_REBUILT=1
    # shellcheck disable=SC2086
    $CC -fobjc-arc -isystem "$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH/include" -I"$ROOT" -I"$ROOT/src" -O2 -Wall \
      -c "$ROOT/tools/ios/main.m" -o "$OBJ_DIR/ios-main.o"
  fi

  if [ "$dirty" -gt 0 ] || [ ! -f "$OBJ_DIR/libengine.a" ] || [ ! -f "$OBJ_DIR/.objs.list" ] || ! cmp -s "$OUT/objs.txt" "$OBJ_DIR/.objs.list"; then
    ENGINE_REBUILT=1
    rm -f "$OBJ_DIR/libengine.a"
    xargs "$AR" rcs "$OBJ_DIR/libengine.a" < "$OUT/objs.txt" || die "ar failed"
    cp "$OUT/objs.txt" "$OBJ_DIR/.objs.list"
  fi

  if [ "$ENGINE_REBUILT" -eq 0 ]; then
    echo "ios: engine up to date ($total objects, $IOS_SDK/$IOS_ARCH, raylib=$WITH_RAYLIB)"
  else
    printf '%s\n' "$config_stamp" > "$stamp_file"
  fi
}

app_build(){
  app="$1"
  [ -f "$app" ] || die "no such app script: $app"
  OBJ_DIR="$OUT/obj-$IOS_SDK-$IOS_ARCH"
  BUNDLE="$OUT/DynaJS.app"
  app_stamp="$OUT/app-$IOS_SDK-$IOS_ARCH.stamp"
  want_stamp="$IOS_SIGN|$WITH_RAYLIB|$IOS_SDK|$IOS_ARCH"
  if [ "$ENGINE_REBUILT" -eq 0 ] \
     && [ -x "$BUNDLE/DynaJS" ] && [ -f "$BUNDLE/Info.plist" ] && [ -f "$BUNDLE/dynajs-app.js" ] \
     && [ -f "$app_stamp" ] && [ "$(cat "$app_stamp")" = "$want_stamp" ] \
     && [ ! "$OBJ_DIR/libengine.a" -nt "$BUNDLE/DynaJS" ] \
     && [ ! "$OBJ_DIR/ios-main.o" -nt "$BUNDLE/DynaJS" ] \
     && [ ! "$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH/lib/libSDL3.a" -nt "$BUNDLE/DynaJS" ] \
     && { [ "$WITH_RAYLIB" -ne 1 ] || [ ! "$OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH/lib/libraylib.a" -nt "$BUNDLE/DynaJS" ]; } \
     && cmp -s "$ROOT/tools/ios/Info.plist" "$BUNDLE/Info.plist" \
     && cmp -s "$app" "$BUNDLE/dynajs-app.js"; then
    echo "ios: $BUNDLE up to date ($(du -sh "$BUNDLE" | awk '{print $1}'))"
    return 0
  fi
  rm -rf "$BUNDLE" && mkdir -p "$BUNDLE"
  rl_libs=""
  [ "$WITH_RAYLIB" -eq 1 ] && rl_libs="$OUT/raylib-$RAYLIB_VER-$IOS_SDK-$IOS_ARCH/lib/libraylib.a -framework OpenGLES"
  # shellcheck disable=SC2086
  $CC -ObjC -o "$BUNDLE/DynaJS" \
    "$OBJ_DIR/ios-main.o" "$OBJ_DIR/src/dyna-cli.o" "$OBJ_DIR/src/dyna-repl.o" "$OBJ_DIR/libengine.a" \
    $rl_libs "$OUT/sdl3-$SDL_VER-$IOS_SDK-$IOS_ARCH/lib/libSDL3.a" \
    -framework UIKit -framework Foundation -framework Metal -framework QuartzCore \
    -framework CoreGraphics -framework CoreMotion -framework CoreHaptics -framework GameController \
    -framework AudioToolbox -framework AVFoundation -framework CoreAudio -framework CoreVideo \
    -framework CoreBluetooth -framework CoreMedia \
    -framework CoreFoundation -lcompression -liconv -lm -lpthread \
    || die "DynaJS.app link failed"
  cp "$ROOT/tools/ios/Info.plist" "$BUNDLE/Info.plist"
  cp "$app" "$BUNDLE/dynajs-app.js"
  codesign --force --sign "$IOS_SIGN" "$BUNDLE" >/dev/null 2>&1 || true
  printf '%s\n' "$want_stamp" > "$app_stamp"
  echo "ios: $BUNDLE ($(du -sh "$BUNDLE" | awk '{print $1}'))"
}

pick_sim_udid(){
  devs=$(xcrun simctl list devices available 2>/dev/null || true)
  UDID=$(printf '%s\n' "$devs" | awk -F '[()]' '/iPhone/ && !/unavailable/ && NF >= 5 && ($(NF - 1) == "Booted" || $(NF - 1) == "Booting") {print $(NF - 3); exit}')
  if [ -n "$UDID" ]; then
    printf '%s\n' "$UDID"
    return 0
  fi
  UDID=$(printf '%s\n' "$devs" | awk -F '[()]' '/iPhone/ && !/unavailable/ && NF >= 5 {print $(NF - 3); exit}')
  [ -n "$UDID" ] || die "no available iPhone simulator found (install an iOS Simulator runtime in Xcode)"
  printf '%s\n' "$UDID"
}

sim_preboot(){
  UDID=$(pick_sim_udid)
  if xcrun simctl list devices booted 2>/dev/null | grep -q "$UDID"; then
    echo "ios: simulator $UDID already booted"
    return 0
  fi
  echo "ios: pre-booting simulator $UDID"
  xcrun simctl boot "$UDID" >/dev/null 2>&1 </dev/null &
}

sim_up(){
  UDID=$(pick_sim_udid)
  if xcrun simctl list devices booted 2>/dev/null | grep -q "$UDID"; then
    xcrun simctl bootstatus "$UDID" -b
    return 0
  fi
  echo "ios: booting simulator $UDID"
  xcrun simctl boot "$UDID" >/dev/null 2>&1 || true
  xcrun simctl bootstatus "$UDID" -b
}

app_log(){
  c=$(xcrun simctl get_app_container booted "$PKG" data 2>/dev/null || true)
  [ -n "$c" ] && [ -f "$c/Documents/dynajs.log" ] && cat "$c/Documents/dynajs.log" || true
}

cmd=${1:-}; [ $# -gt 0 ] && shift
mkdir -p "$OUT"
case "$cmd" in
  build)   [ $# -ge 1 ] || die "usage: build APP.js"; tools_find; detect_raylib; sdl_build; raylib_build; engine_build; app_build "$1" ;;
  preboot) sim_tools_find; sim_preboot ;;
  sim)     sim_tools_find; sim_up ;;
  run)     [ $# -ge 1 ] || die "usage: run APP.js"; tools_find; detect_raylib; sdl_build; raylib_build; engine_build; app_build "$1"; sim_up
           xcrun simctl install booted "$OUT/DynaJS.app"
           xcrun simctl terminate booted "$PKG" >/dev/null 2>&1 || true
           xcrun simctl launch booted "$PKG"
           echo "ios: launched $PKG" ;;
  log)     sim_tools_find; app_log ;;
  smoke)   tools_find; detect_raylib; sdl_build; raylib_build; engine_build; app_build "$ROOT/tools/android/demo.js"; sim_up
           xcrun simctl install booted "$OUT/DynaJS.app"
           "$ROOT/dynajs" "$ROOT/tools/ios/smoke.js" run ;;
  *) sed -n '2,16p' "$0"; exit 2 ;;
esac
