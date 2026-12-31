# The website: the documentation and the man pages as HTML, and the proofs
# as a PDF, in <build>/site, which .github/workflows/site.yml publishes on
# GitHub Pages.
#
#   cmake --build build --target site      # then open build/site/index.html
#
# Every link in it is relative, so it is read offline as it is published.
# Only what changed is made again: a page of Markdown when it, the template
# or the filter changes; a build's man pages when the build's pages do;
# the proofs when Proofs.tex does.
#
#   index.html, README.html     README.md
#   <path>.html                 each ${site_docs}/**/*.md, at its own path
#   <path>                      every other file of ${site_docs} (the figures,
#                               docs/imgs/), as they are
#   man/<page>.html             every man page of every driver built
#                               (tools/site/man.sh), as
#                               man/diffmonger-zfs-snapshot.html
#   Proofs.pdf                  design/proofs/Proofs.tex, compiled by pdflatex
#                               (tools/site/pdf.sh)
#   site.css                    tools/site/site.css
#
# Markdown is written for github.com and converted by pandoc
# (tools/site/links.lua says what is converted). It links to another page
# by a relative link to its .md, and to a man page or to Proofs.pdf, which
# exist only in the site, by its published address under SITE_URL: the
# filter makes that relative, so a site built locally links to its own. A
# relative link to a file the site has not (a source file, a design
# document) becomes a link to it under REPOSITORY_URL. At every build,
# tools/site/prune.sh deletes the pages whose source is gone, and
# tools/site/check-links.sh fails on a link to a file the site has not.
#
# Needs pandoc, mandoc and pdflatex, with the packages Proofs.tex uses
# (.github/workflows/site.yml names Ubuntu's); without them diffmonger
# builds, and there is no target site. Two more targets, for writing, each
# running until interrupted (in two terminals):
#
#   cmake --build build --target site-serve   # http://localhost:${SITE_PORT}
#   cmake --build build --target site-watch   # rebuilds at every change
#
# site-serve builds the site and serves it with python3's http.server, on
# this machine only; site-watch needs entr (tools/site/watch.sh). Each is
# absent without its program.

set(SITE_URL "https://cdfh.github.io/diffmonger/" CACHE STRING
    "The address the website is published at, ending in /")
set(REPOSITORY_URL "https://github.com/cdfh/diffmonger/blob/main/" CACHE STRING
    "The address of the repository's files, ending in /")
set(SITE_PORT 8000 CACHE STRING "The port the target site-serve serves the website on")
set(site_docs "docs")

find_program(PANDOC pandoc)
find_program(MANDOC mandoc)
find_program(PDFLATEX pdflatex)
if(NOT PANDOC OR NOT MANDOC OR NOT PDFLATEX)
  message(STATUS "No target site (the website): it needs pandoc, mandoc and pdflatex")
  return()
endif()

set(site "${CMAKE_BINARY_DIR}/site")
set(site_tools "${CMAKE_SOURCE_DIR}/tools/site")
set(site_files "")

function(site_copy source destination)
  add_custom_command(
    OUTPUT "${site}/${destination}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_SOURCE_DIR}/${source}" "${site}/${destination}"
    DEPENDS "${CMAKE_SOURCE_DIR}/${source}"
    COMMENT "Site: ${destination}")
  set(site_files ${site_files} "${site}/${destination}" PARENT_SCOPE)
endfunction()

