get_filename_component(directory "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${directory}")
file(COPY_FILE "${INPUT}" "${OUTPUT}.tmp")
# Check the actual staged bytes against the producer record before publication.
# Legacy callers that copy an already deployed program have no generator record.
if(DEFINED DIGEST)
    file(READ "${DIGEST}" expected LIMIT 65)
    file(SHA256 "${OUTPUT}.tmp" actual)
    if(NOT actual STREQUAL expected)
        file(REMOVE "${OUTPUT}.tmp")
        message(FATAL_ERROR "Shader digest mismatch: ${INPUT} (expected ${expected}, got ${actual})")
    endif()
endif()
# Publish the completed copy in one rename so readers cannot observe a partial container.
file(RENAME "${OUTPUT}.tmp" "${OUTPUT}")
