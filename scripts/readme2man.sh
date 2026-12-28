#!/usr/bin/env bash
# readme2man.sh - Convert README.md to pandoc man page markdown (atch.1.md)
#
# Usage: bash scripts/readme2man.sh [README.md] > atch.1.md
# Then:  pandoc --standalone -t man atch.1.md -o atch.1
#
# Badges and images (the <div> around the title) are dropped, GitHub alerts and
# <details> become plain paragraphs.
#
# Section mapping:
#   # atch                    -> NAME description + DESCRIPTION body
#   ## Features               -> DESCRIPTION subsection
#   ## Quick start            -> dropped
#   ## How it compares        -> dropped
#   ## Installation           -> dropped
#   ## Why C and ...          -> dropped
#   ## Usage                  -> SYNOPSIS
#   ## Commands               -> COMMANDS
#   ## Options                -> OPTIONS
#   ## Examples               -> EXAMPLES
#   ## Session storage        -> DESCRIPTION subsection
#   ## Session history        -> DESCRIPTION subsection
#   ## Backward compatibility -> COMPATIBILITY
#   ## License                -> dropped; SEE ALSO note added

set -euo pipefail

# Turn what only GitHub renders into plain Markdown.
README=$(mktemp)
trap 'rm -f "$README"' EXIT
sed -E -e 's/^> \[!([A-Z])([A-Z]+)\]$/> **\1\2:**/' \
	-e 's|^<summary>(.*)</summary>$|**\1**|' \
	-e '/^<\/?details>$/d' "${1:-README.md}" > "$README"
DATE=$(date +%Y-%m-%d)

# Print the body of a ## TITLE section (stops at the next # or ## heading).
h2() {
	awk -v title="$1" '
		/^```/ { fence = !fence }
		fence  { if (found) print; next }
		/^#{1,2}[[:space:]]/ {
			if (found) { exit }
			s = $0
			sub(/^#{1,2}[[:space:]]+/, "", s)
			if (tolower(s) == tolower(title)) { found=1; next }
		}
		found { print }
	' "$README"
}

# Print body of the top-level # atch section (stops at first ##).
intro() {
	awk '
		/^```/ { fence = !fence }
		fence  { if (found) print; next }
		/^<div/ { div=1 }
		/^<\/div>/ { div=0; next }
		/^#[[:space:]]/ { if (found) exit; found=1; next }
		div { next }
		/^##[[:space:]]/ { if (found) exit }
		found { print }
	' "$README"
}

# Print ## HEADING + body only if the section exists.
h2_section() {
	local title="$1" heading="${2:-$1}"
	local body
	body=$(h2 "$title")
	[ -n "$body" ] && printf '## %s\n\n%s\n\n' "$heading" "$body"
}

# ── header ────────────────────────────────────────────────────────────────────
echo "% atch(1) | General Commands Manual"
echo "%"
echo "% $DATE"
echo

# ── NAME ──────────────────────────────────────────────────────────────────────
echo "# NAME"
echo
echo "atch - attach and detach terminal sessions without terminal emulation"
echo

# ── SYNOPSIS ──────────────────────────────────────────────────────────────────
echo "# SYNOPSIS"
echo
h2 "Usage"
echo

# ── DESCRIPTION ───────────────────────────────────────────────────────────────
echo "# DESCRIPTION"
echo
intro
echo
h2_section "Features"
h2_section "Session history"
h2_section "Session storage"

# ── COMMANDS ──────────────────────────────────────────────────────────────────
echo "# COMMANDS"
echo
h2 "Commands"
echo

# ── OPTIONS ───────────────────────────────────────────────────────────────────
echo "# OPTIONS"
echo
h2 "Options"
echo

# ── EXAMPLES ──────────────────────────────────────────────────────────────────
echo "# EXAMPLES"
echo
h2 "Examples"
echo

# ── ENVIRONMENT ───────────────────────────────────────────────────────────────
cat <<'EOF'
# ENVIRONMENT

**ATCH_SESSION**
:   Set inside each session to a colon-separated chain of socket paths,
    outermost session first. Used by **atch current**, **atch clear** and
    **atch rename** to find the current session, and to prevent direct and indirect recursive attach
    (e.g. A → B → A).

**ATCH_SESSION_DIR**
:   Directory for session sockets and log files, instead of **~/.cache/atch**.
    Must be an absolute path without colons.

**SHELL**
:   Default command when none is given on the command line.
    If unset, the login shell is read from the password database (**getpwuid**(3));
    falls back to **/bin/sh**.

EOF

# ── FILES ─────────────────────────────────────────────────────────────────────
cat <<'EOF'
# FILES

**~/.cache/atch/**
:   Default directory for session sockets and log files. Created automatically.
    Must be owned by the user with mode 0700.

**/tmp/.atch-\<uid\>/**
:   Fallback directory when no usable home directory is found.

_SOCKET_**.log**
:   Persistent session output log written alongside each socket.
    Replayed when the session is opened again — whether it is still
    running, has exited, crashed, or the machine has been rebooted.

_SOCKET_**.ppid**
:   Process ID of the session's program and the path the session was started
    with, used to detect self-attach and to find renamed sessions. Removed when
    the session ends.

EOF

# ── COMPATIBILITY ─────────────────────────────────────────────────────────────
echo "# COMPATIBILITY"
echo
h2 "Backward compatibility"
echo

# ── SEE ALSO ──────────────────────────────────────────────────────────────────
cat <<'EOF'
# SEE ALSO

screen(1), tmux(1)

`atch` is based on dtach by Ned T. Crigler.
EOF
