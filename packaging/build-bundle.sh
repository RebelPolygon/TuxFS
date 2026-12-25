#!/bin/bash
# Builds the versions that bring everything along, an AppImage and a portable folder each, with
# GTK and with Qt. Usage: packaging/build-bundle.sh [OUTPUT-FOLDER [TRIPLET [SYSROOT]]]
#
# To be run on Ubuntu 24.04, as the libraries are taken from there. With --needs, it prints the
# packages that have to be installed. For another processor, give its triplet
# (aarch64-linux-gnu) and a folder with Ubuntu 24.04 for it. FRONTS="gtk" or "qt" builds only
# one of them.
set -e
needs=(build-essential nasm meson ninja-build curl patchelf squashfs-tools libssl-dev zlib1g-dev
    libgtk-4-dev librsvg2-common webp-pixbuf-loader dconf-gsettings-backend gsettings-desktop-schemas
    qt6-base-dev qt6-wayland libqt6svg6 qt6-image-formats-plugins
    libgstreamer-plugins-base1.0-dev gstreamer1.0-plugins-{base,good,bad,ugly} gstreamer1.0-{alsa,pulseaudio}
    libpoppler-glib-dev libheif1 libheif-plugin-{libde265,dav1d} libjxl0.7 shared-mime-info)
[ "$1" != --needs ] || { echo "${needs[@]}"; exit; }
top=$(cd "$(dirname "$0")/.." && pwd); cd "$top"
out=$(mkdir -p "${1:-dist}" && cd "${1:-dist}" && pwd)
native=$(gcc -dumpmachine) triplet=${2:-$native} sysroot=${3%/}
arch=${triplet%%-*} version=$(sed -n 's/^VERSION *:= *//p' Makefile)
work=$top/build-bundle stage=$work/stage-$triplet libs=$sysroot/usr/lib/$triplet

cross=() cc=gcc strip=strip
if [ "$triplet" != "$native" ]; then
    cc=$triplet-gcc strip=$triplet-strip
    export PKG_CONFIG_SYSROOT_DIR=$sysroot PKG_CONFIG_LIBDIR=$libs/pkgconfig:$sysroot/usr/share/pkgconfig
    cross=(CC="$cc --sysroot=$sysroot" CXX="$triplet-g++ --sysroot=$sysroot" RCC=/usr/lib/qt6/libexec/rcc
           LDFLAGS="-Wl,-rpath-link,$libs")
fi

[ -e "$stage/done" ] || packaging/portable/build-decoders.sh "$stage" "$triplet" "$sysroot"

# ---- which library comes from where ----

# Part of glibc, and only used together with its loader.
glibc="ld-linux-x86-64.so.2 ld-linux-aarch64.so.1 ld-linux-riscv64-lp64d.so.1 libc.so.6 libm.so.6 libmvec.so.1
       libdl.so.2 libpthread.so.0 librt.so.1 libresolv.so.2 libutil.so.1 libanl.so.1 libnss_dns.so.2 libnss_files.so.2"
# Graphics drivers use these as well. "=" goes with the ones before: they have to fit together.
shared="libstdc++.so.6 libgcc_s.so.1= libz.so.1 libzstd.so.1 libexpat.so.1 libffi.so.8 libX11.so.6 libX11-xcb.so.1=
        libxcb.so.1= libxcb-render.so.0= libxcb-shm.so.0= libXau.so.6= libXdmcp.so.6= libXext.so.6= libXfixes.so.3=
        libbsd.so.0 libmd.so.0= libwayland-client.so.0 libwayland-egl.so.1= libvulkan.so.1 libxml2.so.2 liblzma.so.5"
# These belong to the graphics drivers, so they always come from the computer.
never="libGL.so.1 libEGL.so.1 libGLX.so.0 libGLdispatch.so.0 libOpenGL.so.0 libgbm.so.1 libdrm.so.2"

find_lib() {        # NAME: first our own, smaller ones
    local d
    for d in "$stage/lib" "$libs" "$libs/pulseaudio"; do
        [ -e "$d/$1" ] && { readlink -f "$d/$1"; return; }
    done
    echo "library $1 not found" >&2; return 1
}
needed() { readelf -dW "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p'; }
has() { case " $(echo $2) " in *" $1 "*|*" $1= "*) return 0;; esac; return 1; }
put() {             # FILE TARGET: copies it, and all that it needs
    local file=$1 target=$2 lib path
    [ -e "$target" ] && return
    install -Dm755 "$file" "$target"
    origins+=("$file")
    if readelf -dW "$target" | grep -qE 'R(UN)?PATH'; then patchelf --remove-rpath "$target"; fi
    for lib in $(needed "$file"); do
        has "$lib" "$glibc" && continue
        if has "$lib" "$never"; then        # only Qt needs some; launcher.c knows when to use ours
            [ $front = qt ] || { echo "$file wants $lib" >&2; exit 1; }
            put "$(find_lib "$lib")" "$app/lib/gl/$lib"
            continue
        fi
        path=$(find_lib "$lib")
        if has "$lib" "$shared"; then put "$path" "$app/lib/shared/$lib"; else put "$path" "$app/lib/$lib"; fi
    done
}

