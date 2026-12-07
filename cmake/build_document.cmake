# R-10.20.21 (D1; RTM Doc_01; development/PIPELINE.md, rule 18): build the IFE specification document,
# HTML and PDF, from one source.
#
#     spec/ife_spec.adoc          hand-written narrative and normative prose
#   + <DOCS>/**/*.adoc            every layout and value table, from spec/*.json
#   = <OUT>/ife_spec.{html,pdf}
#
# There is no preprocessor and no hand-written layout content: Asciidoctor resolves `include::`
# itself, which is why the source is AsciiDoc rather than Markdown with a bespoke anchor syntax.
# The same command builds it locally, in CI's `document` job and in the release, each a `run:`
# step of one `cmake -P` script (PIPELINE rule 18, R-10.20.21). Configure with
# -DBUILD_SPEC_DOCUMENTS=ON for a `spec_documents` target that runs this same script with the
# build tree's own OUT and DOCS; the target calls this file rather than repeating it.
#
#   cmake [-DOUT=<folder>] [-DDOCS=<folder>] -P cmake/build_document.cmake
#     OUT   the HTML and PDF        (default: build/doc)
#     DOCS  the generated tables    (default: build/generated_docs, as generate_IFE.py and
#                                    `cmake -B build` write them)
#
# Needs Python 3, Ruby 3.2 or later with its Bundler, and Node.js 20 or later with npm; the first
# run fetches the pinned gems and MathJax over the network (cmake/document_toolchain.cmake).
cmake_minimum_required(VERSION 3.21)

cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH root)
if(NOT OUT)
    set(OUT "${root}/build/doc")
endif()
if(NOT DOCS)
    set(DOCS "${root}/build/generated_docs")
endif()
cmake_path(ABSOLUTE_PATH OUT NORMALIZE)
cmake_path(ABSOLUTE_PATH DOCS NORMALIZE)
file(MAKE_DIRECTORY "${OUT}")
set(narrative "${root}/spec/ife_spec.adoc")
set(tools_src "${root}/spec/document_tools")
set(tools "${root}/.deps/document")

# Runs the command in ARGN from the repository root and stops, naming @p step, if it fails.
function(run step)
    execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${root}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "build document: ${step} exited ${result}")
    endif()
endfunction()

# The generated half must be current, or the document renders a stale layout: the same command CI
# runs, and generate_IFE.py finds the repository itself.
find_program(PYTHON NAMES python3 python REQUIRED)
run("generate_IFE.py" "${PYTHON}" "${root}/generate_IFE.py" --docs-dir "${DOCS}")

# The toolchain, pinned with every package's checksum in spec/document_tools, installed into
# .deps/document; it names a missing Ruby or Node before it installs anything.
run("the toolchain install" "${CMAKE_COMMAND}" "-DSOURCE=${tools_src}" "-DTOOLS=${tools}"
    -P "${CMAKE_CURRENT_LIST_DIR}/document_toolchain.cmake")
find_program(BUNDLE bundle REQUIRED)
set(ENV{BUNDLE_GEMFILE} "${tools_src}/Gemfile")
set(ENV{BUNDLE_PATH} "${tools}/gems")
set(ENV{BUNDLE_FROZEN} "true")
set(ENV{NODE_PATH} "${tools}/node/node_modules")

# Document status lives in the provenance table, from ife_header.json, instead of a banner the
# reader scrolls past on every build.
set(common -a "generated=${DOCS}" -r asciidoctor)

message(STATUS "build document: HTML")
run("asciidoctor" "${BUNDLE}" exec asciidoctor ${common} -o "${OUT}/ife_spec.html" "${narrative}")

# Asciidoctor exits 0 through a missing include, a printed one and a table nothing includes, so
# those three are checked here, locally as in CI.
run("the document gates" "${CMAKE_COMMAND}" "-DHTML=${OUT}/ife_spec.html" "-DDOCS=${DOCS}"
    "-DNARRATIVE=${narrative}" -P "${CMAKE_CURRENT_LIST_DIR}/document_gates.cmake")

# An equation MathJax cannot typeset is a warning, and the PDF would print its TeX source with exit
# 0, so a warning fails the PDF. Left-aligned body text: the default theme justifies, which spaces
# words badly around the long identifiers this document is made of. mathjax_fill_only.rb drops the
# stroke prawn-svg 0.34.2 draws as a hairline around every glyph.
message(STATUS "build document: PDF")
run("asciidoctor-pdf" "${BUNDLE}" exec asciidoctor-pdf ${common} -a "pdf-theme=${root}/spec/ife-pdf-theme.yml"
    -r asciidoctor-pdf-mathjax -r "${tools_src}/mathjax_fill_only.rb" --failure-level WARN
    -o "${OUT}/ife_spec.pdf" "${narrative}")

foreach(name IN ITEMS ife_spec.html ife_spec.pdf)
    file(SIZE "${OUT}/${name}" bytes)
    message(STATUS "build document: ${OUT}/${name}, ${bytes} bytes")
endforeach()
