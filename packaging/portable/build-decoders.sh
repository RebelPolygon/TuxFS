#!/bin/bash
# Builds what the self-contained versions need in a smaller form than Ubuntu's:
#  - FFmpeg that can only decode, and only what is found in the wild. Ubuntu's comes
#    with 200 MB of encoders, speech synthesis and so on. Fewer decoders also means
#    less code that a prepared file could attack.
#  - GStreamer's plugin for it. (It cannot do AV1, there is a plugin of its own for that.)
#  - libxml2 (for SVG pictures) without 30 MB of character tables
# Usage: build-decoders.sh STAGE [TRIPLET [SYSROOT]]    Sources go to $DOWNLOADS.
set -e
stage=$(mkdir -p "$1" && cd "$1" && pwd) triplet=${2:-$(gcc -dumpmachine)} sysroot=${3%/}
top=$(cd "$(dirname "$0")/../.." && pwd) dl=${DOWNLOADS:-$top/build-bundle/downloads} jobs=$(nproc)
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
native=$(gcc -dumpmachine); arch=${triplet%%-*}
flags="-O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -ffile-prefix-map=$work=."
ldflags="-Wl,-z,relro,-z,now"

# name URL SHA256. FFmpeg's signature was checked with the key in Ubuntu's source package.
sources="
ffmpeg-6.1.7 https://ffmpeg.org/releases/ffmpeg-6.1.7.tar.xz bda602e66efa78163a8c6d3280b984f75e680d6fe4d521761fa8d72c816e2e08
gst-libav-1.24.2 https://gstreamer.freedesktop.org/src/gst-libav/gst-libav-1.24.2.tar.xz 962838648e14ce8a78322ab16f84c7d84d86a6d7bebb6574ac05dea84a7c7c9b
libxml2-2.13.9 https://download.gnome.org/sources/libxml2/2.13/libxml2-2.13.9.tar.xz a2c9ae7b770da34860050c309f903221c67830c86e4a7e760692b803df95143a"
mkdir -p "$dl"
while read -r name url sum; do
    [ -n "$name" ] || continue
    [ -e "$dl/$name.tar.xz" ] || { curl -fsSL -o "$dl/$name.part" "$url" && mv "$dl/$name.part" "$dl/$name.tar.xz"; }
    echo "$sum  $dl/$name.tar.xz" | sha256sum -c --quiet
    tar -C "$work" -xf "$dl/$name.tar.xz"
done <<< "$sources"

cross=() cc=gcc
if [ "$triplet" != "$native" ]; then
    cc=$triplet-gcc
    cross=(--enable-cross-compile "--cross-prefix=$triplet-" "--arch=$arch" --target-os=linux)
fi
export PKG_CONFIG_SYSROOT_DIR=$sysroot
export PKG_CONFIG_LIBDIR=$stage/lib/pkgconfig:$sysroot/usr/lib/$triplet/pkgconfig:$sysroot/usr/share/pkgconfig
[ -z "$sysroot" ] || { flags+=" --sysroot=$sysroot"; ldflags+=" --sysroot=$sysroot"; }

echo "== FFmpeg"
video=h264,hevc,vp8,vp9,mpeg1video,mpeg2video,mpeg4,msmpeg4v1,msmpeg4v2,msmpeg4v3,h263,h263p,h263i,flv,vc1,wmv1,wmv2,wmv3,theora,mjpeg,prores,dnxhd,vp6,vp6a,vp6f,rv10,rv20,rv30,rv40,svq1,svq3,cinepak,indeo3,indeo4,indeo5,dvvideo,huffyuv,ffvhuff,ffv1,qtrle,msvideo1,rawvideo,png,webp
audio=aac,aac_latm,mp1float,mp2float,mp3float,ac3,eac3,dca,truehd,mlp,opus,vorbis,flac,alac,wmav1,wmav2,wmapro,wmalossless,wmavoice,amrnb,amrwb,cook,ra_144,ra_288,sipr,atrac3,atrac3p,ape,tta,wavpack,gsm,gsm_ms,adpcm_ms,adpcm_ima_wav,adpcm_ima_qt,adpcm_swf,adpcm_g722,adpcm_g726,adpcm_yamaha,qdm2,mpc7,mpc8,nellymoser
( cd "$work/ffmpeg-6.1.7"
  ./configure --cc="$cc" "${cross[@]}" --prefix="$stage" --libdir="$stage/lib" --shlibdir="$stage/lib" \
      --enable-shared --disable-static --disable-programs --disable-doc --disable-debug --disable-network \
      --disable-autodetect --disable-avdevice --disable-swscale --disable-postproc --disable-everything \
      --enable-pthreads --enable-zlib --extra-cflags="$flags" --extra-ldflags="$ldflags" \
      --enable-decoder="$video,$audio" --enable-demuxer=ape,tta,mpc,mpc8,amr,aiff,caf,dv,wv \
      --enable-parser=aac,aac_latm,ac3,dca,flac,h263,h264,hevc,mjpeg,mlp,mpeg4video,mpegaudio,mpegvideo,opus,vc1,vorbis,vp8,vp9 \
      --enable-bsf=vp9_superframe_split,h264_mp4toannexb,hevc_mp4toannexb
  make -s -j"$jobs" install ) > "$stage/ffmpeg.log" 2>&1 || { tail -20 "$stage/ffmpeg.log"; exit 1; }

echo "== gst-libav"
( cd "$work/gst-libav-1.24.2"
  set -- --prefix="$stage" --libdir=lib --buildtype=release -Dtests=disabled -Ddoc=disabled
  if [ "$triplet" != "$native" ]; then
      cat > "$work/cross.ini" <<EOT
[binaries]
c = '$triplet-gcc'
strip = '$triplet-strip'
pkg-config = 'pkg-config'
[host_machine]
system = 'linux'
cpu_family = '$arch'
cpu = '$arch'
endian = 'little'
EOT
      set -- "$@" --cross-file="$work/cross.ini"
  fi
  CFLAGS="$flags" LDFLAGS="$ldflags" meson setup b "$@"
  ninja -C b install ) > "$stage/gst-libav.log" 2>&1 || { tail -20 "$stage/gst-libav.log"; exit 1; }

echo "== libxml2"
( cd "$work/libxml2-2.13.9"
  ./configure --host="$triplet" --prefix="$stage" --libdir="$stage/lib" --disable-static --without-python --without-icu \
      --without-lzma --without-zlib --without-http --without-ftp --without-catalog --without-debug --without-schematron \
      CC="$cc" CFLAGS="$flags" LDFLAGS="$ldflags"
  make -s -j"$jobs" && make -s install ) > "$stage/libxml2.log" 2>&1 || { tail -20 "$stage/libxml2.log"; exit 1; }
echo "$triplet" > "$stage/done"
