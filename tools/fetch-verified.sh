#!/bin/sh
# Download a release tarball into a fixed path and verify its SHA-256 before
# it is used.  The download goes to a mktemp file next to the destination so
# an interrupted transfer never leaves a truncated file under the final name.
#
#   tools/fetch-verified.sh <url> <sha256> <dest> [mirror-url ...]
#
# A cached <dest> is accepted only when it matches <sha256>; a mismatched
# cache is a hard error (remove the file and re-run).  Mirror URLs are tried
# in order only when the primary download or its hash check fails.  All
# mirrors for a given release must serve bytes with the same SHA-256.
set -eu

if [ "$#" -lt 3 ]; then
	echo "usage: fetch-verified.sh <url> <sha256> <dest> [mirror-url ...]" >&2
	exit 2
fi
url=$1
want=$2
dest=$3
shift 3

command -v sha256sum >/dev/null 2>&1 ||
	{ echo "fetch-verified: sha256sum not found" >&2; exit 2; }

verify() {
	got=$(sha256sum "$1" | awk '{print $1}')
	[ "$got" = "$want" ] || {
		echo "fetch-verified: sha256 mismatch for $1 (got $got, want $want)" >&2
		return 1
	}
}

if [ -f "$dest" ]; then
	if verify "$dest"; then
		echo "fetch-verified: using cached $dest (sha256 verified)"
		exit 0
	fi
	echo "fetch-verified: cached $dest does not match the pinned hash; remove it and retry" >&2
	exit 1
fi

destdir=$(dirname "$dest")
mkdir -p "$destdir"
part=$(mktemp "$destdir/.$(basename "$dest").XXXXXX")
trap 'rm -f "$part"' EXIT INT TERM

for u in "$url" "$@"; do
	echo "fetch-verified: downloading $u"
	rm -f "$part"
	if command -v curl >/dev/null 2>&1; then
		curl -fL --retry 3 --connect-timeout 30 -o "$part" "$u" || continue
	elif command -v wget >/dev/null 2>&1; then
		wget -O "$part" "$u" || continue
	else
		echo "fetch-verified: neither curl nor wget is available" >&2
		exit 2
	fi
	if verify "$part"; then
		mv "$part" "$dest"
		echo "fetch-verified: wrote $dest (sha256 verified)"
		exit 0
	fi
	echo "fetch-verified: rejected $u" >&2
done

echo "fetch-verified: could not obtain a verified copy of $dest" >&2
exit 1
