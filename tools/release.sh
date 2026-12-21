#!/usr/bin/env bash
# Build an openport release on this machine, without CI:
#
#   tools/release.sh [--skip-tests] [--no-docker] [--allow-dirty] [--deps-dir DIR] [--publish]
#
# Checks and builds the web terminal and the engine, runs every test, then writes
# to dist/:
#   openport-VERSION-OS-ARCH.tar.gz   this machine's build: bin/, share/openport/web, docs
#   SHA256SUMS, RELEASE_NOTES.md
#   linux/openport-VERSION-linux-ARCH.tar.gz  the Linux build from the Docker image, to
#                                     try locally; never attached
# and tags the Docker image openport:VERSION after a smoke test. VERSION comes from
# CMakeLists.txt. Nothing leaves the machine unless --publish is given: then it creates
# a draft GitHub release for vVERSION at this commit with gh, or refreshes the draft's
# files, notes and commit when one exists, and checks that the draft holds this
# machine's archive and SHA256SUMS. It never publishes the draft, and creates none when
# this machine cannot build the archive. GitHub creates the tag when you publish the
# draft, so a draft can wait for more commits without tagging the wrong one. Publishing
# it starts the release workflow, which builds both Linux archives and their packages
# and adds them to SHA256SUMS; this script's own Linux archive would only be replaced.
# After publishing the final archives and SHA256SUMS, run tools/update_formula.sh VERSION
# and commit Formula/openport.rb to the default branch to update the Homebrew tap.
# The macOS archive runs on OPENPORT_MACOS_FLOOR (CMakeLists.txt) and later, so this
# Mac's build is one only when the OpenSSL and zstd it links statically were built for
# that macOS or an older one, as Homebrew's are on a Mac that old. On a newer Mac,
# --deps-dir DIR builds both for that macOS first, in build-release-deps/. DIR holds
# their upstream source releases, one openssl-*.tar.gz and one zstd-*.tar.gz, and a
# SHA256SUMS with the checksum upstream publishes for each. Nothing is downloaded, and
# a tarball that does not match is not unpacked. Without it such a Mac builds and tests
# the engine for itself only, and --publish stops before building it.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"

tests=1 docker=1 dirty=0 publish=0 deps_dir=
while [ "$#" -gt 0 ]; do
  case "$1" in
    --skip-tests) tests=0 ;;
    --no-docker) docker=0 ;;
    --allow-dirty) dirty=1 ;;
    --publish) publish=1 ;;
    --deps-dir)
      [ "$#" -ge 2 ] && [ -d "$2" ] || { echo "release: --deps-dir needs a source directory" >&2; exit 2; }
      deps_dir="$(cd "$2" && pwd)"; shift ;;
    -h|--help) awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0 ;;
    *) echo "release: unknown option $1" >&2; exit 2 ;;
  esac
  shift
done

say() { printf '\n== %s\n' "$*"; }
need() { command -v "$1" >/dev/null || { echo "release: $1 is required" >&2; exit 1; }; }
need cmake; need npm; need git; need tar
[ "$docker" = 1 ] && need docker
[ "$publish" = 1 ] && need gh
sha() { if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi; }

version="$(awk '/^  VERSION [0-9.]+$/ { print $2; exit }' CMakeLists.txt)"
[ -n "$version" ] || { echo "release: no VERSION in CMakeLists.txt" >&2; exit 1; }
macos_floor="$(awk '/^set\(OPENPORT_MACOS_FLOOR [0-9.]+\)$/ { sub(/\)$/, "", $2); print $2; exit }' CMakeLists.txt)"
[ -n "$macos_floor" ] || { echo "release: no OPENPORT_MACOS_FLOOR in CMakeLists.txt" >&2; exit 1; }
# The newest macOS any object in these Mach-O files or static libraries is built for.
newest_macos() { otool -l "$@" 2>/dev/null | awk '$1 == "minos" { print $2 }' | sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1; }
# Whether macOS version $1 is $2 or older.
no_newer() { [ "$(printf '%s\n%s\n' "$1" "$2" | sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1)" = "$2" ]; }
commit="$(git rev-parse --short HEAD)"
if [ "$dirty" = 0 ] && [ -n "$(git status --porcelain)" ]; then
  echo "release: the working tree has changes; commit them or pass --allow-dirty" >&2
  exit 1
