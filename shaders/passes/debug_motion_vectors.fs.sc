$input v_texcoord0

#include "common/common.sc"

SAMPLER2D(s_motionVectors, 0);

float hbgDebugAtan2(float y, float x)
{
    if (abs(x) < 1.0e-6)
    {
        return y >= 0.0 ? HBG_PI * 0.5 : -HBG_PI * 0.5;
    }
    float angle = atan(y / x);
    if (x < 0.0)
    {
        angle += y >= 0.0 ? HBG_PI : -HBG_PI;
    }
    return angle;
}

float hbgDebugSegmentDistance(vec2 samplePoint, vec2 segmentBegin, vec2 segmentEnd)
{
    const vec2 segment = segmentEnd - segmentBegin;
    const float lengthSquared = dot(segment, segment);
    const float t = lengthSquared > 1.0e-6 ? hbgSaturate(dot(samplePoint - segmentBegin, segment) / lengthSquared) : 0.0;
    return length(samplePoint - (segmentBegin + segment * t));
}

void main()
{
    const vec2 motion = texture2D(s_motionVectors, v_texcoord0).xy * 2.0;
    const float speed = length(motion);
    const vec3 backgroundColor = vec3(0.0, 0.0, 0.0);
    if (speed < 1.0e-5)
    {
        gl_FragColor = vec4(backgroundColor, 1.0);
        return;
    }

    const float phi = hbgDebugAtan2(motion.x, motion.y);
    const float hue = (phi / HBG_PI + 1.0) * 0.5;
    vec3 wheel = vec3(abs(hue * 6.0 - 3.0) - 1.0, 2.0 - abs(hue * 6.0 - 2.0),
                      2.0 - abs(hue * 6.0 - 4.0));
    wheel = hbgSaturate(wheel);

    const float maxSpeed = 60.0 / 0.15;
    const float absoluteLength = hbgSaturate(speed * maxSpeed);
    vec3 color = wheel * mix(0.03, 0.50, absoluteLength);

    const vec2 screenSize = max(u_global_screenSize.xy, vec2(1.0, 1.0));
    const vec2 pixel = v_texcoord0 * screenSize;
    const float cellSize = 24.0;
    const vec2 cell = floor(pixel / cellSize);
    const vec2 center = (cell + 0.5) * cellSize;
    const vec2 centerUv = hbgSaturate(center / screenSize);
    const vec2 centerMotion = texture2D(s_motionVectors, centerUv).xy * 2.0;
    const float centerSpeed = length(centerMotion);

    if (centerSpeed > 1.0e-5)
    {
        const vec2 motionPixels = centerMotion * screenSize;
        const float arrowLength = min(length(motionPixels) * 0.35, cellSize * 0.9);
        const vec2 direction = motionPixels / max(length(motionPixels), 1.0e-5);
        const vec2 begin = center - direction * (arrowLength * 0.5);
        const vec2 end = center + direction * (arrowLength * 0.5);
        const float lineDistance = hbgDebugSegmentDistance(pixel, begin, end);
        const float lineMask = 1.0 - step(1.25, lineDistance);

        const vec2 perpendicular = vec2(-direction.y, direction.x);
        const vec2 headBase = end - direction * min(5.0, arrowLength * 0.45);
        const float headDistance = min(
            hbgDebugSegmentDistance(pixel, end, headBase + perpendicular * 3.0),
            hbgDebugSegmentDistance(pixel, end, headBase - perpendicular * 3.0));
        const float headMask = 1.0 - step(1.25, headDistance);
        color = mix(color, vec3(1.0, 1.0, 1.0), max(lineMask, headMask));
    }

    gl_FragColor = vec4(color, 1.0);
}
