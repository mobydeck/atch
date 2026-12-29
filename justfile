# Build the release tarballs, push the version tag and draft a GitHub release
[positional-arguments]
release version:
    #!/usr/bin/env bash
    set -euo pipefail
    version=$1
    die() { echo "release: $*" >&2; exit 1; }

    [[ $version =~ ^[0-9]+(\.[0-9]+)+[a-z]?$ ]] ||
        die "'$version' does not look like a version (expected e.g. 0.6 or 0.3a)"

    # The other binaries are built in containers, but there is none for macOS.
    [ "$(uname -s)" = Darwin ] || die "the macOS binary can only be built on macOS"

    # The tag has to point at published code that matches what we build.
    [ "$(git branch --show-current)" = main ] || die "not on the main branch"
    [ -z "$(git status --porcelain)" ] || die "there are uncommitted changes"
    git fetch --quiet origin main
    commit=$(git rev-parse HEAD)
    [ "$commit" = "$(git rev-parse FETCH_HEAD)" ] ||
        die "main differs from origin/main; push or pull first"

    # An existing tag is fine if it is on this commit (e.g. a retry).
    remote_tag=$(git ls-remote origin "refs/tags/$version" "refs/tags/$version^{}")
    [ -z "$remote_tag" ] || [[ $remote_tag == *"$commit"* ]] ||
        die "tag $version already exists on GitHub, on another commit"
    local_tag=$(git rev-parse --quiet --verify "refs/tags/$version^{commit}" || true)
    [ -z "$local_tag" ] || [ "$local_tag" = "$commit" ] ||
        die "tag $version already exists locally, on another commit"
    releases=$(gh release list --limit 1000 --json tagName --jq '.[].tagName')
    ! grep -qxF -- "$version" <<<"$releases" ||
        die "release $version already exists (to replace a draft, first run: gh release delete $version)"

    make release VERSION="$version"

    # Tag only once the build has succeeded.
    [ -n "$local_tag" ] || git tag "$version" "$commit"
    [ -n "$remote_tag" ] || git push origin "refs/tags/$version"

    gh release create "$version" --draft --title "$version" \
        --verify-tag --generate-notes \
        release/atch-linux-amd64.tgz release/atch-linux-arm64.tgz \
        release/atch-macos-universal.tgz \
        release/atch-freebsd-amd64.tgz release/atch-freebsd-arm64.tgz
