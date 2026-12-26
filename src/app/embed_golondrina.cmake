# Only rerun when the pre-rendered artwork changes. The executable can be moved
# independently of the source tree, and the original figure volumes stay untouched.
# Keep individual literals below the MSVC limit and avoid millions of initializer tokens.
file(SIZE "${INPUT}" size)
math(EXPR last "${size} - 1")
file(WRITE "${OUTPUT}" "")
foreach(offset RANGE 0 ${last} 2048)
  file(READ "${INPUT}" hex HEX OFFSET ${offset} LIMIT 2048)
  string(REGEX REPLACE "(..)" "\\\\x\\1" bytes "${hex}")
  file(APPEND "${OUTPUT}" "\"${bytes}\",\n")
endforeach()
