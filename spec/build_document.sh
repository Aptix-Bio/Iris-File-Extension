#!/usr/bin/env bash
# Build the IFE specification document — HTML and PDF — from one source.
#
#     spec/ife_spec.adoc          hand-written narrative and normative prose
#   + <docs-dir>/**/*.adoc        every layout and value table, from spec/*.json
#   = build/doc/ife_spec.{html,pdf}
#
# There is no preprocessor here and no hand-written layout content: Asciidoctor
# resolves `include::` itself, which is why the source is AsciiDoc rather than
# Markdown with a bespoke anchor syntax.
#
# Needs Python 3, Ruby 3.2 or later with its Bundler, and Node.js 18 or later
# with npm; the first run fetches the pinned gems and MathJax over the network.
#
# Usage: spec/build_document.sh [output-dir] [docs-dir]
#   output-dir  the HTML and PDF           (default: build/doc)
#   docs-dir    the generated tables       (default: build/generated_docs, as
#               generate_IFE.py and `cmake -B build` write them)
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
out="${1:-$root/build/doc}"
docs="${2:-$root/build/generated_docs}"
mkdir -p "$out"

# The generated half must be current, or the document renders a stale layout.
# Cheap, deterministic, and the same command CI runs. generate_IFE.py finds
# the repository itself, so this works from any working directory.
python3 "$root/generate_IFE.py" --docs-dir "$docs" >/dev/null

# The toolchain is pinned with every package's checksum in spec/document_tools
# (Gemfile.lock, package-lock.json) and installed into .deps/document, which is
# gitignored, so nothing lands in a system or home location and an unchanged
# lockfile reuses the install. asciidoctor-pdf-mathjax typesets the PDF's
# latexmath blocks through MathJax under Node; the HTML loads MathJax itself.
tools_src="$root/spec/document_tools"
tools="$root/.deps/document"
command -v bundle >/dev/null || {
    echo "bundle not found: the document needs Ruby 3.2 or later, whose Bundler installs its gems." >&2
    echo "  macOS: brew install ruby     other: https://www.ruby-lang.org/en/documentation/installation/" >&2
    exit 1
}
command -v npm >/dev/null || {
    echo "npm not found: the PDF's equations need Node.js 18 or later." >&2
    echo "  macOS: brew install node     other: https://nodejs.org/en/download" >&2
    exit 1
}
export BUNDLE_GEMFILE="$tools_src/Gemfile" BUNDLE_PATH="$tools/gems" BUNDLE_FROZEN=true
bundle check >/dev/null 2>&1 || bundle install --quiet
if ! cmp -s "$tools_src/package-lock.json" "$tools/node/installed.json"; then
    mkdir -p "$tools/node"
    cp "$tools_src/package.json" "$tools_src/package-lock.json" "$tools/node/"
    npm ci --prefix "$tools/node" --ignore-scripts --no-audit --no-fund --silent
    cp "$tools_src/package-lock.json" "$tools/node/installed.json"
fi
export NODE_PATH="$tools/node/node_modules"

# Document status lives in the provenance table, from ife_header.json --
# not in a banner the reader has to scroll past on every build.
common=(-a "generated=$docs" -r asciidoctor)

# Left-aligned body text: the default theme justifies, which spaces words
# badly around the long identifiers this document is made of.
pdf_opts=(-a "pdf-theme=$root/spec/ife-pdf-theme.yml")

echo "==> HTML"
bundle exec asciidoctor "${common[@]}" -o "$out/ife_spec.html" "$root/spec/ife_spec.adoc"

# Asciidoctor reports a missing include *in the output* and still exits 0, so
# the exit code is not the gate -- a renamed block would otherwise publish a
# document with a hole in it. Checked here rather than only in CI so a local
# build fails the same way.
if grep -q 'Unresolved directive' "$out/ife_spec.html"; then
    grep -o 'Unresolved directive[^<]*' "$out/ife_spec.html" >&2
    echo "error: the document includes generated content that does not exist" >&2
    exit 1
fi

# The complementary failure, and the quieter one. `include::` is a directive
# only at the start of a line; anywhere else Asciidoctor treats it as ordinary
# text and prints it. There is no warning, the exit code is 0, and the check
# above stays silent because nothing was left unresolved -- it was never
# resolved at all. Six value tables shipped this way before anyone noticed.
if grep -q 'include::' "$out/ife_spec.html"; then
    grep -o 'include::[^<)]*' "$out/ife_spec.html" | sort -u >&2
    echo "error: an include directive was printed instead of processed." >&2
    echo "       include:: must begin at column 0. To attach a table to a list" >&2
    echo "       item, end the item, put a '+' on its own line, then the" >&2
    echo "       directive on the line after it." >&2
    exit 1
fi

# And the third: a table that is generated but that nothing includes is a table
# no reader ever sees. Cheap to check, and it is how a new enumeration goes
# missing -- the generator writes it, --check is happy, and the document simply
# does not mention it.
missing=""
for table in "$docs"/constants/*.adoc "$docs"/layout/*.adoc; do
    [ -e "$table" ] || continue
    name="${table#"$docs"/}"
    grep -qF "$name" "$root/spec/ife_spec.adoc" || missing="$missing $name"
done
if [ -n "$missing" ]; then
    echo "error: generated tables that the narrative never includes:" >&2
    for m in $missing; do echo "         $m" >&2; done
    exit 1
fi

# An equation MathJax cannot typeset is a warning, and the PDF would print its
# TeX source with exit 0, so a warning fails the PDF.
echo "==> PDF"
bundle exec asciidoctor-pdf "${common[@]}" "${pdf_opts[@]}" -r asciidoctor-pdf-mathjax \
    -r "$tools_src/mathjax_fill_only.rb" --failure-level WARN \
    -o "$out/ife_spec.pdf" "$root/spec/ife_spec.adoc"

echo "==> $out"
ls -la "$out"
