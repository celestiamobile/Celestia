#ifdef MESH_SCATTERING
        // Mesh shadow transforms use model units rather than atmosphere radii.
        atmSamplePointSun = (inverse(atmosphereScale) * (atmSamplePointSun - atmosphereOrigin)) * modelUnitsPerRadius;
#endif
#if NUM_ECLIPSES > 0
        applyEclipses(LIGHT, atmSamplePointSun, sunVisibility, true);
#endif
#if LIGHT == 0 && (RING_MASK & 1)
        vec3 ringPosition = atmSamplePointSun * ringScale;
        float planeDistance = -(dot(ringPosition, ringPlane.xyz) + ringPlane.w);
        float distanceToRing = planeDistance / dot(light_direction[0], ringPlane.xyz);
        if (distanceToRing >= 0.0)
        {
            vec3 projected = ringPosition + light_direction[0] * distanceToRing;
            float coord = (length(projected - ringCenter) - ringRadius) * ringWidth;
            if (coord >= 0.0 && coord <= 1.0)
                sunVisibility *= 1.0 - textureLod(ringTex, vec2(coord, 0.0), ringShadowLOD[0]).a;
        }
#endif
