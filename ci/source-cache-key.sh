#!/bin/sh
# Print a stable cache key derived from the pinned kernel tarball hashes in
# the verifiers.  A changed pin therefore invalidates the download cache,
# and no workflow file needs a second copy of the hashes.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
key=cproc-linux-src-v1

for script in verify-kernel.sh verify-kernel-7.4.sh; do
	path=$ROOT/tools/$script
	version=$(sed -n 's/^KVERSION=//p' "$path" | head -n 1)
	sha=$(sed -n 's/^EXPECTED_SHA256=//p' "$path" | head -n 1)
	if [ -z "$version" ] || [ -z "$sha" ]; then
		echo "source-cache-key: cannot read pins from $path" >&2
		exit 1
	fi
	key="$key-$version-$(printf '%s' "$sha" | cut -c1-16)"
done

printf '%s\n' "$key"
