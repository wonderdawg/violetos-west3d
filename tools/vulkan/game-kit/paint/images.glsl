#extension GL_EXT_nonuniform_qualifier : require
/* First in the set: the A610 names the first 16 entries in the instruction itself. */
layout(set = 0, binding = 0) uniform sampler2D images[10]; /* VGP_IMAGES */
