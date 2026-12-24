#!/bin/bash
set -e

usage() {
	echo "Usage: $0 [--jit] [--memory64] [--browser] [--opt LEVEL] [--qemu-src DIR] [--build-dir DIR]"
	echo "  --jit           translate guest code to WebAssembly (default: the TCI interpreter)"
	echo "  --memory64      address memory with 64 bits (default: 32 bits, faster)"
	echo "  --browser       build for a web page (in-memory files instead of the host file system)"
	echo "  --qemu-src DIR  QEMU source tree (default: qemu submodule)"
	echo "  --build-dir DIR build directory (default: build/qemu-wasm[-jit][-memory64][-browser])"
	echo "  --opt LEVEL     optimization level of QEMU: 3 (default), 2 or s"
	echo "The emcc in PATH is used; dependencies are built once per emcc version."
}

SRC=$(realpath $(dirname "$(realpath $0)")/..)
QEMU_SRC=$SRC/qemu
VARIANT=wasm
MEMORY64=
FS_LINK_ARGS=-sNODERAWFS=1
OPT=3
TCG_OPTIONS=(--enable-tcg-interpreter)

while [[ $# -gt 0 ]]; do
	case "$1" in
		--jit)
			VARIANT=$VARIANT-jit
			TCG_OPTIONS=()
			;;
		--browser)
			BROWSER=1
			FS_LINK_ARGS=
			;;
		--memory64)
			VARIANT=$VARIANT-memory64
			MEMORY64=1
			;;
		--qemu-src)
			QEMU_SRC=$(realpath "$2")
			shift
			;;
		--opt)
			OPT=$2
			shift
			;;
		--build-dir)
			BUILD_DIR=$(realpath -m "$2")
			shift
			;;
		-h|--help)
			usage
			exit 0
			;;
		*)
			usage
			exit 1
			;;
	esac
	shift
done

MEMORY_OPTIONS=()
if [[ -z "$MEMORY64" ]]; then
	if grep -q -- '--enable-wasm64-32bit-address-limit' "$QEMU_SRC/configure"; then
		MEMORY_OPTIONS=(--enable-wasm64-32bit-address-limit)
	else
		MEMORY_OPTIONS=(--wasm64-32bit-address-limit)
	fi
fi

ZLIB_VERSION=1.3.2
GLIB_MINOR_VERSION=2.84
GLIB_VERSION=$GLIB_MINOR_VERSION.0
PIXMAN_VERSION=0.44.2
FFI_VERSION=v3.5.2
SLIRP_VERSION=v4.9.7

EMCC_VERSION=$(emcc -dumpversion)
DEPS_DIR=$SRC/build/wasm-deps/$EMCC_VERSION
DEPS_SRC=$DEPS_DIR/src
TARGET=$DEPS_DIR/target
[[ -n "$BROWSER" ]] && VARIANT=$VARIANT-browser
BUILD_DIR=${BUILD_DIR:-$SRC/build/qemu-$VARIANT}
JOBS=$(nproc)

export EM_CACHE=$SRC/build/wasm-emcache/$EMCC_VERSION
export CPATH=$TARGET/include
export PKG_CONFIG_LIBDIR=$TARGET/lib/pkgconfig
export PKG_CONFIG_PATH=
export EM_PKG_CONFIG_PATH=$PKG_CONFIG_LIBDIR

DEPS_CFLAGS="-O3 -pthread -DWASM_BIGINT -sMEMORY64=1"
DEPS_LDFLAGS="-sWASM_BIGINT -sASYNCIFY=1 -sMEMORY64=1 -L$TARGET/lib"

meson_list() {
	printf "'%s', " $@ | sed 's/, $//'
}

write_cross_file() {
	local cflags="$1"

	cat > "$DEPS_DIR/cross.meson" <<-EOF
		[host_machine]
		system = 'emscripten'
		cpu_family = 'wasm64'
		cpu = 'wasm64'
		endian = 'little'

		[binaries]
		c = 'emcc'
		cpp = 'em++'
		ar = 'emar'
		ranlib = 'emranlib'
		pkgconfig = ['pkg-config', '--static']

		[built-in options]
		c_args = [$(meson_list $cflags)]
		cpp_args = [$(meson_list $cflags)]
		c_link_args = [$(meson_list $DEPS_LDFLAGS)]
		cpp_link_args = [$(meson_list $DEPS_LDFLAGS)]
	EOF
}

build_zlib() {
	rm -rf "$DEPS_SRC/zlib"
	mkdir -p "$DEPS_SRC/zlib"
	curl -Lfs "https://zlib.net/fossils/zlib-$ZLIB_VERSION.tar.gz" | tar xzC "$DEPS_SRC/zlib" --strip-components=1
	cd "$DEPS_SRC/zlib"
	CFLAGS="$DEPS_CFLAGS" LDFLAGS="$DEPS_LDFLAGS" emconfigure ./configure --prefix="$TARGET" --static
	emmake make install -j$JOBS
}

build_libffi() {
	rm -rf "$DEPS_SRC/libffi"
	git clone --depth 1 --branch "$FFI_VERSION" https://github.com/libffi/libffi "$DEPS_SRC/libffi"
	cd "$DEPS_SRC/libffi"
	autoreconf -fiv
	CFLAGS="$DEPS_CFLAGS" LDFLAGS="$DEPS_LDFLAGS" emconfigure ./configure --host=wasm64-unknown-linux \
		--prefix="$TARGET" --enable-static --disable-shared --disable-dependency-tracking \
		--disable-builddir --disable-multi-os-directory --disable-raw-api --disable-docs
	emmake make install SUBDIRS='include' -j$JOBS
}

