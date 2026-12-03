# R-10.20.21 (RTM Pipeline_05; development/PIPELINE.md, rule 18): install the specification
# document's toolchain, pinned with every package's checksum in spec/document_tools
# (Gemfile.lock, package-lock.json), into a folder of the repository, so nothing lands in a
# system or home location and an unchanged lockfile reuses the install. cmake/build_document.cmake
# runs it before it renders; cmake/tests/document_toolchain_test.cmake checks its refusals.
#
#   cmake -DSOURCE=<spec/document_tools> -DTOOLS=<.deps/document> [-DBUNDLE=<bundle>] [-DNPM=<npm>]
#         -P cmake/document_toolchain.cmake
#
# Needs Ruby 3.2 or later with its Bundler, and Node.js 20 or later with npm. The gems go to
# <TOOLS>/gems, MathJax and its packages to <TOOLS>/node; <TOOLS>/node/installed.json records the
# package-lock.json they were installed from.
cmake_minimum_required(VERSION 3.21)

if(NOT SOURCE)
    message(FATAL_ERROR "document toolchain: name the document tools folder, -DSOURCE=<dir>")
endif()
if(NOT TOOLS)
    message(FATAL_ERROR "document toolchain: name the install folder, -DTOOLS=<dir>")
endif()
foreach(name IN ITEMS Gemfile Gemfile.lock package.json package-lock.json)
    if(NOT EXISTS "${SOURCE}/${name}")
        message(FATAL_ERROR "document toolchain: ${SOURCE} holds no ${name}, which pins the toolchain")
    endif()
endforeach()

# Both tools are found before either installs, so a missing one is named before any download.
find_program(BUNDLE bundle)
if(NOT BUNDLE OR NOT EXISTS "${BUNDLE}")
    message(FATAL_ERROR "document toolchain: bundle not found (${BUNDLE}): the document needs Ruby 3.2 or "
                        "later, whose Bundler installs its gems; macOS: brew install ruby; other: "
                        "https://www.ruby-lang.org/en/documentation/installation/")
endif()
find_program(NPM npm)
if(NOT NPM OR NOT EXISTS "${NPM}")
    message(FATAL_ERROR "document toolchain: npm not found (${NPM}): the PDF's equations need Node.js 20 or "
                        "later; macOS: brew install node; other: https://nodejs.org/en/download")
endif()

# The gems: `bundle check` passes when every locked gem is installed at its version, so an
# unchanged Gemfile.lock installs nothing. BUNDLE_FROZEN refuses a lockfile the Gemfile disagrees
# with, instead of rewriting it.
set(ENV{BUNDLE_GEMFILE} "${SOURCE}/Gemfile")
set(ENV{BUNDLE_PATH} "${TOOLS}/gems")
set(ENV{BUNDLE_FROZEN} "true")
execute_process(COMMAND "${BUNDLE}" check RESULT_VARIABLE checked OUTPUT_QUIET ERROR_QUIET)
if(NOT checked EQUAL 0)
    execute_process(COMMAND "${BUNDLE}" install --quiet RESULT_VARIABLE installed)
    if(NOT installed EQUAL 0)
        message(FATAL_ERROR "document toolchain: bundle install from ${SOURCE}/Gemfile.lock exited ${installed}")
    endif()
endif()

# MathJax: reinstalled when package-lock.json differs from the one the install recorded.
set(node "${TOOLS}/node")
file(SHA256 "${SOURCE}/package-lock.json" wanted)
set(recorded "")
if(EXISTS "${node}/installed.json")
    file(SHA256 "${node}/installed.json" recorded)
endif()
if(NOT recorded STREQUAL wanted)
    file(MAKE_DIRECTORY "${node}")
    file(COPY "${SOURCE}/package.json" "${SOURCE}/package-lock.json" DESTINATION "${node}")
    execute_process(COMMAND "${NPM}" ci --prefix "${node}" --ignore-scripts --no-audit --no-fund --silent
                    RESULT_VARIABLE installed)
    if(NOT installed EQUAL 0)
        message(FATAL_ERROR "document toolchain: npm ci from ${SOURCE}/package-lock.json exited ${installed}")
    endif()
    file(COPY_FILE "${SOURCE}/package-lock.json" "${node}/installed.json")
endif()
