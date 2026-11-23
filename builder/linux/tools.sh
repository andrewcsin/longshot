# The Linux builder's build tools: tools.lock's linux-x64 lines (the compiler, the sysroot, FFmpeg, SDL2, the Vulkan
# headers), which are not in the AppImage (docs/dev/reference/releases.md, "tools.lock"). POSIX sh, sourced by AppRun: no
# Python. build_tools finds each tool, downloads what is missing, and exports the variables longshot-build reads (EMSDK,
# LONGSHOT_SYSROOT, LONGSHOT_FFMPEG, LONGSHOT_SDL2, RX_CPM: build-compile's options.rs).
#
# Each tool is looked for, in order:
#   1. in the builder itself, at its tools.lock dest (<AppDir>/usr/lib/longshot/emsdk, ...): the Longshot Launcher unpacks
#      the AppImage into <launcher home>/toolchains/<version>/ and each tool beside it there, as it does on Windows; a
#      developer's AppDir too;
#   2. in the launcher's own copy of this version (<launcher home>/toolchains/<version>/, its toolchain.json naming the
#      tool's SHA-256), when the AppImage is started by itself on a PC where the launcher installed the same version;
#   3. in the builder's toolchains ($LONGSHOT_BUILDER_HOME, else $XDG_DATA_HOME, else ~/.local/share, then
#      longshot/builder/toolchains/<version>/, the same layout), where what is missing is put: each archive downloaded from
#      tools.lock's URLs (curl or wget), checked by its size and SHA-256, unpacked at its dest (unzip or bsdtar: its files'
#      modes and relative links kept), its stamp in .tools/<name> (scripts/tools.py's format). A tool another version there
#      already has (the same SHA-256) is linked from it, not downloaded again.
# Progress goes to stderr. build_tools returns 1 with the reason in $tools_error.
#
# Needs: HERE (the AppDir) and LONGSHOT_TOOLS (its usr/share/longshot).

tools_say() { printf '%s\n' "$*" >&2; }

# The version's name (usr/share/longshot/VERSION), or dev
tools_tag() {
    t=
    [ -f "$LONGSHOT_TOOLS/VERSION" ] && IFS= read -r t < "$LONGSHOT_TOOLS/VERSION"
    case $t in
        ""|.|..|*[!0-9A-Za-z._+-]*|[!0-9A-Za-z]*) echo dev ;;
        *) printf '%s\n' "$t" ;;
    esac
}

tools_data() { printf '%s/longshot/builder\n' "${LONGSHOT_BUILDER_HOME:-${XDG_DATA_HOME:-$HOME/.local/share}}"; }

tools_launcher() {
    if [ -n "${LONGSHOT_LAUNCHER_HOME:-}" ]; then
        printf '%s/toolchains\n' "$LONGSHOT_LAUNCHER_HOME"
    else
        printf '%s/longshot/launcher/toolchains\n' "${XDG_DATA_HOME:-$HOME/.local/share}"
    fi
}

# The stamp's SHA-256 of tool $2 in folder $1, or nothing
tools_stamp() {
    s=
    [ -f "$1/.tools/$2" ] && read -r s _ < "$1/.tools/$2"
    printf '%s\n' "$s"
}

# The variable longshot-build reads for a tool, and the file in it when it is one
tools_var() {
    case $1 in
        emsdk) echo EMSDK ;;
        sysroot) echo LONGSHOT_SYSROOT ;;
        ffmpeg) echo LONGSHOT_FFMPEG ;;
        sdl2) echo "LONGSHOT_SDL2 libSDL2-2.0.so.0" ;;
        cpm) echo RX_CPM ;;
    esac
}

# Where tool (name sha dest) is: the folder its dest is under, or nothing
tools_find() {
    name=$1 sha=$2 dest=$3 tag=$4
    if [ -f "$HERE/AppRun" ] && [ -d "$HERE/$dest" ]; then
        printf '%s\n' "$HERE"
        return
    fi
    theirs=$(tools_launcher)/$tag
    if [ "$tag" != dev ] && [ -d "$theirs/$dest" ] && [ -f "$theirs/toolchain.json" ] &&
        grep -Eq "\"Sha\"[[:space:]]*:[[:space:]]*\"$sha\"" "$theirs/toolchain.json"; then
        printf '%s\n' "$theirs"
        return
    fi
    mine=$(tools_data)/toolchains/$tag
    if [ -d "$mine/$dest" ] && [ "$(tools_stamp "$mine" "$name")" = "$sha" ]; then
        printf '%s\n' "$mine"
    fi
}

# url out: one URL to a file, curl or wget
tools_get() {
    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 --retry-delay 5 --connect-timeout 30 -sS -o "$2" "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -q -O "$2" "$1"
    else
        tools_error="neither curl nor wget is installed"
        return 1
    fi
}