fi
if [ "$publish" = 1 ] && git rev-parse -q --verify "refs/tags/v$version" >/dev/null; then
  echo "release: v$version is already tagged; raise VERSION in CMakeLists.txt first" >&2
  exit 1
fi
# One compiler per processor: with no number, --parallel lets make start them all at once.
jobs="$(getconf _NPROCESSORS_ONLN)"
os="$(uname -s | tr '[:upper:]' '[:lower:]')"
arch="$(uname -m)"
openssl_source='' zstd_source=''
if [ -n "$deps_dir" ]; then
  [ "$os" = darwin ] || { echo "release: --deps-dir is for the macOS archive; other systems link their own OpenSSL and zstd" >&2; exit 2; }
  need make; need perl
  # The one source tarball of $1 in --deps-dir, if SHA256SUMS there has its checksum.
  checked_source() {
    local found expected
    found="$(find "$deps_dir" -maxdepth 1 -type f -name "$1-*.tar.gz")"
    if [ -z "$found" ] || [ "$(wc -l <<<"$found")" -ne 1 ]; then
      echo "release: $deps_dir needs exactly one $1-*.tar.gz" >&2
      return 1
    fi
    expected="$(awk -v name="${found##*/}" '$2 == name || $2 == "*" name { print tolower($1) }' "$deps_dir/SHA256SUMS")" || return 1
    if [[ ! "$expected" =~ ^[0-9a-f]{64}$ ]] || [ "$(sha "$found" | awk '{ print $1 }')" != "$expected" ]; then
      echo "release: ${found##*/} does not match one checksum in $deps_dir/SHA256SUMS" >&2
      return 1
    fi
    printf '%s\n' "$found"
  }
  openssl_source="$(checked_source openssl)"
  zstd_source="$(checked_source zstd)"
fi
dist="$root/dist"
rm -rf "$dist"
mkdir -p "$dist"
echo "openport $version ($commit) on $os/$arch"

say "Web terminal"
(
  cd web
  npm ci --no-audit --no-fund
  npx tsc -p tsconfig.json
  [ "$tests" = 1 ] && npx vitest run
  npx vite build
)

say "Engine ($os/$arch)"
build="$root/build-release"
# macOS has no OpenSSL or zstd of its own: its archive links them statically.
static="$([ "$os" = darwin ] && echo ON || echo OFF)"
# Source paths are compiled in relative to the checkout (./src/...), so the archive
# names no directory of this machine's and builds the same wherever it is checked out.
# The static libraries are looked for afresh: a run with --deps-dir caches its own.
configure() {
  cmake -S . -B "$build" -U 'OPENSSL_*' -U 'OPENPORT_ZSTD_*' -U zstd_DIR \
    -DCMAKE_BUILD_TYPE=Release -DOPENPORT_BUILD_BENCHMARKS=OFF \
    -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$root=." \
    -DOPENPORT_STATIC_DEPS="$static" -DOPENPORT_BUILD_TESTS="$([ "$tests" = 1 ] && echo ON || echo OFF)" "$@" >/dev/null
}
cached() { sed -n "s/^$1:[A-Z]*=//p" "$build/CMakeCache.txt"; }
# The checked OpenSSL and zstd sources, built static for the floor.
static_deps=()
if [ -n "$deps_dir" ]; then
  say "Static OpenSSL and zstd for macOS $macos_floor"
  deps_build="$root/build-release-deps"
  rm -rf "$deps_build"
  mkdir -p "$deps_build/openssl" "$deps_build/zstd"
  tar -xzf "$openssl_source" -C "$deps_build/openssl" --strip-components=1
  tar -xzf "$zstd_source" -C "$deps_build/zstd" --strip-components=1
  export MACOSX_DEPLOYMENT_TARGET="$macos_floor"
  # libcrypto compiles in the directories it was configured with: its configuration
  # file, trust store and loadable modules. These are macOS's own, which only root can
  # write, rather than paths on this machine; DESTDIR keeps the install out of them.
  prefix="$deps_build/root/usr"
  (
    cd "$deps_build/openssl" &&
      ./Configure "darwin64-$arch-cc" no-shared no-tests --prefix=/usr --openssldir=/etc/ssl --libdir=lib &&
      make -j "$jobs" && make install_sw DESTDIR="$deps_build/root"
  ) > "$deps_build/openssl.log" 2>&1 || { tail -n 40 "$deps_build/openssl.log" >&2; echo "release: OpenSSL did not build" >&2; exit 1; }
  {
    cmake -S "$deps_build/zstd/build/cmake" -B "$deps_build/zstd-build" -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
      -DZSTD_BUILD_SHARED=OFF -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_TESTS=OFF &&
      cmake --build "$deps_build/zstd-build" --parallel "$jobs" &&
      cmake --install "$deps_build/zstd-build"
  } > "$deps_build/zstd.log" 2>&1 || { tail -n 40 "$deps_build/zstd.log" >&2; echo "release: zstd did not build" >&2; exit 1; }
  static_deps=(-DOPENSSL_ROOT_DIR="$prefix" -DOPENSSL_INCLUDE_DIR="$prefix/include"
    -DOPENSSL_SSL_LIBRARY="$prefix/lib/libssl.a" -DOPENSSL_CRYPTO_LIBRARY="$prefix/lib/libcrypto.a"
    -DOPENPORT_ZSTD_INCLUDE_DIR="$prefix/include" -DOPENPORT_ZSTD_LIBRARY="$prefix/lib/libzstd.a"
    -Dzstd_DIR="$prefix/lib/cmake/zstd")
  echo "built from ${openssl_source##*/} and ${zstd_source##*/}"
fi
native_archive=1
if [ "$os" = darwin ]; then
  # Compiled for the floor, then the static libraries it found must be no newer.
  configure -DCMAKE_OSX_DEPLOYMENT_TARGET="$macos_floor" ${static_deps[@]+"${static_deps[@]}"}
  libraries="$(newest_macos "$(cached OPENSSL_SSL_LIBRARY)" "$(cached OPENSSL_CRYPTO_LIBRARY)" "$(cached OPENPORT_ZSTD_LIBRARY)")"
  if [ -z "$libraries" ] || ! no_newer "$libraries" "$macos_floor"; then
    native_archive=0
    echo "release: the static OpenSSL and zstd here are built for macOS ${libraries:-unknown}, newer than" \
      "the archive's macOS $macos_floor, so the archive cannot be built from them" >&2
    [ -z "$deps_dir" ] || exit 1
    echo "release: --deps-dir builds both from source for macOS $macos_floor (see --help)" >&2
    # A release without its archive leaves Homebrew nothing to install.
    [ "$publish" = 0 ] || exit 1
    echo "release: building and testing the engine for this Mac only" >&2
    configure -DCMAKE_OSX_DEPLOYMENT_TARGET=
  fi
else
  configure
fi
cmake --build "$build" --parallel "$jobs"
[ "$tests" = 1 ] && ctest --test-dir "$build" --output-on-failure --parallel 8

# One archive: the binaries, the web terminal beside them, the documentation, and the
# licences of the third-party code they contain.
package() {  # package NAME SOURCE-PREFIX [DIRECTORY]; DIRECTORY defaults to dist
  local name="$1" prefix="$2" out="${3:-$dist}" stage="$dist/stage/$1"
  mkdir -p "$stage" "$out"
  cp -R "$prefix/." "$stage/"
  mkdir -p "$stage/docs"
  cp README.md LICENSE THIRD_PARTY_NOTICES.txt "$stage/"
  cp docs/*.md "$stage/docs/"
  tar -C "$dist/stage" -czf "$out/$name.tar.gz" "$name"
  echo "wrote ${out#"$root"/}/$name.tar.gz"
}
native="openport-$version-$os-$arch"
cmake --install "$build" --component openport --prefix "$dist/stage/prefix-native" >/dev/null
"$dist/stage/prefix-native/bin/openportd" --version
if [ "$os" = darwin ] && [ "$native_archive" = 1 ]; then
  # Anything but the system's own libraries would need Homebrew on the user's Mac, and
  # a program built for a newer macOS would not start on the oldest one supported.
  for binary in "$dist/stage/prefix-native/bin/"*; do
    if otool -L "$binary" | tail -n +2 | grep -v -E '^[[:space:]]+/(usr/lib|System/Library)/'; then
      echo "release: $(basename "$binary") links the libraries above, which macOS does not have" >&2
      exit 1
    fi
    built_for="$(newest_macos "$binary")"
    if [ -z "$built_for" ] || ! no_newer "$built_for" "$macos_floor"; then
      echo "release: $(basename "$binary") is built for macOS ${built_for:-unknown}, not $macos_floor" >&2
      exit 1
    fi
  done
fi
if [ "$native_archive" = 1 ]; then
  package "$native" "$dist/stage/prefix-native"
fi

if [ "$docker" = 1 ]; then
  say "Docker image"
  # The revision the native build embeds (cmake/BuildInfo.cmake): the image has no .git.
  revision="$(git rev-parse --short=12 HEAD)"
  git diff --quiet HEAD || revision="$revision-dirty"
  docker build --build-arg OPENPORT_BUILD_REVISION="$revision" -t "openport:$version" .
  name="openport-release-smoke-$$"
  docker run -d --rm --name "$name" -p 127.0.0.1::8080 "openport:$version" >/dev/null
  trap 'docker stop "$name" >/dev/null 2>&1 || true' EXIT
  port="$(docker port "$name" 8080/tcp | sed -n '1s/.*://p')"
  for _ in $(seq 1 60); do curl -fsS "http://127.0.0.1:$port/api/status" >/dev/null 2>&1 && break; sleep 1; done
  curl -fsS "http://127.0.0.1:$port/api/status" >/dev/null
  page="$(curl -fsS "http://127.0.0.1:$port/")"
  grep -q '<div id="root">' <<<"$page"
  python3 tools/smoke_trade.py "http://127.0.0.1:$port" "$(docker exec "$name" cat /var/lib/openport/write-token)"
  docker stop "$name" >/dev/null
  trap - EXIT
  echo "openport:$version answers /api/status, serves the terminal and fills an order"

  # For trying here only. The release workflow builds the Linux archives on each
  # architecture when the release is published, and attaching this one too would only
  # leave SHA256SUMS naming a file that one replaces.
  say "Linux build from the image"
  image_arch="$(docker image inspect --format '{{.Architecture}}' "openport:$version")"
  linux="openport-$version-linux-$image_arch"
  container="$(docker create "openport:$version")"
  mkdir -p "$dist/stage/prefix-linux/bin" "$dist/stage/prefix-linux/share/openport"
  docker cp "$container:/usr/local/bin/openportd" "$dist/stage/prefix-linux/bin/"
  docker cp "$container:/usr/local/bin/openport-probe" "$dist/stage/prefix-linux/bin/"
  docker cp "$container:/usr/share/openport/web" "$dist/stage/prefix-linux/share/openport/"
  docker rm "$container" >/dev/null
  package "$linux" "$dist/stage/prefix-linux" "$dist/linux"
fi

rm -rf "$dist/stage"
# What a draft gets: this machine's archive and its checksum. The release workflow
# builds the rest when the release is published and rewrites SHA256SUMS over them all.
assets=()
for archive in "$dist"/*.tar.gz; do
  [ -f "$archive" ] && assets+=("$archive")
done
if [ "${#assets[@]}" -gt 0 ]; then
  (cd "$dist" && sha *.tar.gz > SHA256SUMS)
  assets+=("$dist/SHA256SUMS")
else
  echo "release: this machine built no archive to attach, so --publish would create no draft" >&2
  [ "$publish" = 0 ] || exit 1
fi

# Release tags only: the Python client's python-v* tags share the history.
previous="$(git describe --tags --abbrev=0 --match 'v[0-9]*' 2>/dev/null || true)"
{
  echo "# openport $version"
  echo
  echo "Built from $commit."
  echo
  echo "## Install"
  echo
  # Publishing the release pushes the image (image.yml) and attaches both Linux archives (release-assets.yml).
  echo "- Docker (amd64 and arm64): \`docker run --rm -p 127.0.0.1:8080:8080 -v openport:/var/lib/openport ghcr.io/armanruzgar/openport:$version\`, then open the link it prints, which carries its write token; or \`docker build -t openport .\` from this tag."
  echo "- Linux archives (amd64 and arm64): built on Ubuntu 24.04, so they need glibc 2.39+ and libstdc++ 13+ (Ubuntu 24.04, Debian 13, Fedora 40, RHEL 10 or newer; on older systems use Docker), and OpenSSL 3, zlib and zstd (\`apt install libssl3t64 zlib1g libzstd1\` on Ubuntu 24.04). Unpack one and run \`bin/openportd\`."
  echo "- macOS archive (Apple silicon, macOS ${macos_floor%.0} or later): needs nothing installed. Unpack it with \`tar -xzf\` and run \`bin/openportd\`. Unpacked in Finder, macOS may refuse to run it as from an unidentified developer; \`xattr -dr com.apple.quarantine\` on the folder allows it."
  echo
  echo "Then open http://127.0.0.1:8080. \`openportd --help\` lists every option. \`SHA256SUMS\` covers every archive and package."
  echo
  if [ -n "$previous" ]; then
    echo "## Changes since $previous"
    echo
    git log --no-merges --format='- %s' "$previous..HEAD"
  else
    echo "## Changes"
    echo
    echo "The first release. See the README for what it does."
  fi
} > "$dist/RELEASE_NOTES.md"

say "Done"
ls -l "$dist"
if [ "$publish" = 1 ]; then
  head="$(git rev-parse HEAD)"
  if [ "$(gh release view "v$version" --json isDraft --jq .isDraft 2>/dev/null || true)" = true ]; then
    gh release upload "v$version" --clobber "${assets[@]}"
    gh release edit "v$version" --target "$head" --title "openport $version" --notes-file "$dist/RELEASE_NOTES.md"
  else
    gh release create "v$version" --draft --target "$head" --title "openport $version" --notes-file "$dist/RELEASE_NOTES.md" \
      "${assets[@]}"
  fi
  # Publishing is left to you, and only a draft that holds every file is ready for it.
  attached="$(gh release view "v$version" --json assets --jq '.assets[] | select(.state == "uploaded") | "\(.name) \(.size)"')"
  for asset in "${assets[@]}"; do
    if ! grep -qxF "${asset##*/} $(wc -c < "$asset" | tr -d ' ')" <<<"$attached"; then
      echo "release: the draft of v$version does not hold all of ${asset##*/}; run this again before publishing it" >&2
      exit 1
    fi
  done
  echo "The draft release for v$version at $commit holds ${assets[*]##*/}."
  echo "Publish it on GitHub when it looks right, once the repository's Actions can run: they build"
  echo "the Linux archives, the packages and the image its notes name."
else
  echo "To publish: tools/release.sh --publish (creates or refreshes a draft GitHub release for v$version)."
fi
