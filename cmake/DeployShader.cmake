get_filename_component(directory "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${directory}")
file(COPY_FILE "${INPUT}" "${OUTPUT}.tmp")
# Publish the completed copy in one rename so readers cannot observe a partial container.
file(RENAME "${OUTPUT}.tmp" "${OUTPUT}")
