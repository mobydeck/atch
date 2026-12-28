# Build the release tarballs and upload them to a draft GitHub release
[positional-arguments]
release version:
    #!/usr/bin/env bash
    set -euo pipefail
    version=$1
    die() { echo "release: $*" >&2; exit 1; }

    [[ $version =~ ^[0-9]+(\.[0-9]+)+[a-z]?$ ]] ||
        die "'$version' does not look like a version (expected e.g. 0.6 or 0.3a)"

    # The tag is created on GitHub from this commit, so it has to be there
    # already and match what we build.
    [ "$(git branch --show-current)" = main ] || die "not on the main branch"
    [ -z "$(git status --porcelain)" ] || die "there are uncommitted changes"
    git fetch --quiet origin main
    commit=$(git rev-parse HEAD)
    [ "$commit" = "$(git rev-parse FETCH_HEAD)" ] ||
        die "main differs from origin/main; push or pull first"

    tag=$(git ls-remote origin "refs/tags/$version" "refs/tags/$version^{}")
    [ -z "$tag" ] || [[ $tag == *"$commit"* ]] ||
        die "tag $version already exists on another commit"
    releases=$(gh release list --limit 1000 --json tagName --jq '.[].tagName')
    ! grep -qxF -- "$version" <<<"$releases" ||
        die "release $version already exists (to replace a draft, first run: gh release delete $version)"

    make release VERSION="$version"

    gh release create "$version" --draft --title "$version" \
        --target "$commit" --generate-notes \
        release/atch-linux-amd64.tgz release/atch-linux-arm64.tgz
