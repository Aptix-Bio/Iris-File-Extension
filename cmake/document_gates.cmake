# R-10.20.21 (RTM Doc_01; development/PIPELINE.md, rule 18): the three gates a rendered
# specification passes before it publishes. Asciidoctor exits 0 through each of these faults, so
# its exit code cannot be the gate. cmake/build_document.cmake runs this after the HTML renders;
# cmake/tests/document_gates_test.cmake checks each refusal.
#
#   cmake -DHTML=<ife_spec.html> -DDOCS=<generated docs folder> -DNARRATIVE=<spec/ife_spec.adoc>
#         -P cmake/document_gates.cmake
cmake_minimum_required(VERSION 3.21)

foreach(argument IN ITEMS HTML DOCS NARRATIVE)
    if(NOT ${argument})
        message(FATAL_ERROR "document gates: name the ${argument} to check, -D${argument}=<path>")
    endif()
endforeach()
if(NOT EXISTS "${HTML}")
    message(FATAL_ERROR "document gates: no rendered document at ${HTML}")
endif()
file(READ "${HTML}" html)
if(html STREQUAL "")
    message(FATAL_ERROR "document gates: no rendered document at ${HTML}: the file is empty")
endif()

# 1. A missing include. Asciidoctor reports it in the output, so a renamed block would otherwise
#    publish a document with a hole in it.
string(REGEX MATCHALL "Unresolved directive[^<]*" unresolved "${html}")
if(unresolved)
    list(REMOVE_DUPLICATES unresolved)
    list(JOIN unresolved "\n  " named)
    message(FATAL_ERROR "document gates: the document includes generated content that does not exist:\n  ${named}")
endif()

# 2. An include printed as text. `include::` is a directive only at the start of a line; anywhere
#    else Asciidoctor prints it, with no warning, and gate 1 stays silent since nothing was left
#    unresolved. Six value tables shipped this way before anyone noticed.
string(REGEX MATCHALL "include::[^<)]*" printed "${html}")
if(printed)
    list(REMOVE_DUPLICATES printed)
    list(JOIN printed "\n  " named)
    message(FATAL_ERROR "document gates: an include directive was printed instead of processed:\n  ${named}\n"
                        "include:: must begin at column 0. To attach a table to a list item, end the item, "
                        "put a '+' on its own line, then the directive on the line after it.")
endif()

# 3. A generated table nothing includes is a table no reader sees: how a new enumeration goes
#    missing while the generator writes it and --check passes.
file(READ "${NARRATIVE}" narrative)
file(GLOB_RECURSE tables RELATIVE "${DOCS}" "${DOCS}/constants/*.adoc" "${DOCS}/layout/*.adoc")
# A folder holding none, a wrong or relative -DDOCS among the causes, would let this gate pass on nothing.
if(NOT tables)
    message(FATAL_ERROR "document gates: no generated tables under ${DOCS}/constants or ${DOCS}/layout")
endif()
list(SORT tables)
set(missing "")
foreach(table IN LISTS tables)
    string(FIND "${narrative}" "${table}" at)
    if(at EQUAL -1)
        list(APPEND missing "${table}")
    endif()
endforeach()
if(missing)
    list(JOIN missing "\n  " named)
    message(FATAL_ERROR "document gates: generated tables that the narrative never includes:\n  ${named}")
endif()
