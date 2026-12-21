#!/bin/sh
# Fetch mainline Linux at the base commit of the patches and apply them.
set -e
cd "$(dirname "$0")/.."
BASE=$(cat patches/BASE)
git init -q linux
git -C linux fetch --depth 1 https://github.com/torvalds/linux.git "$BASE"
git -C linux checkout -q -b exynos8895 FETCH_HEAD
# git am needs a committer; the patches keep their own authors
if [ -z "$(git -C linux config user.email)" ]; then
	export GIT_COMMITTER_NAME=${GIT_COMMITTER_NAME:-get-linux}
	export GIT_COMMITTER_EMAIL=${GIT_COMMITTER_EMAIL:-get-linux@localhost}
fi
# the glob is expanded here, in the repository root, not in linux/
git -C linux am -q "$PWD"/patches/*.patch
git -C linux log --oneline | head -n 20