# ---- what only one of the versions needs ----

put_gtk() {
    local p pixbuf=$libs/gdk-pixbuf-2.0/2.10.0
    mkdir -p "$app"/lib/{gdk-pixbuf,gio} "$app/share/glib-2.0/schemas"
    # Kinds of pictures, besides those that gdk-pixbuf has built in.
    for p in svg webp gif bmp ico tiff pnm tga icns; do
        put "$pixbuf/loaders/libpixbufloader-$p.so" "$app/lib/gdk-pixbuf/libpixbufloader-$p.so"
        # Only the name, no folder: the loader knows where to look.
        awk -v so="libpixbufloader-$p.so" 'BEGIN { RS = ""; ORS = "\n\n" }
            index($0, "/" so "\"") { sub(/"[^"]*\/libpixbufloader/, "\"libpixbufloader"); print }' \
            "$pixbuf/loaders.cache" >> "$app/lib/gdk-pixbuf/loaders.cache"
    done
    if [ "$(grep -c '^"libpixbufloader' "$app/lib/gdk-pixbuf/loaders.cache")" != 9 ]; then
        echo "$pixbuf/loaders.cache is incomplete. Create it with gdk-pixbuf-query-loaders, with qemu if needed." >&2
        exit 1
    fi
    put "$libs/gio/modules/libdconfsettings.so" "$app/lib/gio/libdconfsettings.so"
    echo "libdconfsettings.so: gsettings-backend" > "$app/lib/gio/giomodule.cache"
    local schemas=$sysroot/usr/share/glib-2.0/schemas
    for p in "$schemas"/org.gtk.gtk4.Settings.*.xml \
             "$schemas"/org.gnome.desktop.{enums,interface.gschema,a11y.interface.gschema,privacy.gschema}.xml; do
        [ ! -e "$p" ] || cp "$p" "$app/share/glib-2.0/schemas/"
    done
    glib-compile-schemas "$app/share/glib-2.0/schemas"
    rm "$app"/share/glib-2.0/schemas/*.xml
}

put_qt() {
    local p
    for p in platforms/libq{xcb,wayland-generic} wayland-shell-integration/libxdg-shell \
             wayland-decoration-client/libbradient iconengines/libqsvgicon \
             platforminputcontexts/lib{compose,ibus}platforminputcontextplugin \
             imageformats/libq{gif,icns,ico,jpeg,svg,tga,tiff,webp}; do
        put "$libs/qt6/plugins/$p.so" "$app/lib/qt6/$p.so"
    done
}

# ---- putting it together ----

bundle() {
    local p f lib real name
    [ $front = gtk ] && program=tuxfs title=TuxFS id=org.tuxfs.TuxFS target=all data=install-data
    [ $front = qt ] && program=tuxfs-qt title=TuxFS-Qt id=org.tuxfs.TuxFS.Qt target=qt data=install-qt-data
    app=$work/$front-$arch origins=()
    rm -rf "$app"; mkdir -p "$app"/{bin,lib/{shared,glibc,gconv},share/doc}
    echo "== $title"
    make -s -j"$(nproc)" BUILD="$work/build-$arch" "${cross[@]}" $target
    "$strip" -o "$app/bin/$program" "$work/build-$arch/$program"

    echo "== libraries"
    for lib in $(needed "$app/bin/$program"); do
        has "$lib" "$glibc $shared $never" || put "$(find_lib "$lib")" "$app/lib/$lib"
        has "$lib" "$shared" && put "$(find_lib "$lib")" "$app/lib/shared/$lib"
    done
    put "$(find_lib libpoppler-glib.so.8)" "$app/lib/libpoppler-glib.so.8"
    put "$(find_lib libheif.so.1)" "$app/lib/libheif.so.1"
    # Under the name that is tried first, as the computer may have a newer one.
    put "$(find_lib libjxl.so.0.7)" "$app/lib/libjxl.so.1"
    for p in libde265 dav1d; do put "$libs/libheif/plugins/libheif-$p.so" "$app/lib/libheif/libheif-$p.so"; done

    # For playing: file formats, sound, and pictures through our own FFmpeg.
    for p in coreelements playback typefindfunctions app autodetect videoconvertscale videofilter deinterlace \
             audioconvert audioresample audiofx volume pulseaudio alsa isomp4 matroska avi flv asf realmedia mpegtsdemux \
             mpegpsdemux ogg wavparse subparse id3demux apetag icydemux audioparsers videoparsersbad opusparse \
             vorbis opus flac theora mpg123 wavpack speex aom; do
        put "$libs/gstreamer-1.0/libgst$p.so" "$app/lib/gstreamer-1.0/libgst$p.so"
    done
    put "$stage/lib/gstreamer-1.0/libgstlibav.so" "$app/lib/gstreamer-1.0/libgstlibav.so"
    put_$front

    # For systems without a desktop, see launcher.c.
    mkdir -p "$app/share/mime"; cp "$sysroot/usr/share/mime/mime.cache" "$app/share/mime/"
    cp packaging/portable/fonts.conf "$app/share/"

    for lib in $glibc; do
        if [ -e "$libs/$lib" ]; then install -m755 "$(readlink -f "$libs/$lib")" "$app/lib/glibc/$lib"; fi
    done
    strings "$app/lib/glibc/libc.so.6" | sed -n 's/^GNU C Library .* version \([0-9.]*[0-9]\).*/\1/p' > "$app/lib/glibc/version"
    [ -s "$app/lib/glibc/version" ]
    # Only for text files in old encodings.
    for p in ISO8859-1 ISO8859-15 CP1252 UTF-16 UTF-32; do install -m755 "$libs/gconv/$p.so" "$app/lib/gconv/"; done
    grep -E "ISO-?8859-?(1|15)(//|[[:space:]])|1252|UTF-?(16|32)|UCS-?[24]" "$libs/gconv/gconv-modules" "$libs"/gconv/gconv-modules.d/*.conf 2>/dev/null \
        | cut -d: -f2- | grep -E '^(alias|module)' > "$app/lib/gconv/gconv-modules"

    for lib in $shared; do
        name=${lib%=}
        [ -e "$app/lib/shared/$name" ] || continue
        if [ "$lib" != "$name" ]; then echo "$name ="; continue; fi
        real=$(basename "$(find_lib "$name")"); echo "$name ${real#*.so.}"
    done > "$app/lib/shared/versions"

    echo "== licences"
    # Which packages the files come from, and their terms. The sources are on archive.ubuntu.com.
    for f in "${origins[@]}" "$libs"/libc.so.6; do
        case $f in "$stage"/*) ;; *) echo "${f#"$sysroot"}";; esac
    done | sort -u | while read -r f; do
        dpkg ${sysroot:+--root="$sysroot"} -S "$f" 2>/dev/null || dpkg ${sysroot:+--root="$sysroot"} -S "${f#/usr}" 2>/dev/null || true
    done | cut -d: -f1 | sort -u | while read -r p; do
        [ -e "$sysroot/usr/share/doc/$p/copyright" ] && cp -L "$sysroot/usr/share/doc/$p/copyright" "$app/share/doc/$p.txt"
        dpkg-query ${sysroot:+--admindir="$sysroot/var/lib/dpkg"} -W -f '${Package} ${Version} (source: ${source:Package} ${source:Version})\n' "$p" 2>/dev/null | head -1
    done > "$app/share/doc/packages.list"
    { echo "Built from source by packaging/portable/build-decoders.sh:"; sed -n 's/^\(ffmpeg\|gst-libav\|libxml2\)-\([0-9.]*\) \(http[^ ]*\).*/\1 \2 \3/p' packaging/portable/build-decoders.sh; } >> "$app/share/doc/packages.list"
    cp COPYING "$app/share/doc/COPYING"

    echo "== launcher"
    install -m755 packaging/portable/launch-clean "$app/lib/launch-clean"
    $cc ${sysroot:+--sysroot="$sysroot"} -Os -Wall -Wextra -static -s -o "$app/$program" packaging/portable/launcher.c

    echo "== portable folder"
    name=$program-$version-$arch-portable
    rm -rf "${work:?}/$name"; cp -r "$app" "$work/$name"
    mkdir "$work/$name/settings"
    sed "s/@VERSION@/$version/g; s/@PROGRAM@/$program/g" packaging/portable/README.txt > "$work/$name/README.txt"
    tar -C "$work" --sort=name --owner=0 --group=0 --numeric-owner -cf - "$name" | xz -T2 -6 > "$out/$name.tar.xz" &
    local packing=$!

    echo "== AppImage"
    mv "$app/$program" "$app/AppRun"
    make -s BUILD="$work/build-$arch" DESTDIR="$app" PREFIX=/usr $data
    install -m644 "$app/usr/share/applications/$id.desktop" "$app/"
    install -m644 data/org.tuxfs.TuxFS.png "$app/$id.png"
    ln -s "$id.png" "$app/.DirIcon"
    sed -i "s/^Exec=.*%F/&\nX-AppImage-Version=$version/" "$app/$id.desktop"
    local runtime=$work/downloads/runtime-$arch
    [ -e "$runtime" ] || curl -fsSL -o "$runtime" "https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-$arch"
    rm -f "$work/app.squashfs"
    mksquashfs "$app" "$work/app.squashfs" -root-owned -noappend -comp zstd -Xcompression-level 17 -b 256K -quiet -no-progress
    cat "$runtime" "$work/app.squashfs" > "$out/$title-$version-$arch.AppImage"
    chmod +x "$out/$title-$version-$arch.AppImage"; rm "$work/app.squashfs"
    wait $packing; rm -rf "${work:?}/$name"
}

for front in ${FRONTS:-gtk qt}; do bundle; done
ls -la "$out"/*"$version-$arch"*