# One page of Markdown, at its own path; also at each further path given.
function(site_page source)
  string(REGEX REPLACE "\\.md$" ".html" page "${source}")
  get_filename_component(directory "${site}/${page}" DIRECTORY)
  file(RELATIVE_PATH root "${directory}" "${site}")
  string(REGEX REPLACE "/$" "" root "${root}")
  if(root STREQUAL "")
    set(root ".")
  endif()
  set(outputs "${site}/${page}")
  set(copies "")
  foreach(copy IN LISTS ARGN)
    list(APPEND outputs "${site}/${copy}")
    list(APPEND copies COMMAND "${CMAKE_COMMAND}" -E copy "${site}/${page}" "${site}/${copy}")
  endforeach()
  add_custom_command(
    OUTPUT ${outputs}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${directory}"
    COMMAND "${PANDOC}" --from=gfm --to=html5 --mathml --no-highlight
            --template=${site_tools}/template.html --lua-filter=${site_tools}/links.lua
            --metadata=site-url=${SITE_URL} --metadata=root=${root} --variable=root=${root}
            --metadata=source=${source} --metadata=site-docs=${site_docs}
            --metadata=repository-url=${REPOSITORY_URL}
            --output=${site}/${page} "${CMAKE_SOURCE_DIR}/${source}"
    ${copies}
    DEPENDS "${CMAKE_SOURCE_DIR}/${source}" "${site_tools}/template.html" "${site_tools}/links.lua"
    COMMENT "Site: ${page}"
    VERBATIM)
  set(site_files ${site_files} ${outputs} PARENT_SCOPE)
endfunction()

site_copy("tools/site/site.css" "site.css")
site_page("README.md" "index.html")

file(GLOB_RECURSE documents CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}"
     "${CMAKE_SOURCE_DIR}/${site_docs}/*")
foreach(document IN LISTS documents)
  if(document MATCHES "\\.md$")
    site_page("${document}")
  else()
    site_copy("${document}" "${document}")
  endif()
endforeach()

# Each build's man pages, made again when the build's pages are
# (pages.cpp is written with them).
foreach(driver IN LISTS BACKEND_DRIVERS)
  set(pages "${CMAKE_BINARY_DIR}/pages/${driver}")
  add_custom_command(
    OUTPUT "${site}/man/diffmonger-${driver}.html"
    COMMAND "${site_tools}/man.sh" "${pages}/man1" diffmonger-${driver} "${site}/man"
    DEPENDS "${pages}/pages.cpp" "${site_tools}/man.sh"
    COMMENT "Site: the man pages of diffmonger-${driver}"
    VERBATIM)
  list(APPEND site_files "${site}/man/diffmonger-${driver}.html")
endforeach()

add_custom_command(
  OUTPUT "${site}/Proofs.pdf"
  COMMAND "${site_tools}/pdf.sh" "${CMAKE_SOURCE_DIR}/design/proofs/Proofs.tex"
          "${CMAKE_BINARY_DIR}/proofs" "${site}/Proofs.pdf"
  DEPENDS "${CMAKE_SOURCE_DIR}/design/proofs/Proofs.tex" "${site_tools}/pdf.sh"
  COMMENT "Site: Proofs.pdf"
  VERBATIM)
list(APPEND site_files "${site}/Proofs.pdf")

# What the build makes outside man/, for prune.sh.
set(site_list "")
foreach(file IN LISTS site_files)
  file(RELATIVE_PATH file "${site}" "${file}")
  if(NOT file MATCHES "^man/")
    string(APPEND site_list "${file}\n")
  endif()
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/site-files" "${site_list}")

add_custom_target(site
  COMMAND "${site_tools}/prune.sh" "${site}" "${CMAKE_BINARY_DIR}/site-files"
  COMMAND "${site_tools}/check-links.sh" "${site}"
  DEPENDS ${site_files}
  COMMENT "Site: checking the links"
  VERBATIM)

find_program(PYTHON3 python3)
if(PYTHON3)
  add_custom_target(site-serve
    COMMAND "${PYTHON3}" -m http.server --bind 127.0.0.1 --directory "${site}" ${SITE_PORT}
    DEPENDS site
    COMMENT "Site: serving at http://localhost:${SITE_PORT}"
    USES_TERMINAL VERBATIM)
endif()

find_program(ENTR entr)
if(ENTR)
  add_custom_target(site-watch
    COMMAND "${site_tools}/watch.sh" "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${site_docs}"
    COMMENT "Site: rebuilding at every change"
    USES_TERMINAL VERBATIM)
endif()
