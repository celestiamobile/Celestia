// Direct transmission and diffuse sky/ground illumination for the primary
// light and, where enabled, the reflected planetary light.
    float mu = dot(nposition, light_direction[i]);
#ifdef DISPLACED_ATMOSPHERE
    float solarRadius = length(atmospherePosition);
#else
    float solarRadius = 1.0;
#endif
#ifdef NEEDS_TRANSMISSION
    if (atmospheric)
    {
#if defined(CLOUD_LIGHTING) || defined(DISPLACED_ATMOSPHERE)
        // Preserve the solar ray's impact parameter above the shell.
        float projection = solarRadius * mu;
        float entrySq = projection * projection - (solarRadius * solarRadius - atmosphereRadius.y);
        if (solarRadius <= atmosphereRadius.x || (mu < 0.0 && entrySq > 0.0))
        {
            float entryRadius = min(solarRadius, atmosphereRadius.x);
            float entryMu = solarRadius <= atmosphereRadius.x ? mu : -sqrt(max(0.0, entrySq)) / atmosphereRadius.x;
            transmission = transmittanceToSun(entryRadius, entryMu);
        }
#else
        transmission = transmittanceToSun(solarRadius, mu);
#endif
    }
#endif
#ifdef INDIRECT_LIGHT
#ifdef MULTIPLE_SCATTERING
    sky = light_diffuse[i] * groundIrradiance(atmosphereUV(solarRadius, mu).x);
#endif
#ifdef GROUND_BOUNCE
    // Project sky and Lambertian ground onto the slope before local shadowing.
    vec3 groundLight = sky + max(mu, 0.0) * light_diffuse[i] * transmission;
#ifdef GROUND_ALBEDO_TEXTURE
    vec4 groundAlbedo = texture(groundAlbedoTex, groundTexCoord.xy) * groundTexCoord.z;
#else
    vec4 groundAlbedo = vec4(0.0);
#endif
#ifdef REGION_ALBEDO
    if (regionLoaded.z > 0.0 && regionLoaded.y == 0.0)
    {
        vec4 bounce = texture(regionTex2, regionUV2);
        groundAlbedo = bounce + (1.0 - bounce.a) * groundAlbedo;
    }
#endif
#ifdef REGION_NORMAL
    groundAlbedo *= slopeWeight;
    vec3 ground = slope;
#else
    vec3 ground = N;
#endif
    float groundView = 0.5 * (1.0 - clamp(dot(ground, nposition), -1.0, 1.0));
    sky += groundView * (groundLight * groundAlbedo.rgb - sky * groundAlbedo.a);
#endif
#endif
