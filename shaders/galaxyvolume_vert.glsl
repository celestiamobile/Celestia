#ifdef GL_ES
precision highp sampler2D;
precision highp sampler3D;
#endif

layout(location = 0) in vec2 in_Position;
layout(location = 1) in vec4 in_PointRect;
layout(location = 2) in vec2 in_PointCenter;
layout(location = 3) in vec3 in_PointFlux;
layout(location = 4) in vec4 in_ClusterPosRadius;
layout(location = 5) in vec4 in_ClusterFluxKind;

uniform vec4      screenRect;
uniform highp int renderMode;
uniform sampler2D galaxySurface;
uniform sampler3D dustNoise;
uniform float     patternPhase;
uniform vec3      diskScaleHeights;
uniform vec3      volumeBounds;
uniform mat3      galaxyToEye;
uniform mat3      eyeToGalaxy;
uniform vec3      eyeCenter;
uniform mat4      projectionMatrix;
uniform vec4      viewport;
uniform vec2      projectionScale;
uniform vec2      projectionOffset;
uniform bool      fisheye;
uniform bool      separableDisk;
uniform float     pixelAngle;
uniform float     logicalPixelArea;
uniform float     radianceScale;
uniform float     volumeWeight;
uniform float     clusterWeight;
uniform float     pointSigma;

flat out vec2  batchCenter;
flat out vec3  batchFlux;
flat out float batchSigma;

const vec3 extinctionColor = vec3(0.76, 1.0, 1.34);

float
diskVerticalVert(float y, float height)
{
    float u     = abs(y) / (2.0 * height);
    float e     = exp(-2.0 * u);
    float sech2 = 4.0 * e / ((1.0 + e) * (1.0 + e));
    float norm  = 4.0 * height * tanh(min(volumeBounds.y / (2.0 * height), 20.0));
    return sech2 / max(norm, 1.0e-6);
}

void
main(void)
{
    if (renderMode == 2)
    {
        vec3  p      = in_ClusterPosRadius.xyz;
        float radius = in_ClusterPosRadius.w;
        vec3  eyePos = eyeCenter + galaxyToEye * p;
        float distR  = length(eyePos);
        if (eyePos.z >= -1.0e-4 || distR <= 1.0e-5)
        {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            batchCenter = vec2(0.0);
            batchFlux   = vec3(0.0);
            batchSigma  = 1.0;
            return;
        }
        vec2 ndc;
        if (fisheye)
        {
            vec3  dir   = eyePos / distR;
            float rXY   = length(dir.xy);
            float theta = acos(clamp(-dir.z, -1.0, 1.0));
            vec2  plane = (rXY > 1.0e-6 ? dir.xy / rXY : vec2(0.0)) * (theta / 1.5707963267948966);
            ndc         = plane * projectionScale - projectionOffset;
        }
        else
        {
            vec4 clip = projectionMatrix * vec4(eyePos, 1.0);
            if (clip.w <= 0.0)
            {
                gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
                batchCenter = vec2(0.0);
                batchFlux   = vec3(0.0);
                batchSigma  = 1.0;
                return;
            }
            ndc = clip.xy / clip.w;
        }
        float dpi       = sqrt(max(logicalPixelArea, 1.0));
        float rawSigma  = radius / max(distR * pixelAngle, 1.0e-7);
        float sigmaPx = clamp(rawSigma, 0.55 * dpi, 4.5 * dpi);
        vec2  center  = (ndc * 0.5 + 0.5) * viewport.zw + viewport.xy;
        vec2  halfNdc = (3.5 * sigmaPx) * 2.0 / viewport.zw;
        if (abs(ndc.x) > 1.0 + halfNdc.x || abs(ndc.y) > 1.0 + halfNdc.y)
        {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            batchCenter = vec2(0.0);
            batchFlux   = vec3(0.0);
            batchSigma  = 1.0;
            return;
        }

        // Foreground dust extinction along the ray from the cluster toward the camera.
        vec3  rayToCam = normalize(eyeToGalaxy * (-eyePos));
        float dustHalf = min(volumeBounds.y, 10.0 * diskScaleHeights.z);
        float tMax     = distR;
        float a = dot(rayToCam.xz, rayToCam.xz);
        if (a > 1.0e-8)
        {
            float b = dot(p.xz, rayToCam.xz);
            float c = dot(p.xz, p.xz) - volumeBounds.x * volumeBounds.x;
            tMax = min(tMax, (sqrt(max(0.0, b * b - a * c)) - b) / a);
        }
        if (abs(rayToCam.y) > 1.0e-6)
        {
            float tExit = ((rayToCam.y > 0.0 ? dustHalf : -dustHalf) - p.y) / rayToCam.y;
            tMax        = clamp(tExit, 0.0, tMax);
        }
        float tau = 0.0;
        if (separableDisk && tMax > 1.0e-5)
        {
            int steps = clamp(int(ceil(tMax * 64.0)), 10, 64);
            float dt = tMax / float(steps);
            float mip = max(log2(max(distR * pixelAngle * 256.0, 1.0)) - 0.75, 0.0);
            float resolved = 1.0 - smoothstep(0.5, 2.5, mip);
            for (int i = 0; i < steps; ++i)
            {
                vec3  q  = p + rayToCam * ((float(i) + 0.5) * dt);
                vec2  uv = q.xz / (2.0 * volumeBounds.xz) + 0.5;
                float dustCol = textureLod(galaxySurface, uv, mip).a;
                dustCol *= 1.0 - smoothstep(0.92, 1.0, length(q.xz) / volumeBounds.x);
                if (resolved > 0.0)
                {
                    vec3 cloudOffset = patternPhase * vec3(0.73, 0.41, 0.59);
                    float height = textureLod(dustNoise, vec3(q.xz * 5.0, dot(q.xz, vec2(2.7, -1.9))) + cloudOffset, 0.0).r;
                    vec3 coarseOffset = cloudOffset + (height - 0.5) * vec3(0.65, -0.35, 0.8);
                    float coarse = textureLod(dustNoise, q * vec3(10.0, 24.0, 10.0) + coarseOffset, 0.0).r;
                    vec3 fineOffset = vec3(height, coarse, height - coarse);
                    float fine = mip < 2.2 ? textureLod(dustNoise, q * vec3(32.0, 72.0, 32.0) + fineOffset, 0.0).r : coarse;
                    q.y -= diskScaleHeights.z * resolved * 7.0 * (height - 0.5);
                    float clumping = exp(12.0 * (mix(coarse, fine, 0.45) - 0.5631));
                    dustCol *= mix(clumping, 1.0, smoothstep(0.5, 2.2, mip));
                }
                tau += dustCol * diskVerticalVert(q.y, diskScaleHeights.z) * dt;
                if (tau > 10.0)
                    break;
            }
        }
        vec3 dustTransmission = exp(-extinctionColor * tau);

        gl_Position = vec4(ndc + in_Position * halfNdc, 0.0, 1.0);
        batchCenter = center;
        batchFlux   = in_ClusterFluxKind.rgb
                    * (radianceScale * logicalPixelArea / max(distR * distR, 1.0e-6))
                    * dustTransmission * (volumeWeight * clusterWeight);
        batchSigma = sigmaPx;
        return;
    }

    vec4 rect   = renderMode == 1 ? in_PointRect : screenRect;
    gl_Position = vec4(mix(rect.xy, rect.zw, in_Position * 0.5 + 0.5), 0.0, 1.0);
    batchCenter = in_PointCenter;
    batchFlux   = in_PointFlux;
    batchSigma  = pointSigma;
}