# archive prefix dest: the archive's files under prefix ("-": all) at dest, through dest.part
tools_unpack() {
    u_archive=$1 u_prefix=$2 u_dest=$3
    rm -rf "$u_dest.part" "$u_dest.x"
    mkdir -p "$u_dest.x"
    if command -v unzip >/dev/null 2>&1; then
        unzip -q "$u_archive" -d "$u_dest.x" || { rm -rf "$u_dest.x"; return 1; }
    elif command -v bsdtar >/dev/null 2>&1; then
        bsdtar -xf "$u_archive" -C "$u_dest.x" || { rm -rf "$u_dest.x"; return 1; }
    else
        tools_error="neither unzip nor bsdtar is installed"
        rm -rf "$u_dest.x"
        return 1
    fi
    if [ "$u_prefix" = - ]; then
        mv "$u_dest.x" "$u_dest.part"
    else
        [ -d "$u_dest.x/$u_prefix" ] || { rm -rf "$u_dest.x"; tools_error="$u_archive has nothing under $u_prefix"; return 1; }
        mv "$u_dest.x/$u_prefix" "$u_dest.part" && rm -rf "$u_dest.x"
    fi
    mkdir -p "$(dirname "$u_dest")" && mv "$u_dest.part" "$u_dest"
}

# A tool missing from the builder's toolchains folder ($mine), put there: linked from another version that has the
# same archive, else downloaded
tools_install() {
    name=$1 sha=$2 size=$3 dest=$4 prefix=$5 i=$6 n=$7
    shift 7
    home=$(dirname "$mine")
    [ -d "$mine/$dest" ] && [ "$(tools_stamp "$mine" "$name")" = "$sha" ] && return 0
    rm -rf "${mine:?}/$dest"
    for other in "$home"/*/; do
        other=${other%/}
        [ "$other" != "$mine" ] && [ -d "$other/$dest" ] && [ "$(tools_stamp "$other" "$name")" = "$sha" ] || continue
        mkdir -p "$(dirname "$mine/$dest")"
        rm -rf "$mine/$dest.part"
        { cp -al "$other/$dest" "$mine/$dest.part" 2>/dev/null || cp -a "$other/$dest" "$mine/$dest.part"; } &&
            mv "$mine/$dest.part" "$mine/$dest" || { tools_error="$name could not be copied from $other"; return 1; }
        mkdir -p "$mine/.tools" && printf '%s %s %s\n' "$sha" "$prefix" "$dest" > "$mine/.tools/$name"
        tools_say "$name: kept from $(basename "$other")"
        return 0
    done
    cache=$home/.downloads
    mkdir -p "$cache"
    archive=$cache/$sha.zip
    tools_say "Downloading the build tools ($i of $n, $name, $((size / 1048576)) MB)"
    got=
    for url in "$@"; do
        rm -f "$archive.part"
        tools_get "$url" "$archive.part" 2>/dev/null || continue
        [ "$(wc -c < "$archive.part" | tr -d ' ')" = "$size" ] || continue
        [ "$(sha256sum "$archive.part" | cut -d' ' -f1)" = "$sha" ] || continue
        mv "$archive.part" "$archive"
        got=1
        break
    done
    rm -f "$archive.part"
    [ -n "$got" ] || { tools_error="${tools_error:-$name: no link gave its archive with the right size and SHA-256}"; return 1; }
    tools_say "Unpacking $name"
    tools_unpack "$archive" "$prefix" "$mine/$dest" || { tools_error="${tools_error:-$name could not be unpacked}"; return 1; }
    mkdir -p "$mine/.tools" && printf '%s %s %s\n' "$sha" "$prefix" "$dest" > "$mine/.tools/$name"
    rm -f "$archive"   # (unpacked, it is what later versions link from)
}

# The tools found or installed, their variables exported; 1 with $tools_error when one cannot be had
build_tools() {
    tools_error=
    tag=$(tools_tag)
    lock=$LONGSHOT_TOOLS/tools.lock
    [ -f "$lock" ] || { tools_error="the builder has no tools.lock"; return 1; }
    missing=
    count=0
    while read -r word name _version system sha size dest prefix urls || [ -n "${word:-}" ]; do
        [ "$word" = tool ] && [ "$system" = linux-x64 ] || continue
        root=$(tools_find "$name" "$sha" "$dest" "$tag")
        if [ -z "$root" ]; then
            missing="$missing$name $sha $size $dest $prefix $urls
"
            count=$((count + 1))
            continue
        fi
        tools_export "$name" "$root/$dest"
    done < "$lock"
    [ "$count" = 0 ] && return 0
    mine=$(tools_data)/toolchains/$tag
    mkdir -p "$mine" || { tools_error="could not make $mine"; return 1; }
    # (two builders started at once: the second waits, then finds them there)
    if command -v flock >/dev/null 2>&1; then
        exec 9> "$(dirname "$mine")/.lock" && flock 9
    fi
    i=0
    status=0
    while read -r name sha size dest prefix urls; do
        [ -n "$name" ] || continue
        i=$((i + 1))
        # shellcheck disable=SC2086 # (the URLs, one word each)
        if tools_install "$name" "$sha" "$size" "$dest" "$prefix" "$i" "$count" $urls; then
            tools_export "$name" "$mine/$dest"
        else
            status=1
            break
        fi
    done <<EOF
$missing
EOF
    exec 9>&-
    if [ "$status" != 0 ]; then
        tools_error="The build tools could not be installed ($tools_error). Check the connection and start the builder again."
        return 1
    fi
    tools_say "The build tools are ready"
}

tools_export() {
    # shellcheck disable=SC2046 # (the variable, and its file when it is one: two words)
    set -- "$1" "$2" $(tools_var "$1")
    [ -n "${3:-}" ] || return 0
    if [ -n "${4:-}" ]; then
        export "$3=$2/$4"
    else
        export "$3=$2"
    fi
}
