#!/bin/sh
# Build a versioned Cproc-Linux source release.
#
#   tools/make-release.sh [--allow-dirty] [--out DIR] [--help]
#
# Produces:
#   DIST/cproc-linux-<VERSION>.tar.gz
#   DIST/cproc-linux-<VERSION>.tar.gz.sha256
#   DIST/cproc-linux-<VERSION>.RELEASE-MANIFEST.txt
#
# The archive is created from `git archive` on a clean tree.  With
# --allow-dirty the working tree (including untracked, non-ignored files) is
# packaged instead, which is useful for reviewing a release candidate before
# committing.  Generated `build/` and `dist/` trees are never included.
#
# Nothing is uploaded or published.  Inspect the manifest, verify the hash,
# and publish manually.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$ROOT/dist
ALLOW_DIRTY=0

usage() {
	cat >&2 <<EOF
usage: $0 [--allow-dirty] [--out DIR]

  --allow-dirty  package the current tree even if it has changes
  --out DIR      output directory (default: dist/)
EOF
	exit 2
}

while [ "$#" -gt 0 ]; do
	case $1 in
	--allow-dirty) ALLOW_DIRTY=1 ;;
	--out)
		[ "$#" -ge 2 ] || usage
		OUT=$2
		shift ;;
	-h|--help) usage ;;
	*) echo "make-release: unknown argument: $1" >&2; usage ;;
	esac
	shift
done

for tool in git tar gzip sha256sum awk sed; do
	command -v "$tool" >/dev/null 2>&1 ||
		{ echo "make-release: missing required tool: $tool" >&2; exit 2; }
done

VERSION=$(cat "$ROOT/VERSION" 2>/dev/null || true)
[ -n "$VERSION" ] || { echo "make-release: VERSION is empty or missing" >&2; exit 1; }
case $VERSION in
[0-9]*) ;;
*) echo "make-release: VERSION must start with a digit ($VERSION)" >&2; exit 1 ;;
esac
case $VERSION in
*[!0-9A-Za-z._-]*)
	echo "make-release: VERSION contains unsafe characters ($VERSION)" >&2
	exit 1 ;;
esac

case $OUT in
/*) ;;
*) OUT=$ROOT/$OUT ;;
esac
case $OUT in
"$ROOT"|"$ROOT"/build|"$ROOT"/build/*)
	echo "make-release: --out must not be the repository root or build/" >&2
	exit 2 ;;
esac

name=cproc-linux-$VERSION
archive=$OUT/$name.tar.gz
manifest=$OUT/$name.RELEASE-MANIFEST.txt
sha_file=$archive.sha256
stage=$OUT/$name

# Release-critical files must be present before we package anything.
for f in VERSION LICENSE THIRD_PARTY_NOTICES.md README.md CHANGELOG.md \
	docs/announcement.md docs/status.md docs/testing.md docs/building.md; do
	[ -f "$ROOT/$f" ] ||
		{ echo "make-release: required release file missing: $f" >&2; exit 1; }
done

mkdir -p "$OUT"
rm -rf "$stage" "$archive" "$sha_file" "$manifest"

dirty=$(git -C "$ROOT" status --porcelain --untracked-files=normal || true)
if [ -n "$dirty" ] && [ "$ALLOW_DIRTY" != 1 ]; then
	echo "make-release: working tree is dirty; commit/stash or pass --allow-dirty" >&2
	echo "$dirty" >&2
	exit 1
fi

epoch=${SOURCE_DATE_EPOCH:-}
if [ -z "$epoch" ]; then
	epoch=$(git -C "$ROOT" log -1 --format=%ct)
fi
commit=$(git -C "$ROOT" rev-parse HEAD)
describe=$(git -C "$ROOT" describe --always --dirty 2>/dev/null || echo "$commit")

if [ -n "$dirty" ]; then
	echo "make-release: packaging dirty tree with --allow-dirty ($describe)"
	mkdir -p "$stage"
	# Tracked plus untracked non-ignored files, without build/ or dist/.
	# Path names with embedded newlines are not supported; release trees
	# should not contain them.
	git -C "$ROOT" ls-files --cached --others --exclude-standard |
		while IFS= read -r f; do
			[ -n "$f" ] || continue
			case $f in
			build/*|dist/*) continue ;;
			esac
			[ -e "$ROOT/$f" ] || continue
			mkdir -p "$stage/$(dirname "$f")"
			cp -a "$ROOT/$f" "$stage/$f"
		done
else
	echo "make-release: packaging clean tree $describe"
	mkdir -p "$OUT"
	tmp_tar=$OUT/.release-$VERSION.tar
	git -C "$ROOT" archive --format=tar -o "$tmp_tar" \
		--prefix="$name/" HEAD
	tar -x -f "$tmp_tar" -C "$OUT"
	rm -f "$tmp_tar"
fi
[ -d "$stage" ] || { echo "make-release: staging tree was not created" >&2; exit 1; }

# Deterministic outer tar: sorted names, fixed ownership and mtime.
tar -C "$OUT" --sort=name --owner=0 --group=0 --numeric-owner \
	--mtime="@$epoch" -cf - "$name" | gzip -n -9 > "$archive"

# Guard the release contents.
listing=$OUT/$name.filelist
tar -tzf "$archive" > "$listing"
if grep -Eq "(^|/)$name/build/|(^|/)build/" "$listing"; then
	echo "make-release: archive unexpectedly contains build/" >&2
	rm -f "$listing"
	exit 1
fi
if grep -Eq "(^|/)$name/dist/" "$listing"; then
	echo "make-release: archive unexpectedly contains dist/" >&2
	rm -f "$listing"
	exit 1
fi
for f in VERSION LICENSE THIRD_PARTY_NOTICES.md README.md CHANGELOG.md \
	docs/announcement.md; do
	grep -qx "$name/$f" "$listing" ||
		{ echo "make-release: archive is missing $f" >&2; rm -f "$listing"; exit 1; }
done
files=$(grep -vc '/$' "$listing" || true)
bytes=$(wc -c < "$archive" | tr -d ' ')
sha=$(sha256sum "$archive" | awk '{print $1}')
printf '%s  %s\n' "$sha" "$(basename "$archive")" > "$sha_file"

{
	echo "Cproc-Linux $VERSION source release"
	echo "generated UTC: $(date -u +%FT%TZ)"
	echo "version: $VERSION"
	echo "git commit: $commit"
	echo "git describe: $describe"
	if [ -n "$dirty" ]; then
		echo "tree: dirty (packaged with --allow-dirty)"
	else
		echo "tree: clean"
	fi
	echo "source archive: $(basename "$archive")"
	echo "source archive bytes: $bytes"
	echo "source archive sha256: $sha"
	echo "regular files: $files"
	echo "includes: VERSION, README.md, CHANGELOG.md, docs/, LICENSE, THIRD_PARTY_NOTICES.md"
	echo "excludes: build/, dist/, generated binaries"
	echo "top level:"
	awk -F/ -v p="$name/" 'index($0,p)==1 && $2 != "" { print $2 }' "$listing" |
		sort -u | sed 's/^/  /'
	echo
	echo "Verification references: docs/status.md, docs/testing.md, docs/building.md."
	echo "This script does not publish anything; upload manually after review."
} > "$manifest"

rm -f "$listing"
rm -rf "$stage"

echo "archive:  $archive"
echo "sha256:   $sha_file"
echo "manifest: $manifest"
echo "files:    $files"
echo "sha256:   $sha"