build_pixman() {
	rm -rf "$DEPS_SRC/pixman"
	git clone --depth 1 --branch "pixman-$PIXMAN_VERSION" https://gitlab.freedesktop.org/pixman/pixman "$DEPS_SRC/pixman"
	cd "$DEPS_SRC/pixman"
	write_cross_file "$DEPS_CFLAGS"
	meson setup _build --prefix="$TARGET" --cross-file="$DEPS_DIR/cross.meson" --default-library=static \
		--buildtype=release -Dtests=disabled -Ddemos=disabled
	meson install -C _build
}

build_glib() {
	mkdir -p "$TARGET/lib"
	cat > "$DEPS_DIR/res_query.c" <<-'EOF'
		#include <netdb.h>
		int res_query(const char *name, int class, int type, unsigned char *dest, int len)
		{
		    h_errno = HOST_NOT_FOUND;
		    return -1;
		}
	EOF
	emcc $DEPS_CFLAGS -c "$DEPS_DIR/res_query.c" -fPIC -o "$DEPS_DIR/libresolv.o"
	emar rcs "$TARGET/lib/libresolv.a" "$DEPS_DIR/libresolv.o"

	rm -rf "$DEPS_SRC/glib"
	mkdir -p "$DEPS_SRC/glib"
	curl -Ls "https://download.gnome.org/sources/glib/$GLIB_MINOR_VERSION/glib-$GLIB_VERSION.tar.xz" |
		tar xJC "$DEPS_SRC/glib" --strip-components=1
	cd "$DEPS_SRC/glib"
	write_cross_file "$DEPS_CFLAGS -Wno-incompatible-function-pointer-types"
	meson setup _build --prefix="$TARGET" --cross-file="$DEPS_DIR/cross.meson" --default-library=static \
		--buildtype=release --force-fallback-for=pcre2 -Dselinux=disabled -Dxattr=false -Dlibmount=disabled \
		-Dnls=disabled -Dlibelf=disabled -Dtests=false -Dglib_debug=disabled -Dglib_assert=false -Dglib_checks=false
	sed -i -E '/#define HAVE_POSIX_SPAWN 1/d; /#define HAVE_PTHREAD_GETNAME_NP 1/d' _build/config.h
	meson install -C _build
}

build_slirp() {
	rm -rf "$DEPS_SRC/slirp"
	git clone --depth 1 --branch "$SLIRP_VERSION" https://gitlab.freedesktop.org/slirp/libslirp "$DEPS_SRC/slirp"
	cd "$DEPS_SRC/slirp"
	write_cross_file "$DEPS_CFLAGS"
	meson setup _build --prefix="$TARGET" --cross-file="$DEPS_DIR/cross.meson" --default-library=static \
		--buildtype=release
	meson install -C _build
}

build_dependency() {
	local name=$1

	[[ -f "$DEPS_DIR/$name.done" ]] && return
	echo "Building $name"
	(build_$name)
	touch "$DEPS_DIR/$name.done"
}

mkdir -p "$DEPS_SRC" "$TARGET" "$EM_CACHE"
build_dependency zlib
build_dependency libffi
build_dependency pixman
build_dependency glib
build_dependency slirp

emscripten_args() {
	python3 - "$QEMU_SRC/configs/meson/emscripten.txt" "$@" <<-'EOF'
		import ast
		import sys

		path, name, *extra = sys.argv[1:]
		for line in open(path):
		    key, _, value = line.partition('=')
		    if key.strip() == name:
		        print(repr(ast.literal_eval(value.strip()) + extra))
		        break
	EOF
}

QEMU_C_ARGS=$(emscripten_args c_args -O$OPT -DWASM_BIGINT -DEMSCRIPTEN)
QEMU_LINK_ARGS=$(emscripten_args c_link_args -L$TARGET/lib $FS_LINK_ARGS \
	-sEXPORTED_RUNTIME_METHODS=addFunction,removeFunction,TTY,FS,ENV --profiling-funcs)

CONFIGURE_OPTIONS=(
	--static
	--cpu=wasm64
	--target-list=arm-softmmu
	--disable-tools
	--disable-docs
	--disable-install-blobs
	--disable-tests
	--without-default-features
	-Dbuildtype=release
	-Doptimization=$OPT
	--disable-qom-cast-debug
	--enable-trace-backends=nop
	--enable-hmp
	--enable-pixman
	--enable-slirp
	--enable-tcg
	"${TCG_OPTIONS[@]}"
	"${MEMORY_OPTIONS[@]}"
	"-Dc_args=$QEMU_C_ARGS"
	"-Dc_link_args=$QEMU_LINK_ARGS"
)

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"
if [[ -f build.ninja ]]; then
	CONFIGURED_SRC=$(sed -n "s|^exec '\(.*\)/configure'.*|\1|p" config.status)
	if [[ "$CONFIGURED_SRC" != "$QEMU_SRC" ]]; then
		echo "$BUILD_DIR is configured from $CONFIGURED_SRC, not $QEMU_SRC; use another --build-dir"
		exit 1
	fi
	pyvenv/bin/meson configure "-Dc_args=$QEMU_C_ARGS" "-Dc_link_args=$QEMU_LINK_ARGS"
else
	CFLAGS=-DEMSCRIPTEN emconfigure "$QEMU_SRC/configure" "${CONFIGURE_OPTIONS[@]}"
fi
emmake make -j$JOBS
