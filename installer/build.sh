#!/bin/bash
# build.sh - the installer, self-contained, one file per system, in installer/bin:
#   SM3DL-nx-Installer-win-x64.zip, -osx-arm64.tar.gz, -osx-x64.tar.gz, -linux-x64.tar.gz, -linux-arm64.tar.gz
#   installer/build.sh [rid ...]    (needs the .NET 8 SDK, or Docker: then the mcr.microsoft.com/dotnet/sdk:8.0 image)
# A tar keeps the program executable. The macOS builds are plain programs, not signed .app bundles: macOS asks once
# (right-click, Open). Releases are built by .github/workflows/installer.yml.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
rids=("$@"); [ ${#rids[@]} -gt 0 ] || rids=(win-x64 osx-arm64 osx-x64 linux-x64 linux-arm64)
version=$(sed -n 's/^#define MSR_VERSION "\(.*\)"$/\1/p' "$here/../runtime/switch/main_nx.c")
if command -v dotnet >/dev/null; then
    dotnet=(dotnet); src=$here
else
    mkdir -p "$here/obj/nuget"   # the packages, kept between builds
    dotnet=(docker run --rm -v "$here":/src -v "$here/obj/nuget":/root/.nuget -w /src
            -e DOTNET_CLI_TELEMETRY_OPTOUT=1 -e DOTNET_NOLOGO=1 mcr.microsoft.com/dotnet/sdk:8.0 dotnet); src=/src
fi
mkdir -p "$here/bin"
for rid in "${rids[@]}"; do
    echo "== $rid"
    "${dotnet[@]}" publish "$src/SM3DL-nx-Installer.csproj" -c Release -r "$rid" --self-contained -p:Version="$version" \
        -p:Sm3dlRelease="${SM3DL_RELEASE:-}" -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
        -p:EnableCompressionInSingleFile=true -p:InvariantGlobalization=true -o "$src/obj/out/$rid/SM3DL-nx-Installer" --nologo -v q
    [ "${dotnet[0]}" = docker ] && docker run --rm -v "$here":/src mcr.microsoft.com/dotnet/sdk:8.0 chown -R "$(id -u):$(id -g)" /src/obj /src/bin
    d=$here/obj/out/$rid
    if [[ $rid == win-* ]]; then
        (cd "$d/SM3DL-nx-Installer" && rm -f "$here/bin/SM3DL-nx-Installer-$rid.zip" && zip -q -j "$here/bin/SM3DL-nx-Installer-$rid.zip" SM3DL-nx-Installer.exe)
        out=$here/bin/SM3DL-nx-Installer-$rid.zip
    else
        chmod +x "$d/SM3DL-nx-Installer/SM3DL-nx-Installer"
        # Apple Silicon runs only signed programs: an ad hoc signature (on a Mac; the workflow builds them on one)
        if [[ $rid == osx-* ]]; then
            if command -v codesign >/dev/null; then codesign --force -s - "$d/SM3DL-nx-Installer/SM3DL-nx-Installer"
            else echo "   (not signed: build the macOS installers on a Mac)"; fi
        fi
        out=$here/bin/SM3DL-nx-Installer-$rid.tar.gz
        COPYFILE_DISABLE=1 tar -C "$d" -czf "$out" SM3DL-nx-Installer/SM3DL-nx-Installer
    fi
    (cd "$here/bin" && shasum -a 256 "$(basename "$out")" > "$(basename "$out").sha256")
    echo "   $(du -h "$out" | cut -f1)  $out"
done
