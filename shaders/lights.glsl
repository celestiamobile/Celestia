#if NUM_LIGHTS > 0
uniform vec3 light_direction[NUM_LIGHTS];
uniform vec3 light_diffuse[NUM_LIGHTS];
#ifdef SPECULAR
uniform vec3 light_specular[NUM_LIGHTS];
uniform vec3 light_halfVector[NUM_LIGHTS];
#endif
#if defined(ATMOSPHERE) || defined(SCATTERING)
uniform vec3 light_color[NUM_LIGHTS];
#endif
#ifdef NIGHT_TEXTURE
uniform float light_brightness[NUM_LIGHTS];
#endif
#endif
