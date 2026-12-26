/* Pictures over the whole target, drawn in one go where nothing lies between
 * them: 1 opaque grey ground, 2 light in colour, 4 grey grain over both. */
layout(constant_id = 6) const uint LAYERS = 0u;
layout(constant_id = 7) const uint GROUND = 0u;
layout(constant_id = 8) const uint LIGHT = 0u;
layout(constant_id = 9) const uint GRAIN = 0u;
/* The start of the groups: the first is the identity, the second is this. */
layout(std140, set = 0, binding = 6) uniform Stack { vec4 identity[3]; vec4 over; float light, grain, blue; };
