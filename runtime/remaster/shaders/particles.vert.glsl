#version 450
const vec2 LEAF_HALF = vec2(.122, .056);

layout(std140, binding = 0) uniform Frame {
    mat4 VP;
    vec4 eyeTime;      // eye.xyz, time_sec
    vec4 wind;         // heading deg, strength, phase rad, gust size cm
    vec4 options;      // amount 0..2, fade start, fade end, weather gain
    vec4 env;          // area, time_zone (0..3), weather (1..8), default_water_y
    vec4 depthParams;  // near, far, inv_w, inv_h
    vec4 crown[64];    // tree origins, w > 0 if active
    vec4 base[64];     // reserved, stable ID, residency, reserved
    vec4 key;          // sunDir.xyz, night_blend 0..1
    vec4 sun, sky, fog, limits, grid; // grid: gx, gz, gust_omega, tree_count
    vec4 ambient;      // tree_instances, ambient_slots, splash_slots, step_slots
    vec4 counts;       // flower_count, waterfall_count, player_speed, riding
};

layout(std140, binding = 1) uniform Sources {
    vec4 anchor[512];
    vec4 palette[64];
    vec4 splashPos[32]; // x, water_y, z, birth_time
    vec4 splashVel[32]; // vx, strength, vz, radius
    vec4 stepPos[24];   // x, y, z, birth_time
    vec4 stepDir[24];   // vx, speed, vz, material_id
    vec4 flower[32];    // x, y, z, color_id
    vec4 waterfall[8];  // x, y, z, width
};

layout(std430, binding = 3) readonly buffer Terrain { vec2 surface[]; };

layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 state;   // world_pos.xyz, alpha
layout(location = 2) out float light;
layout(location = 3) flat out vec4 pigment; // rgb albedo, w shape_id
layout(location = 4) out vec4 extra;   // x airborne/sun, y depth_fade_m, z emissive, w seed

uint hash1(uint n) {
    n ^= n >> 16; n *= 0x7feb352du; n ^= n >> 15; n *= 0x846ca68bu;
    return n ^ (n >> 16);
}
float rand1(uint n) { return float(hash1(n) >> 8) / 16777216.0; }

float gustAt(vec2 p, vec2 flow, vec2 side, float phase) {
    float k = 6.2831853 / max(100.0, wind.w);
    float x = k * dot(p, flow) - phase, y = k * dot(p, side);
    float warp = sin(.73 * x + 1.83 * y);
    float swell = sin(1.41 * x - .91 * y + 1.3 * warp);
    float blot = sin(3.17 * x + 2.31 * y + 1.6 * swell);
    float fringe = sin(6.83 * x - 4.73 * y + 2.1 * blot);
    return clamp(.5 + .13 * warp + .24 * swell + .18 * blot + .10 * fringe, 0., 1.);
}

// Returns vec2(height, flags). Bit 0 of flags = rejected cell.
vec2 groundSample(vec2 xz) {
    vec2 q = xz * (1024.0 / 1025.0) - grid.xy;
    ivec2 cell = ivec2(floor(q));
    if (any(lessThan(cell, ivec2(0))) || any(greaterThan(cell, ivec2(95))))
        return vec2(0.0, 1.0);
    int j = cell.y * 97 + cell.x;
    vec2 a = fract(q), h = surface[j];
    float b = surface[j + 1].x, c = surface[j + 97].x, d = surface[j + 98].x;
    float y = a.x + a.y <= 1.0 ? h.x + dot(a, vec2(b, c) - h.x) : d + dot(1.0 - a, vec2(c, b) - d);
    return vec2(y, h.y);
}

bool groundRejected(float flags) { return (int(flags + 0.5) & 1) != 0; }

float groundSlope(vec2 xz) {
    float h0 = groundSample(xz).x;
    float hx = groundSample(xz + vec2(1.0, 0.0)).x - h0;
    float hz = groundSample(xz + vec2(0.0, 1.0)).x - h0;
    return length(vec2(hx, hz));
}

void killVertex() {
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    uv = vec2(0.0);
    state = vec4(0.0);
    light = 0.0;
    pigment = vec4(0.0);
    extra = vec4(0.0);
}

void billboardBasis(vec3 p, float spin, out vec3 right, out vec3 up) {
    vec3 fwd = p - eyeTime.xyz;
    float d = length(fwd);
    fwd = d > 1e-4 ? fwd / d : vec3(0.0, 0.0, 1.0);
    vec3 refUp = abs(fwd.y) > 0.96 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
    vec3 r0 = normalize(cross(refUp, fwd));
    vec3 u0 = cross(fwd, r0);
    float cs = cos(spin), sn = sin(spin);
    right = r0 * cs + u0 * sn;
    up = -r0 * sn + u0 * cs;
}

void emitQuad(vec3 p, vec3 axis, vec3 across, vec2 halfSz, vec2 corner,
              float alpha, float lit, vec4 pig, vec4 ext) {
    alpha *= options.w;  // (0 while the clock wraps)
    if (alpha <= 0.002) { killVertex(); return; }
    uv = corner;
    state = vec4(p, alpha);
    light = lit;
    pigment = pig;
    extra = ext;
    vec3 q = p + axis * (corner.x * halfSz.x) + across * (corner.y * halfSz.y);
    gl_Position = VP * vec4(q, 1.0);
}

// Wrap-safe elapsed age in [0, 8192).
float elapsedSince(float now, float birth) {
    if (birth <= 0.0) return -1.0;
    float dt = now - birth;
    if (dt < -4096.0) dt += 8192.0;
    return dt;
}

// World-locked modular cell wrapping inside an N x N grid centered on focus.
// Keeps identical world coordinates & hash seeds as the camera turns or moves!
ivec2 wrapGridCell(int lx, int lz, ivec2 baseCell, int N) {
    int cx = baseCell.x + ((lx - baseCell.x) % N + N) % N;
    int cz = baseCell.y + ((lz - baseCell.y) % N + N) % N;
    return ivec2(cx, cz);
}

// First cell of the N x N window around the focus. The window reaches at least (N/2 - .5) cells to every side: a
// particle has to be faded out by then, measured at its cell and not where it drifted to, or it vanishes in plain view
// when the camera moves or turns.
ivec2 gridBase(vec2 focus, float cellSize, int N) {
    return ivec2(floor(focus / cellSize + 0.5)) - ivec2(N / 2, N / 2);
}

// Random place r (0..1) in a square of `span` metres that repeats over the world: the copy nearest the camera. It stays
// where it is while the camera moves and only changes sides at span / 2, where spanFade is 0 (a square that followed
// the camera in steps of 4 m took all its particles along, a jump at every step).
vec2 spanPlace(vec2 r, float span) {
    vec2 q = r * span;
    return q + span * floor((eyeTime.xz - q) / span + 0.5);
}
float spanFade(vec2 origin, float span) {
    vec2 d = abs(origin - eyeTime.xz);
    return 1.0 - smoothstep(0.36 * span, 0.49 * span, max(d.x, d.y));
}

// Seconds of drift after `age` seconds. A gust pushes a little ahead; it must not scale the whole way (age * speed *
// gust), or everything old slides back as the gust passes. 0.25 s keeps it going forward at any gust.
float driftTime(float age, float gust) {
    return age + 0.25 * (gust - 0.5);
}

uint hashCell(ivec2 c, uint salt) {
    return hash1(uint(c.x * 73856093) ^ uint(c.y * 19349663) ^ salt);
}

void main() {
#ifdef VULKAN
    int id = gl_InstanceIndex, v = gl_VertexIndex;
#else
    int id = gl_InstanceID, v = gl_VertexID;
#endif
    vec2 corner = vec2(v & 1, v >> 1) * 2.0 - 1.0;
    float now = eyeTime.w;
    float amount = options.x;
    if (amount <= 0.0) { killVertex(); return; }

    float heading = radians(wind.x);
    vec2 flow = vec2(cos(heading), sin(heading));
    vec2 side = vec2(-flow.y, flow.x);
    // Horizontal camera forward vector from perspective W row of VP
    vec2 camFwdRaw = vec2(VP[0][3], VP[2][3]);
    vec2 camFwd = length(camFwdRaw) > 1e-4 ? normalize(camFwdRaw) : flow;
    float windStr = wind.y;
    int area = int(env.x + 0.5);
    int tz = int(env.y + 0.5);
    int weather = int(env.z + 0.5);
    float waterY = env.w;
    int treeCount = int(grid.w + 0.5);

    int treeInst = int(ambient.x + 0.5);
    int ambSlots = int(ambient.y + 0.5);
    int splashSlots = int(ambient.z + 0.5);

    // =========================================================================
    // 1. FALLING LEAVES (0 .. treeInst - 1) — exact remaster_falling behavior
    // =========================================================================
    if (id < treeInst) {
        int i = id / 192, lane = id % 192;
        vec4 c = crown[i], b = base[i];
        uint slot = hash1(uint(b.y) * 192u + uint(lane));
        float period = 16.0;
        bool burst = lane >= 144;
        int index = burst ? lane - 144 : lane;
        float count = palette[i].w * amount * (burst ? .32 : 1.0);
        if (float(index) >= count || b.z <= 0.0) { killVertex(); return; }
        float birth = mod(6.111456 * float(index) + rand1(slot) * .33 + rand1(uint(b.y)) * 16.0, period);
        float age = mod(mod(now, period) - birth, period);
        uint cycle = uint(mod(floor((now - birth) / period), 512.0));
        uint seed = hash1(slot + cycle);
        vec4 source = anchor[i * 8 + int((uint(lane) + cycle) % 8u)];
        bool snow = source.w == 5.0;
        float phi = 6.2831853 * rand1(seed);
        vec2 start = source.xz + .29 * vec2(cos(phi), sin(phi));
        float fall = 4.9 + 1.9 * rand1(seed + 2u);
        float u = min(1.0, age / fall), air = sin(3.14159265 * u);
        float gust = gustAt(start * 100.0, flow, side, wind.z);
        float surge = smoothstep(.55, .9, gust);
        float release = 1.0;
        if (burst) release = smoothstep(.55, .8, gustAt(start * 100.0, flow, side, wind.z - age * grid.z)) * smoothstep(0.0, .3, windStr);
        float a = phi + u * (13.0 + 8.0 * rand1(seed + 3u));
        float travel = min(windStr, 1.0) * (3.5 + 3.0 * rand1(seed + 8u)) * (burst ? 1.55 : 1.0);
        vec2 landing = start + flow * travel + side * (rand1(seed + 4u) - .5) * 1.35;
        vec2 xz = mix(start, landing, u) + air * (side * .52 * sin(a) + flow * (.24 * cos(a) + windStr * (gust - .5 + surge) * 1.75));
        vec2 gsStart = groundSample(start), gsLand = groundSample(landing), gsNow = groundSample(xz);
        float floorY = gsLand.x;
        float height = mix(source.y, floorY + .018, u * (.66 + .34 * u)) + air * .11 * sin(1.9 * a);
        vec3 p = vec3(xz.x, height, xz.y);
        if (groundRejected(gsStart.y) || groundRejected(gsLand.y) || groundRejected(gsNow.y) || floorY >= source.y)
            release = 0.0;
        float alpha = smoothstep(.04, .46, age) * (1.0 - smoothstep(fall + 3.0, fall + 7.0, age));
        alpha *= release * clamp(count - float(index), 0.0, 1.0) * b.z * options.w;
        alpha *= (1.0 - smoothstep(options.y, options.z, distance(c.xyz, eyeTime.xyz))) * smoothstep(.35, 1.1, distance(p, eyeTime.xyz));
        if (alpha <= 0.002) { killVertex(); return; }
        float size = mix(.64, 1.38, rand1(seed + 21u)) * (snow ? .22 : 1.0);
        float yaw = phi + 4.0 * u + .72 * sin(a);
        float roll = mix(1.35 + a, 3.14159265 * round((1.35 + phi + 13.0 + 8.0 * rand1(seed + 3u)) / 3.14159265), smoothstep(.8, 1.0, u));
        float tilt = air * (.67 * sin(.91 * a) + .32 * cos(.44 * a));
        vec3 axis = vec3(cos(yaw) * cos(tilt), sin(tilt), sin(yaw) * cos(tilt));
        vec3 span = vec3(-sin(yaw), 0.0, cos(yaw));
        vec3 across = cos(roll) * span + sin(roll) * cross(span, axis);
        float lit = .84 + .70 * abs(dot(normalize(cross(axis, across)), normalize(key.xyz)));
        vec3 q = p + size * (axis * corner.x * LEAF_HALF.x + across * corner.y * LEAF_HALF.y);
        q.y += smoothstep(.85, 1.0, u) * (groundSample(q.xz).x - floorY);
        uv = corner;
        state = vec4(p, alpha);
        light = lit;
        pigment = vec4(palette[i].rgb * mix(.79, 1.29, rand1(seed + 5u)), source.w);
        extra = vec4(float(age < fall), 0.15, 0.0, rand1(seed + 9u));
        gl_Position = VP * vec4(q, 1.0);
        return;
    }

    int rem = id - treeInst;

    // =========================================================================
    // 2. AMBIENT FIELD PARTICLES (rem in 0 .. ambSlots - 1)
    // =========================================================================
    if (rem < ambSlots) {
        bool calmWeather = (weather != 3 && weather != 4 && weather != 7 && weather != 8);
        bool sunnyDay = (tz <= 1) && (weather == 1 || weather == 5 || weather == 0) && (sun.w > 0.45);
        bool duskNight = (tz >= 2) || (key.w > 0.55);

        // --- 2A. FIREFLIES (0..895): Dusk & night loose swarms of 5-9 in the view cone, above grass tips ---
        if (rem < 896) {
            float maxN = 448.0 * amount; // 64 view-cone cluster cells x 7 at 100%, x 14 at 200%
            if (!duskNight || !calmWeather || area == 5 || float(rem) >= maxN) { killVertex(); return; }
            int passIdx = rem / 448; // 0 for 0..100%, 1 for 100..200%
            int local = rem % 448;
            int cellIdx = local / 7; // 0..63 (8x8 grid)
            int member = local % 7;  // 0..6 (swarm of 5-7 per cluster)
            float cellSize = 2.8;
            vec2 focus = eyeTime.xz + camFwd * 10.5;
            ivec2 baseCell = gridBase(focus, cellSize, 8);
            ivec2 wc = wrapGridCell(cellIdx & 7, cellIdx >> 3, baseCell, 8);
            uint gseed = hashCell(wc, uint(area) * 13159u + uint(passIdx) * 9973u);
            // ~55% of cluster cells host a loose swarm of 5..7 fireflies
            int swarmSize = 5 + int(hash1(gseed + 1u) % 3u);
            if (rand1(gseed + 2u) > 0.58 || member >= swarmSize) { killVertex(); return; }

            uint s2 = hash1(gseed + uint(member) * 977u + 31u);
            vec2 gxz = (vec2(wc) + vec2(0.15 + 0.70 * rand1(gseed + 3u), 0.15 + 0.70 * rand1(gseed + 4u))) * cellSize;
            float lang = 6.2831853 * rand1(s2 + 4u);
            float lrad = 0.35 + 1.85 * sqrt(rand1(s2 + 5u));
            vec2 xz = gxz + lrad * vec2(cos(lang), sin(lang));
            vec2 gs = groundSample(xz);
            // Keep fireflies above tall grass tips (1.15..3.1 m, a few higher up to 4.0 m)
            float groundY = groundRejected(gs.y) ? eyeTime.y - 1.5 : gs.x;
            float hOff = (member == 0 && rand1(s2 + 7u) > 0.55) ? (2.6 + 1.4 * rand1(s2 + 6u)) : (1.15 + 1.85 * rand1(s2 + 6u));
            vec3 anchorPos = vec3(xz.x, max(groundY, waterY) + hOff, xz.y);

            // Slow organic wandering flight
            float t = now * (0.36 + 0.26 * rand1(s2 + 10u)) + 6.2831853 * rand1(s2 + 11u);
            vec3 p = anchorPos + vec3(
                0.70 * sin(t) + 0.28 * cos(t * 1.6),
                0.28 * sin(t * 1.15 + 1.1),
                0.70 * cos(t * 0.82) + 0.28 * sin(t * 1.45)
            );

            // Soft pulse: 0.4s fade in, 1.1s stay, 0.8s fade out, 1.4..2.6s dark pause (each on its own clock)
            float cycleLen = 3.7 + 1.3 * rand1(s2 + 12u);
            float pt = mod(now + rand1(s2 + 13u) * cycleLen, cycleLen);
            float pulse = smoothstep(0.0, 0.4, pt) * (1.0 - smoothstep(1.5, 2.3, pt));

            // Smooth edge fade around the view-cone sampling box so turning never pops
            float boxDist = length(gxz - focus);
            float boxFade = 1.0 - smoothstep(7.8, 9.8, boxDist);
            float dist = distance(p, eyeTime.xyz);
            float alpha = pulse * boxFade * clamp(maxN - float(rem), 0.0, 1.0);
            alpha *= smoothstep(2.2, 3.6, dist) * (1.0 - smoothstep(18.0, 24.0, dist));
            alpha *= (tz >= 2) ? 1.0 : smoothstep(0.55, 0.85, key.w);
            vec3 r, u;
            billboardBasis(p, 0.0, r, u);
            // Tiny bright core (3-6 px at 8 m) with soft weak halo fading to zero
            float sz = mix(0.028, 0.052, rand1(s2 + 14u)) * (0.85 + 0.25 * pulse);
            vec3 col = mix(vec3(0.76, 0.96, 0.24), vec3(1.0, 0.92, 0.36), rand1(s2 + 15u));
            emitQuad(p, r, u, vec2(sz), corner, alpha * 0.96, 1.0, vec4(col, 10.0), vec4(1.0, 0.35, 3.6, rand1(s2 + 16u)));
            return;
        }

        // --- 2B. REGIONAL PRIMARY (896..1407) ---
        if (rem < 1408) {
            int idx = rem - 896; // 0..511
            uint seed = hash1(uint(idx) * 1619u + uint(area) * 4111u);

            // AREA 1 (Fieldlands) & AREA 6 (Village): Dandelion seeds drifting in the view cone
            if (area == 1 || area == 6) {
                float maxN = (area == 1 ? 144.0 : 64.0) * amount; // 12x12 world-locked view-cone grid at 100%, 2x at 200%
                if (float(idx) >= maxN || weather == 7 || weather == 8) { killVertex(); return; }
                float weatherMul = (weather == 3) ? 0.25 : 1.0;
                int passIdx = idx / 144;
                int local = idx % 144;
                int gx_i = local % 12, gz_i = local / 12;
                float cellSize = 1.75;
                vec2 focus = eyeTime.xz + camFwd * 9.2;
                ivec2 baseCell = gridBase(focus, cellSize, 12);
                ivec2 wc = wrapGridCell(gx_i, gz_i, baseCell, 12);
                uint s2 = hashCell(wc, uint(area) * 7919u + uint(passIdx) * 4099u);
                // An occasional accent: ~1 cell in 7 by day/dusk (68% until 0.32.2 was a cloud of ~50 on screen), and
                // ~1/3 of that at night so fireflies have the stage. Thin them here, not with maxN: idx is a row of
                // cells, so a lower maxN empties whole strips of the meadow
                float seedProb = (tz >= 3) ? 0.05 : 0.14;
                if (rand1(s2 + 1u) > seedProb) { killVertex(); return; }

                float period = 10.0 + 6.0 * rand1(s2 + 2u);
                float age = mod(now + rand1(s2 + 3u) * period, period);
                uint cyc = uint(mod(floor((now + rand1(s2 + 3u) * period) / period), 1024.0));
                uint sc = hash1(s2 + cyc * 97u);

                vec2 origin = (vec2(wc) + vec2(rand1(sc + 4u), rand1(sc + 5u))) * cellSize;
                float gust = gustAt(origin * 100.0, flow, side, wind.z);
                float driftSpeed = max(0.45, windStr * 1.9) * 0.975;
                // Drift with grass wind; recenter back into cell neighborhood over period
                vec2 xz = origin + flow * (driftTime(age - period * 0.5, gust) * driftSpeed * 0.55) + side * (0.55 * sin(age * 0.9 + 6.283 * rand1(sc + 6u)));
                vec2 gs = groundSample(xz);
                float groundY = groundRejected(gs.y) ? eyeTime.y - 1.6 : gs.x;

                // Float from just above grass tips (1.15 m) to ~3.2 m high, with gentle rise & sink
                float rise = (rand1(sc + 12u) - 0.45) * 0.30 * age;
                float h = groundY + 1.15 + 2.15 * rand1(sc + 7u) + rise + 0.35 * sin(age * 0.8 + rand1(sc + 8u) * 6.283);
                vec3 p = vec3(xz.x, max(groundY + 0.95, h), xz.y);
                float boxFade = 1.0 - smoothstep(7.6, 9.6, length(origin - focus));
                float dist = distance(p, eyeTime.xyz);
                float alpha = smoothstep(0.0, 1.3, age) * (1.0 - smoothstep(period - 1.5, period, age));
                alpha *= boxFade * weatherMul * clamp(maxN - float(idx), 0.0, 1.0);
                // Nothing closer than 4.5 m (about where the player stands: a seed beside the camera was 140 px tall);
                // calm fade out past 14.5 m
                alpha *= smoothstep(4.5, 7.0, dist) * (1.0 - smoothstep(14.5, 20.0, dist));
                vec3 r, up;
                float sway = 0.25 * sin(age * 1.35 + rand1(sc + 9u) * 6.283) + 0.14 * windStr;
                billboardBasis(p, sway, r, up);
                // Nearest ones at most ~45 px tall at 1080p with readable stalk+tuft; smaller soft dot when far
                float sz = mix(0.040, 0.060, rand1(sc + 10u));
                vec3 col = mix(vec3(0.98, 0.96, 0.88), vec3(1.0, 0.99, 0.94), rand1(sc + 11u));
                // (dimmed by opacity: the fragment shader's soft clip would swallow a cut in light)
                emitQuad(p, r, up, vec2(sz, sz * 1.45), corner, alpha * 0.62, 1.25, vec4(col, 11.0),
                         vec4(1.0, 0.25, 0.0, clamp((dist - 4.5) / 9.5, 0.0, 1.0)));
                return;
            }

            // AREA 2 (Mirelands): Low mist over wet ground
            if (area == 2) {
                float maxN = 64.0 * amount;
                if (float(idx) >= maxN) { killVertex(); return; }
                float period = 18.0 + 10.0 * rand1(seed + 1u);
                float age = mod(now + rand1(seed + 2u) * period, period);
                uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 512.0));
                uint s2 = hash1(seed + cyc * 71u);
                vec2 origin = spanPlace(vec2(rand1(s2 + 3u), rand1(s2 + 4u)), 46.0);
                vec2 gs0 = groundSample(origin);
                // Prefer low / wet terrain in Mirelands
                if (gs0.x > waterY + 14.0 || groundSlope(origin) > 0.35) { killVertex(); return; }
                vec2 xz = origin + flow * (age * max(0.25, windStr * 0.9));
                vec2 gs = groundSample(xz);
                vec3 p = vec3(xz.x, max(gs.x, waterY) + 0.35 + 0.55 * rand1(s2 + 5u), xz.y);
                float dist = distance(p, eyeTime.xyz);
                float alpha = smoothstep(0.0, 4.0, age) * (1.0 - smoothstep(period - 4.0, period, age));
                alpha *= spanFade(origin, 46.0) * clamp(maxN - float(idx), 0.0, 1.0);
                alpha *= smoothstep(2.5, 6.5, dist) * (1.0 - smoothstep(24.0, 38.0, dist));
                vec3 r, up;
                billboardBasis(p, rand1(s2 + 6u) * 6.283 + age * 0.04, r, up);
                vec2 sz = vec2(mix(1.8, 3.2, rand1(s2 + 7u)), mix(0.65, 1.15, rand1(s2 + 8u)));
                vec3 col = vec3(0.76, 0.78, 0.74);
                emitQuad(p, r, up, sz, corner, alpha * 0.16, 0.9, vec4(col, 17.0), vec4(0.35, 1.4, 0.0, rand1(s2 + 9u)));
                return;
            }

            // AREA 3 (Coastlands): Fine spray where waves hit the shore
            if (area == 3) {
                float maxN = 140.0 * amount;
                if (float(idx) >= maxN) { killVertex(); return; }
                float period = 5.5 + 3.5 * rand1(seed + 1u);
                float age = mod(now + rand1(seed + 2u) * period, period);
                uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
                uint s2 = hash1(seed + cyc * 83u);
                vec2 origin = spanPlace(vec2(rand1(s2 + 3u), rand1(s2 + 4u)), 44.0);
                vec2 gs0 = groundSample(origin);
                // Shore band: terrain within [-0.8, +2.0] m of ocean waterY
                if (gs0.x < waterY - 0.8 || gs0.x > waterY + 2.0) { killVertex(); return; }
                float wavePulse = 0.55 + 0.45 * sin(now * 1.1 + origin.x * 0.12 + origin.y * 0.12);
                vec2 xz = origin + flow * (age * (0.9 + windStr * 1.8));
                float y = waterY + 0.12 + age * (0.35 + 0.25 * rand1(s2 + 5u)) - 0.04 * age * age;
                vec3 p = vec3(xz.x, max(waterY + 0.08, y), xz.y);
                float dist = distance(p, eyeTime.xyz);
                float alpha = smoothstep(0.0, 0.8, age) * (1.0 - smoothstep(period * 0.5, period, age));
                alpha *= spanFade(origin, 44.0) * wavePulse * clamp(maxN - float(idx), 0.0, 1.0);
                alpha *= smoothstep(1.2, 3.0, dist) * (1.0 - smoothstep(22.0, 36.0, dist));
                vec3 r, up;
                billboardBasis(p, rand1(s2 + 6u) * 6.283, r, up);
                bool fineDrop = (idx & 1) == 0;
                vec2 sz = fineDrop ? vec2(mix(0.028, 0.055, rand1(s2 + 7u))) : vec2(mix(0.45, 0.95, rand1(s2 + 7u)), mix(0.28, 0.55, rand1(s2 + 8u)));
                float shape = fineDrop ? 14.0 : 17.0;
                float op = fineDrop ? 0.55 : 0.15;
                emitQuad(p, r, up, sz, corner, alpha * op, 1.0, vec4(0.86, 0.91, 0.94, shape), vec4(0.8, fineDrop ? 0.2 : 0.9, 0.0, rand1(s2 + 9u)));
                return;
            }

            // AREA 4 (Highlands): Dust and small grass bits in the wind along ridges
            if (area == 4) {
                float maxN = 160.0 * amount;
                if (float(idx) >= maxN || weather == 3 || weather == 7) { killVertex(); return; }
                float period = 7.0 + 5.0 * rand1(seed + 1u);
                float age = mod(now + rand1(seed + 2u) * period, period);
                uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
                uint s2 = hash1(seed + cyc * 107u);
                vec2 origin = spanPlace(vec2(rand1(s2 + 3u), rand1(s2 + 4u)), 40.0);
                vec2 gs0 = groundSample(origin);
                float slp = groundSlope(origin);
                if (groundRejected(gs0.y) || (slp < 0.22 && gs0.x < 55.0)) { killVertex(); return; }
                float gust = gustAt(origin * 100.0, flow, side, wind.z);
                float spd = 1.6 + windStr * 3.8;
                vec2 xz = origin + flow * (driftTime(age, gust) * spd) + side * (0.5 * sin(age * 1.4 + rand1(s2 + 5u) * 6.283));
                vec2 gs = groundSample(xz);
                vec3 p = vec3(xz.x, gs.x + 0.25 + 1.4 * rand1(s2 + 6u) + 0.25 * sin(age * 2.1), xz.y);
                float dist = distance(p, eyeTime.xyz);
                float alpha = smoothstep(0.0, 0.9, age) * (1.0 - smoothstep(period - 1.4, period, age));
                alpha *= spanFade(origin, 40.0) * clamp(maxN - float(idx), 0.0, 1.0) * smoothstep(0.8, 2.2, dist) * (1.0 - smoothstep(18.0, 30.0, dist));
                bool isGrass = (idx % 3) == 0;
                if (isGrass) {
                    float yaw = age * 4.5 + rand1(s2 + 7u) * 6.283;
                    vec3 ax = vec3(cos(yaw), 0.4 * sin(yaw * 1.3), sin(yaw));
                    vec3 ac = normalize(cross(ax, vec3(0.0, 1.0, 0.0) + 0.2 * flow.xyx));
                    emitQuad(p, ax, ac, vec2(0.055, 0.016), corner, alpha * 0.78, 0.95, vec4(0.32, 0.42, 0.22, 15.0), vec4(0.7, 0.2, 0.0, rand1(s2 + 8u)));
                } else {
                    vec3 r, up;
                    billboardBasis(p, age * 0.7, r, up);
                    emitQuad(p, r, up, vec2(mix(0.03, 0.07, rand1(s2 + 7u))), corner, alpha * 0.45, 0.9, vec4(0.62, 0.56, 0.47, 16.0), vec4(0.7, 0.3, 0.0, rand1(s2 + 8u)));
                }
                return;
            }

            // AREA 5 (Icelands): Snow blowing off ridges
            if (area == 5) {
                float maxN = 192.0 * amount;
                if (float(idx) >= maxN) { killVertex(); return; }
                float snowBoost = (weather == 4 || weather == 8) ? 1.35 : 1.0;
                float period = 6.0 + 4.0 * rand1(seed + 1u);
                float age = mod(now + rand1(seed + 2u) * period, period);
                uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
                uint s2 = hash1(seed + cyc * 113u);
                vec2 origin = spanPlace(vec2(rand1(s2 + 3u), rand1(s2 + 4u)), 42.0);
                vec2 gs0 = groundSample(origin);
                float slp = groundSlope(origin);
                if (groundRejected(gs0.y) || (slp < 0.16 && (idx & 3) != 0)) { killVertex(); return; }
                float gust = gustAt(origin * 100.0, flow, side, wind.z);
                float spd = (1.8 + windStr * 4.2) * snowBoost;
                vec2 xz = origin + flow * (driftTime(age, gust) * spd) + side * (0.45 * sin(age * 1.5 + rand1(s2 + 5u) * 6.283));
                vec2 gs = groundSample(xz);
                vec3 p = vec3(xz.x, gs.x + 0.12 + 0.9 * rand1(s2 + 6u) + 0.2 * sin(age * 1.9), xz.y);
                float dist = distance(p, eyeTime.xyz);
                float alpha = smoothstep(0.0, 0.7, age) * (1.0 - smoothstep(period - 1.2, period, age));
                alpha *= spanFade(origin, 42.0) * clamp(maxN - float(idx), 0.0, 1.0) * smoothstep(0.9, 2.5, dist) * (1.0 - smoothstep(18.0, 32.0, dist));
                vec3 r, up;
                billboardBasis(p, heading + 0.2 * sin(age), r, up);
                bool wisp = (idx % 4) == 0;
                vec2 sz = wisp ? vec2(mix(0.45, 0.95, rand1(s2 + 7u)), mix(0.14, 0.28, rand1(s2 + 8u)))
                               : vec2(mix(0.025, 0.055, rand1(s2 + 7u)));
                float shape = wisp ? 17.0 : 16.0;
                float op = wisp ? 0.22 : 0.62;
                // Strictly scene-lit cool snow albedo (never glows white at night!)
                emitQuad(p, r, up, sz, corner, alpha * op, 1.0, vec4(0.84, 0.89, 0.95, shape), vec4(0.85, wisp ? 0.7 : 0.2, 0.0, rand1(s2 + 9u)));
                return;
            }
            killVertex();
            return;
        }

        // --- 2C. REGIONAL SECONDARY (1408..1663) ---
        if (rem < 1664) {
            int idx = rem - 1408; // 0..255
            uint seed = hash1(uint(idx) * 2053u + uint(area) * 7919u);

            // AREA 1 (Fieldlands) & AREA 6 (Village): Tiny warm sunlit specks in the view cone
            if (area == 1 || area == 6) {
                float maxN = (area == 1 ? 128.0 : 48.0) * amount;
                if (!sunnyDay || float(idx) >= maxN) { killVertex(); return; }
                int passIdx = idx / 128;
                int local = idx % 128;
                int gx_i = local % 16, gz_i = local / 16;
                float cellSize = 1.6;
                vec2 focus = eyeTime.xz + camFwd * 8.5;
                ivec2 baseCell = gridBase(focus, cellSize, 16);
                ivec2 wc = wrapGridCell(gx_i, gz_i, baseCell, 16);
                uint s2 = hashCell(wc, uint(area) * 5381u + uint(passIdx) * 3571u);
                float period = 9.0 + 6.0 * rand1(s2 + 1u);
                float age = mod(now + rand1(s2 + 2u) * period, period);
                vec2 xz = (vec2(wc) + vec2(rand1(s2 + 3u), rand1(s2 + 4u))) * cellSize;
                vec2 gs = groundSample(xz);
                float groundY = groundRejected(gs.y) ? eyeTime.y - 1.5 : gs.x;
                vec3 p = vec3(
                    xz.x + 0.32 * sin(now * 0.45 + rand1(s2 + 5u) * 6.283),
                    groundY + 1.1 + 2.6 * rand1(s2 + 6u) + 0.25 * sin(now * 0.35 + rand1(s2 + 7u) * 6.283),
                    xz.y + 0.32 * cos(now * 0.40 + rand1(s2 + 8u) * 6.283)
                );
                float dist = distance(p, eyeTime.xyz);
                float boxFade = 1.0 - smoothstep(7.5, 10.0, length(xz - focus));
                float shimmer = 0.45 + 0.55 * sin(now * 1.8 + rand1(s2 + 9u) * 6.283);
                float alpha = smoothstep(0.0, 1.5, age) * (1.0 - smoothstep(period - 1.5, period, age));
                alpha *= boxFade * shimmer * clamp(maxN - float(idx), 0.0, 1.0);
                alpha *= smoothstep(1.8, 3.0, dist) * (1.0 - smoothstep(12.0, 18.0, dist));
                vec3 r, up;
                billboardBasis(p, 0.0, r, up);
                float sz = mix(0.015, 0.026, rand1(s2 + 10u));
                emitQuad(p, r, up, vec2(sz), corner, alpha * 0.72, 1.2, vec4(1.0, 0.94, 0.76, 12.0), vec4(1.0, 0.2, 0.0, rand1(s2 + 11u)));
                return;
            }

            // AREA 2 (Mirelands): Bubbles in the mud
            if (area == 2) {
                float maxN = 48.0 * amount;
                if (float(idx) >= maxN) { killVertex(); return; }
                float period = 3.2 + 3.8 * rand1(seed + 1u);
                float age = mod(now + rand1(seed + 2u) * period, period);
                float life = 1.35; // brief swell then pop, calm pause between
                if (age > life) { killVertex(); return; }
                uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
                uint s2 = hash1(seed + cyc * 53u);
                vec2 xz = spanPlace(vec2(rand1(s2 + 3u), rand1(s2 + 4u)), 30.0);
                vec2 gs = groundSample(xz);
                if (gs.x > waterY + 6.0 || groundSlope(xz) > 0.18) { killVertex(); return; }
                float u = age / life;
                vec3 p = vec3(xz.x, gs.x + 0.03 + 0.04 * u, xz.y);
                float dist = distance(p, eyeTime.xyz);
                float alpha = smoothstep(0.0, 0.2, u) * (1.0 - smoothstep(0.85, 1.0, u));
                alpha *= spanFade(xz, 30.0) * clamp(maxN - float(idx), 0.0, 1.0) * smoothstep(0.8, 2.0, dist) * (1.0 - smoothstep(14.0, 22.0, dist));
                float rad = mix(0.025, 0.095, sqrt(u)) * mix(0.7, 1.3, rand1(s2 + 5u));
                emitQuad(p, vec3(1.0, 0.0, 0.0), vec3(0.0, 0.0, 1.0), vec2(rad), corner, alpha * 0.65, 1.0, vec4(0.38, 0.34, 0.26, 18.0), vec4(0.7, 0.15, 0.0, u));
                return;
            }

            // AREA 3 (Coastlands) & AREA 6 (Prelude Beach): Sand blowing along the beach
            if (area == 3 || area == 6) {
                float maxN = (area == 3 ? 128.0 : 64.0) * amount;
                if (float(idx) >= maxN || weather == 3 || weather == 7) { killVertex(); return; }
                float period = 5.0 + 4.0 * rand1(seed + 1u);
                float age = mod(now + rand1(seed + 2u) * period, period);
                uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
                uint s2 = hash1(seed + cyc * 67u);
                vec2 origin = spanPlace(vec2(rand1(s2 + 3u), rand1(s2 + 4u)), 38.0);
                vec2 gs0 = groundSample(origin);
                if (groundRejected(gs0.y) || gs0.x < waterY + 0.1 || gs0.x > waterY + 7.5 || groundSlope(origin) > 0.32) { killVertex(); return; }
                float gust = gustAt(origin * 100.0, flow, side, wind.z);
                vec2 xz = origin + flow * (driftTime(age, gust) * (1.4 + windStr * 3.0) * 0.95);
                vec2 gs = groundSample(xz);
                vec3 p = vec3(xz.x, gs.x + 0.06 + 0.42 * rand1(s2 + 5u) + 0.08 * sin(age * 3.2), xz.y);
                float dist = distance(p, eyeTime.xyz);
                float alpha = smoothstep(0.0, 0.6, age) * (1.0 - smoothstep(period - 1.0, period, age));
                alpha *= spanFade(origin, 38.0) * clamp(maxN - float(idx), 0.0, 1.0) * smoothstep(0.7, 1.8, dist) * (1.0 - smoothstep(16.0, 26.0, dist));
                vec3 r, up;
                billboardBasis(p, heading, r, up);
                emitQuad(p, r, up, vec2(mix(0.025, 0.055, rand1(s2 + 6u)), mix(0.014, 0.026, rand1(s2 + 7u))),
                         corner, alpha * 0.50, 0.95, vec4(0.82, 0.76, 0.62, 16.0), vec4(0.8, 0.18, 0.0, rand1(s2 + 8u)));
                return;
            }

            // AREA 5 (Icelands): Glittering ice specks in the sun
            if (area == 5) {
                float maxN = 96.0 * amount;
                if (!sunnyDay || float(idx) >= maxN) { killVertex(); return; }
                float period = 8.0 + 6.0 * rand1(seed + 1u);
                float age = mod(now + rand1(seed + 2u) * period, period);
                uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
                uint s2 = hash1(seed + cyc * 89u);
                vec2 xz = spanPlace(vec2(rand1(s2 + 3u), rand1(s2 + 4u)), 32.0);
                vec2 gs = groundSample(xz);
                if (groundRejected(gs.y)) { killVertex(); return; }
                vec3 p = vec3(xz.x + flow.x * age * 0.4, gs.x + 0.5 + 3.0 * rand1(s2 + 5u), xz.y + flow.y * age * 0.4);
                float dist = distance(p, eyeTime.xyz);
                // Brief subtle glint as crystal tumbles into sun angle
                float glint = pow(max(0.0, sin(now * (2.2 + 2.0 * rand1(s2 + 6u)) + rand1(s2 + 7u) * 6.283)), 8.0);
                float alpha = glint * smoothstep(0.0, 1.0, age) * (1.0 - smoothstep(period - 1.0, period, age));
                alpha *= spanFade(xz, 32.0) * clamp(maxN - float(idx), 0.0, 1.0) * smoothstep(1.0, 2.5, dist) * (1.0 - smoothstep(14.0, 24.0, dist));
                vec3 r, up;
                billboardBasis(p, 0.785, r, up);
                float sz = mix(0.015, 0.028, rand1(s2 + 8u));
                emitQuad(p, r, up, vec2(sz), corner, alpha * 0.72, 1.15, vec4(0.88, 0.95, 1.0, 19.0), vec4(1.0, 0.2, 0.0, rand1(s2 + 9u)));
                return;
            }
            killVertex();
            return;
        }

        // --- 2D. FLOWER PETALS IN THE WIND (1664..1855): Everywhere ---
        if (rem < 1856) {
            int idx = rem - 1664; // 0..191
            int nFlowers = int(counts.x + 0.5);
            float maxN = 96.0 * amount;
            if (nFlowers <= 0 || float(idx) >= maxN || weather == 7 || weather == 8) { killVertex(); return; }
            int fi = idx % nFlowers;
            vec4 src = flower[fi];  // w: colour + 0.9 * how far the spot is faded in (place_flowers)
            float srcFade = fract(src.w) / 0.9;
            if (srcFade <= 0.0) { killVertex(); return; }
            uint seed = hash1(uint(idx) * 2687u + uint(fi) * 193u);
            float period = 10.0 + 6.0 * rand1(seed + 1u);
            float age = mod(now + rand1(seed + 2u) * period, period);
            uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
            uint s2 = hash1(seed + cyc * 43u);

            float ang = 6.2831853 * rand1(s2 + 3u);
            vec2 start = src.xz + vec2(cos(ang), sin(ang)) * (1.8 * sqrt(rand1(s2 + 4u)));
            float gust = gustAt(start * 100.0, flow, side, wind.z);
            float spd = max(0.5, windStr * 2.4);
            vec2 xz = start + flow * (driftTime(age, gust) * spd) + side * (0.65 * sin(age * 1.4 + rand1(s2 + 5u) * 6.283));
            vec2 gs = groundSample(xz);
            float y = max(src.y, gs.x + 0.15) + 0.35 + 1.1 * sin(min(1.0, age / period) * 3.14159265) * rand1(s2 + 6u);
            vec3 p = vec3(xz.x, y, xz.y);
            float dist = distance(p, eyeTime.xyz);
            float alpha = smoothstep(0.0, 1.0, age) * (1.0 - smoothstep(period - 1.5, period, age));
            alpha *= clamp(maxN - float(idx), 0.0, 1.0) * smoothstep(0.6, 1.8, dist) * (1.0 - smoothstep(16.0, 26.0, dist));

            float yaw = age * 2.8 + rand1(s2 + 7u) * 6.283;
            float tilt = 0.7 * sin(age * 3.5 + rand1(s2 + 8u) * 6.283);
            vec3 ax = vec3(cos(yaw) * cos(tilt), sin(tilt), sin(yaw) * cos(tilt));
            vec3 sp = vec3(-sin(yaw), 0.0, cos(yaw));
            vec3 ac = cos(age * 3.2) * sp + sin(age * 3.2) * cross(sp, ax);
            float lit = 0.85 + 0.55 * abs(dot(normalize(cross(ax, ac)), normalize(key.xyz)));
            int cid = int(src.w) & 3;
            vec3 col = cid == 0 ? vec3(0.95, 0.92, 0.84) :
                       cid == 1 ? vec3(0.94, 0.66, 0.72) :
                       cid == 2 ? vec3(0.96, 0.84, 0.42) :
                                  vec3(0.76, 0.68, 0.92);
            emitQuad(p, ax, ac, vec2(0.052, 0.036) * mix(0.75, 1.3, rand1(s2 + 9u)),
                     corner, alpha * srcFade * 0.82, lit, vec4(col, 20.0), vec4(0.9, 0.2, 0.0, rand1(s2 + 10u)));
            return;
        }

        // --- 2E. WATERFALL FOOT MIST (1856..2111): Everywhere near waterfalls ---
        if (rem < 2112) {
            int idx = rem - 1856; // 0..255
            int nFalls = int(counts.y + 0.5);
            float maxN = 128.0 * amount;
            if (nFalls <= 0 || float(idx) >= maxN) { killVertex(); return; }
            int wi = idx % nFalls;
            vec4 wf = waterfall[wi];
            uint seed = hash1(uint(idx) * 3571u + uint(wi) * 211u);
            float period = 4.5 + 3.0 * rand1(seed + 1u);
            float age = mod(now + rand1(seed + 2u) * period, period);
            float u = age / period;
            uint cyc = uint(mod(floor((now + rand1(seed + 2u) * period) / period), 1024.0));
            uint s2 = hash1(seed + cyc * 37u);
            float ang = 6.2831853 * rand1(s2 + 3u);
            float rad = wf.w * 0.55 * sqrt(rand1(s2 + 4u));
            vec3 p = wf.xyz + vec3(cos(ang) * rad, 0.3 + u * (2.6 + 1.8 * rand1(s2 + 5u)), sin(ang) * rad);
            p.xz += flow * (age * (0.4 + windStr * 0.9));
            float dist = distance(p, eyeTime.xyz);
            float alpha = smoothstep(0.0, 0.25, u) * (1.0 - smoothstep(0.55, 1.0, u));
            alpha *= clamp(maxN - float(idx), 0.0, 1.0) * smoothstep(2.0, 5.0, dist) * (1.0 - smoothstep(45.0, 65.0, dist));
            vec3 r, up;
            billboardBasis(p, rand1(s2 + 6u) * 6.283 + u * 0.5, r, up);
            float sz = mix(0.85, 2.1, u) * mix(0.75, 1.25, rand1(s2 + 7u));
            emitQuad(p, r, up, vec2(sz, sz * 0.72), corner, alpha * 0.22, 0.95, vec4(0.88, 0.93, 0.96, 17.0), vec4(0.85, 1.6, 0.0, rand1(s2 + 8u)));
            return;
        }

        // --- 2F. WIND-SLANTED STORM PRECIPITATION (2112..2623): Rain streaks & blizzard diamond flakes ---
        {
            int idx = rem - 2112; // 0..511
            bool isRain = (weather == 3 || weather == 7);
            bool isSnow = (weather == 4 || weather == 8);
            if (!isRain && !isSnow) { killVertex(); return; }

            bool heavyStorm = (weather == 7 || weather == 8);
            float stormIntensity = heavyStorm ? 1.0 : 0.62;
            float baseMax = isRain ? (heavyStorm ? 352.0 : 192.0) : (heavyStorm ? 320.0 : 176.0);
            float maxN = min(512.0, baseMax * amount);
            if (float(idx) >= maxN) { killVertex(); return; }

            int passIdx = idx / 256;
            int local = idx % 256;
            int gx_i = local & 15, gz_i = local >> 4;
            float cellSize = 1.65;
            vec2 focus = eyeTime.xz + camFwd * 11.0;
            ivec2 baseCell = gridBase(focus, cellSize, 16);
            ivec2 wc = wrapGridCell(gx_i, gz_i, baseCell, 16);
            uint s2 = hashCell(wc, uint(area) * 16411u + uint(passIdx) * 8191u + (isSnow ? 4391u : 1993u));

            vec2 origin = (vec2(wc) + vec2(rand1(s2 + 1u), rand1(s2 + 2u))) * cellSize;
            float gust = gustAt(origin * 100.0, flow, side, wind.z);
            float phase0 = rand1(s2 + 3u);
            float colH = 14.5;

            if (isRain) {
                // Wind-slanted translucent rain streaks aligned with instantaneous 3D wind-fall vector
                float fallSpd = mix(11.5, 16.5, rand1(s2 + 4u)) * mix(0.86, 1.16, stormIntensity);
                float windCarry = (2.8 + windStr * 4.2) * (0.78 + 0.44 * gust) * mix(0.75, 1.25, stormIntensity);
                float sideDrift = (rand1(s2 + 5u) - 0.5) * 0.65;
                vec3 fallVel = vec3(flow.x * windCarry + side.x * sideDrift, -fallSpd, flow.y * windCarry + side.y * sideDrift);

                // Deterministic at now == 0 (CEUS_REMASTER_STILL=1 freezes streaks mid-air cleanly)
                float u = fract(phase0 + (now * fallSpd) / colH);
                vec2 xz = origin + flow * ((u - 0.5) * (colH * windCarry / fallSpd));
                vec2 gs = groundSample(xz);
                float groundY = groundRejected(gs.y) ? eyeTime.y - 2.2 : gs.x;
                float y = groundY + (1.0 - u) * colH;
                if (y < groundY + 0.20) { killVertex(); return; }
                vec3 p = vec3(xz.x, y, xz.y);

                float dist = distance(p, eyeTime.xyz);
                float boxFade = 1.0 - smoothstep(9.6, 12.3, length(origin - focus));
                float vertFade = smoothstep(0.0, 0.12, u) * (1.0 - smoothstep(0.86, 1.0, u));
                float alpha = vertFade * boxFade * clamp(maxN - float(idx), 0.0, 1.0);
                alpha *= smoothstep(2.0, 3.8, dist) * (1.0 - smoothstep(17.0, 26.0, dist));

                vec3 toCam = normalize(eyeTime.xyz - p);
                vec3 vProj = fallVel - toCam * dot(fallVel, toCam);
                vec3 streakDir = length(vProj) > 0.05 ? normalize(vProj) : vec3(0.0, -1.0, 0.0);
                vec3 sideDir = normalize(cross(toCam, streakDir));

                float halfW = mix(0.008, 0.017, rand1(s2 + 6u)) * mix(0.88, 1.15, stormIntensity);
                float halfL = mix(0.42, 0.92, rand1(s2 + 7u)) * mix(0.82, 1.22, stormIntensity);
                vec3 col = mix(vec3(0.76, 0.84, 0.93), vec3(0.88, 0.93, 0.98), rand1(s2 + 8u));
                emitQuad(p, sideDir, streakDir, vec2(halfW, halfL), corner,
                         alpha * mix(0.24, 0.36, stormIntensity), 1.0, vec4(col, 21.0), vec4(0.95, 0.25, 0.0, 0.05));
                return;
            } else {
                // Blizzard / snowstorm: ~20% soft painterly diamond snow crystals, ~80% wind-driven sleet/snow streaks
                bool isDiamond = (idx % 5) == 0;
                float fallSpd = isDiamond
                    ? mix(1.9, 3.3, rand1(s2 + 4u))
                    : mix(5.4, 8.6, rand1(s2 + 4u)) * mix(0.88, 1.16, stormIntensity);
                float windCarry = (isDiamond ? (1.8 + windStr * 2.8) : (2.6 + windStr * 4.4))
                                  * (0.76 + 0.48 * gust) * mix(0.75, 1.25, stormIntensity);
                float u = fract(phase0 + (now * fallSpd) / colH);
                float flutter = isDiamond ? (0.42 * sin(now * 1.45 + phase0 * 6.2831853)) : 0.0;
                vec2 xz = origin + flow * ((u - 0.5) * (colH * windCarry / fallSpd)) + side * flutter;
                vec2 gs = groundSample(xz);
                float groundY = groundRejected(gs.y) ? eyeTime.y - 2.2 : gs.x;
                float y = groundY + (1.0 - u) * colH;
                if (y < groundY + 0.18) { killVertex(); return; }
                vec3 p = vec3(xz.x, y, xz.y);

                float dist = distance(p, eyeTime.xyz);
                float boxFade = 1.0 - smoothstep(9.6, 12.3, length(origin - focus));
                float vertFade = smoothstep(0.0, 0.12, u) * (1.0 - smoothstep(0.86, 1.0, u));
                float alpha = vertFade * boxFade * clamp(maxN - float(idx), 0.0, 1.0);
                alpha *= smoothstep(1.9, 3.6, dist) * (1.0 - smoothstep(16.5, 25.0, dist));

                if (isDiamond) {
                    vec3 r, up;
                    float tilt = 0.18 * sin(phase0 * 6.2831853 + now * 0.7) + 0.12 * clamp(windStr, 0.0, 1.5);
                    billboardBasis(p, tilt, r, up);
                    float sz = mix(0.042, 0.088, rand1(s2 + 6u)) * mix(0.90, 1.15, stormIntensity);
                    float gleam = 0.72 + 0.28 * sin(now * 1.8 + phase0 * 6.2831853);
                    vec3 col = mix(vec3(0.82, 0.89, 0.97), vec3(0.94, 0.97, 1.0), rand1(s2 + 8u));
                    emitQuad(p, r, up, vec2(sz * 1.12, sz), corner,
                             alpha * gleam * mix(0.46, 0.64, stormIntensity), 1.0, vec4(col, 22.0), vec4(0.95, 0.25, 0.0, rand1(s2 + 9u)));
                } else {
                    vec3 fallVel = vec3(flow.x * windCarry, -fallSpd, flow.y * windCarry);
                    vec3 toCam = normalize(eyeTime.xyz - p);
                    vec3 vProj = fallVel - toCam * dot(fallVel, toCam);
                    vec3 streakDir = length(vProj) > 0.05 ? normalize(vProj) : vec3(0.0, -1.0, 0.0);
                    vec3 sideDir = normalize(cross(toCam, streakDir));
                    float halfW = mix(0.011, 0.022, rand1(s2 + 6u)) * mix(0.90, 1.14, stormIntensity);
                    float halfL = mix(0.28, 0.64, rand1(s2 + 7u)) * mix(0.85, 1.20, stormIntensity);
                    vec3 col = mix(vec3(0.80, 0.87, 0.95), vec3(0.92, 0.96, 1.0), rand1(s2 + 8u));
                    emitQuad(p, sideDir, streakDir, vec2(halfW, halfL), corner,
                             alpha * mix(0.22, 0.34, stormIntensity), 1.0, vec4(col, 21.0), vec4(0.95, 0.25, 0.0, 0.82));
                }
                return;
            }
        }
    }

    rem -= ambSlots;

    // =========================================================================
    // 3. WATER SPLASHES (rem in 0 .. splashSlots - 1): 32 events x 72 quads
    //    0..39 : dense close fan of sharp velocity-stretched teardrops (1.5-4 cm, few to 6 cm)
    //            real gravity, 0.35-0.6 s flight, knee height walking, mid-thigh running
    //    40..63: small crisp landing rings on water_y (rejected on sand)
    //    64..71: tiny lifted-foot drip teardrops
    // =========================================================================
    if (rem < splashSlots) {
        int ev = rem / 72;
        int sub = rem % 72;
        vec4 sp = splashPos[ev];
        vec4 sv = splashVel[ev];
        float age = elapsedSince(now, sp.w);
        float strength = sv.y;
        float depthScale = clamp(sv.w, 0.15, 1.0);
        if (age < 0.0 || age > 0.98 || strength <= 0.01) { killVertex(); return; }

        vec2 moveDir = length(sv.xz) > 0.15 ? normalize(sv.xz) : camFwd;
        vec2 moveSide = vec2(-moveDir.y, moveDir.x);
        float runFactor = clamp((strength - 0.62) / 0.72, 0.0, 1.0); // 0=walk, 1=run/landing

        // Restrained fan that adds cleanly to the game's own splash:
        // ~16 drops walking at 100%, ~30 running, scaled by water depth and slider
        float baseDrops = mix(16.0, 30.0, runFactor) * depthScale * min(amount, 1.5);
        int activeDrops = int(clamp(round(baseDrops), 3.0, 40.0));
        int activeRings = int(clamp(round(baseDrops * 0.55), 2.0, 24.0));
        int activeDrips = int(clamp(round(mix(4.0, 7.0, runFactor) * depthScale * min(amount, 1.4)), 1.0, 8.0));

        if (sub < 40 && sub >= activeDrops) { killVertex(); return; }
        if (sub >= 40 && sub < 64 && (sub - 40) >= activeRings) { killVertex(); return; }
        if (sub >= 64 && (sub - 64) >= activeDrips) { killVertex(); return; }

        if (sub < 40) {
            uint s2 = hash1(uint(ev) * 199u + uint(sub) * 971u + uint(sp.w * 60.0));
            // Dense forward + sideways fan (-105 deg to +105 deg) starting right at the stepping foot
            float fanT = (float(sub) + 0.5) / float(activeDrops) * 2.0 - 1.0;
            float fanAng = fanT * 1.85 + (rand1(s2 + 2u) - 0.5) * 0.28;
            vec2 dir2 = moveDir * cos(fanAng) + moveSide * sin(fanAng);
            // Close fan: lands ~0.20..0.72 m from foot walking, ~0.32..1.00 m running
            float outSpd = (0.52 + 0.82 * rand1(s2 + 3u)) * mix(0.88, 1.30, runFactor);
            // Real gravity g=9.8:
            // Walking: upSpd 1.70..2.85 -> flight 0.35..0.58 s, apex 0.15..0.41 m (knee height)
            // Running: upSpd 2.05..3.40 -> flight 0.42..0.60 s, apex 0.21..0.59 m (mid-thigh max)
            float upSpd = mix(1.70 + 1.15 * rand1(s2 + 4u), 2.05 + 1.35 * rand1(s2 + 4u), runFactor) * mix(0.82, 1.0, depthScale);
            float tLand = (2.0 * upSpd) / 9.8;
            if (age > tLand) { killVertex(); return; }
            float u = age / tLand;
            vec3 vel0 = vec3(dir2.x * outSpd + sv.x * 0.12, upSpd, dir2.y * outSpd + sv.z * 0.12);
            vec3 p = vec3(sp.x + dir2.x * 0.04, sp.y + 0.02, sp.z + dir2.y * 0.04)
                     + vel0 * age + vec3(0.0, -4.9 * age * age, 0.0);
            if (p.y < sp.y - 0.005) { killVertex(); return; }

            // Velocity-aligned billboard along instantaneous flight vector
            vec3 vNow = vel0 + vec3(0.0, -9.8 * age, 0.0);
            vec3 toCam = normalize(eyeTime.xyz - p);
            vec3 vProj = vNow - toCam * dot(vNow, toCam);
            float vProjLen = length(vProj);
            vec3 flyDir = vProjLen > 0.05 ? (vProj / vProjLen) : vec3(0.0, 1.0, 0.0);
            vec3 sideDir = normalize(cross(toCam, flyDir));

            // Mix: ~2/3 small irregular specks (1-2 cm), ~1/3 readable teardrops (2-4.5 cm, few to 6 cm max)
            bool isTeardrop = (sub % 3) == 0;
            float rPick = rand1(s2 + 5u);
            float halfW, halfL, shapeVar;
            if (!isTeardrop) {
                halfW = mix(0.005, 0.010, rPick); // 1.0 - 2.0 cm irregular speck
                halfL = halfW * mix(1.05, 1.45, rand1(s2 + 8u));
                shapeVar = 0.05 + 0.35 * rand1(s2 + 7u); // < 0.5 => irregular speck in FS
            } else {
                halfW = (rPick > 0.80) ? mix(0.017, 0.024, (rPick - 0.80) / 0.20)
                                       : mix(0.011, 0.017, rPick / 0.80);
                float stretch = clamp(1.25 + length(vNow) * 0.40, 1.25, 2.55);
                halfL = min(0.030, halfW * stretch); // hard cap at 6 cm total length
                // 0.55..1.0 => readable teardrop; >0.80 gets subtle blue-green hint in center
                shapeVar = mix(0.55, 1.0, rPick);
            }

            float alpha = smoothstep(0.0, 0.05, u) * (1.0 - smoothstep(0.82, 1.0, u));
            alpha *= smoothstep(0.35, 0.9, distance(p, eyeTime.xyz));
            // Pale, low-saturation nearly-white with faint blue tint (matches game's splash)
            vec3 col = mix(vec3(0.89, 0.94, 0.96), vec3(0.97, 0.99, 1.0), rand1(s2 + 6u));
            emitQuad(p, sideDir, flyDir, vec2(halfW, halfL), corner,
                     alpha * 0.94, 1.0, vec4(col, 14.0), vec4(0.95, 0.08, 0.0, shapeVar));
            return;
        }

        if (sub < 64) {
            // Small crisp landing ring where each drop hits water_y — NONE on sand!
            int k = sub - 40;
            int srcDrop = (k * activeDrops) / max(1, activeRings);
            uint s2 = hash1(uint(ev) * 199u + uint(srcDrop) * 971u + uint(sp.w * 60.0));
            float fanT = (float(srcDrop) + 0.5) / float(activeDrops) * 2.0 - 1.0;
            float fanAng = fanT * 1.85 + (rand1(s2 + 2u) - 0.5) * 0.28;
            vec2 dir2 = moveDir * cos(fanAng) + moveSide * sin(fanAng);
            float outSpd = (0.52 + 0.82 * rand1(s2 + 3u)) * mix(0.88, 1.30, runFactor);
            float upSpd = mix(1.70 + 1.15 * rand1(s2 + 4u), 2.05 + 1.35 * rand1(s2 + 4u), runFactor) * mix(0.82, 1.0, depthScale);
            float tLand = (2.0 * upSpd) / 9.8;
            float ringAge = age - tLand;
            float ringLife = 0.28;
            if (ringAge < 0.0 || ringAge > ringLife) { killVertex(); return; }
            float u = ringAge / ringLife;
            vec2 landXZ = sp.xz + dir2 * (0.04 + outSpd * tLand) + sv.xz * (0.12 * tLand);
            // Reject ring if landing spot is dry sand / above water surface!
            vec2 gsLand = groundSample(landXZ);
            if (!groundRejected(gsLand.y) && gsLand.x >= sp.y - 0.015) { killVertex(); return; }
            vec3 p = vec3(landXZ.x, sp.y + 0.018, landXZ.y);
            float rad = mix(0.025, 0.11, sqrt(u)) * mix(0.9, 1.15, runFactor);
            float alpha = smoothstep(0.0, 0.08, u) * pow(1.0 - u, 1.35);
            alpha *= smoothstep(0.35, 1.0, distance(p, eyeTime.xyz));
            vec3 col = vec3(0.92, 0.96, 0.98);
            emitQuad(p, vec3(1.0, 0.0, 0.0), vec3(0.0, 0.0, 1.0), vec2(rad), corner,
                     alpha * 0.78, 1.0, vec4(col, 13.0), vec4(0.95, 0.08, 0.0, u));
            return;
        }

        // sub 64..71: Small drips falling off the lifted foot
        int tk = sub - 64;
        uint s2 = hash1(uint(ev) * 521u + uint(tk) * 829u + uint(sp.w * 60.0));
        float delay = float(tk) * 0.032;
        float dage = age - delay;
        float dlife = 0.22 + 0.08 * rand1(s2 + 1u);
        if (dage < 0.0 || dage > dlife) { killVertex(); return; }
        float u = dage / dlife;
        float sideOff = (rand1(s2 + 2u) - 0.5) * 0.20;
        vec2 footXZ = sp.xz + moveDir * (0.20 * delay * (1.0 + runFactor)) + moveSide * sideOff;
        float startY = sp.y + 0.16 + 0.14 * rand1(s2 + 3u) * (1.0 + 0.35 * runFactor);
        vec3 vNow = vec3(-moveDir.x * 0.22, -9.8 * dage, -moveDir.y * 0.22);
        vec3 p = vec3(footXZ.x - moveDir.x * (0.22 * dage), startY - 4.9 * dage * dage, footXZ.y - moveDir.y * (0.22 * dage));
        if (p.y < sp.y) { killVertex(); return; }
        vec3 toCam = normalize(eyeTime.xyz - p);
        vec3 vProj = vNow - toCam * dot(vNow, toCam);
        vec3 flyDir = length(vProj) > 0.05 ? normalize(vProj) : vec3(0.0, -1.0, 0.0);
        vec3 sideDir = normalize(cross(toCam, flyDir));
        float alpha = smoothstep(0.0, 0.08, u) * (1.0 - smoothstep(0.75, 1.0, u));
        alpha *= smoothstep(0.35, 0.9, distance(p, eyeTime.xyz));
        float halfW = mix(0.0055, 0.010, rand1(s2 + 4u));
        float halfL = min(0.018, halfW * 1.4);
        vec3 col = mix(vec3(0.90, 0.95, 0.97), vec3(0.97, 0.99, 1.0), rand1(s2 + 5u));
        emitQuad(p, sideDir, flyDir, vec2(halfW, halfL), corner,
                 alpha * 0.88, 1.0, vec4(col, 14.0), vec4(0.95, 0.08, 0.0, 0.2 + 0.2 * rand1(s2 + 6u)));
        return;
    }

    rem -= splashSlots;

    // =========================================================================
    // 4. KICKED-UP GROUND BITS (24 events x 8 quads): grass, dust, sand, snow, mud
    // =========================================================================
    {
        int ev = rem / 8;
        int sub = rem % 8;
        if (ev >= 24) { killVertex(); return; }
        vec4 stp = stepPos[ev];
        vec4 std = stepDir[ev];
        float age = elapsedSince(now, stp.w);
        float speed = std.y;
        if (age < 0.0 || age > 0.75 || speed <= 0.1) { killVertex(); return; }
        if (float(sub) >= ceil(8.0 * min(amount, 1.0))) { killVertex(); return; }

        uint s2 = hash1(uint(ev) * 317u + uint(sub) * 613u + uint(stp.w * 60.0));
        float life = 0.42 + 0.26 * rand1(s2 + 1u);
        if (age > life) { killVertex(); return; }
        float u = age / life;
        int mat = int(std.w + 0.5); // 0=rock, 1=grass, 2=dirt, 3=sand, 4=mud, 5=snow, 6=leaves

        // Kick backward & slightly outward relative to player movement
        vec2 moveDir = length(std.xz) > 0.1 ? normalize(std.xz) : flow;
        vec2 perp = vec2(-moveDir.y, moveDir.x);
        float spread = (rand1(s2 + 2u) - 0.5) * 1.4;
        float backSpd = (0.5 + 0.9 * rand1(s2 + 3u)) * min(1.5, speed * 0.22);
        float upSpd = (0.9 + 1.1 * rand1(s2 + 4u)) * min(1.4, 0.7 + speed * 0.1);
        vec3 vel = vec3(-moveDir.x * backSpd + perp.x * spread, upSpd, -moveDir.y * backSpd + perp.y * spread);
        vec3 p = stp.xyz + vec3(perp.x * (rand1(s2 + 5u) - 0.5) * 0.35, 0.04, perp.y * (rand1(s2 + 5u) - 0.5) * 0.35)
                 + vel * age + vec3(0.0, -4.6 * age * age, 0.0);
        if (p.y < stp.y - 0.08) { killVertex(); return; }

        float alpha = smoothstep(0.0, 0.08, u) * (1.0 - smoothstep(0.5, 1.0, u));
        alpha *= smoothstep(0.5, 1.3, distance(p, eyeTime.xyz));

        if (mat == 1) {
            // Grass bits: tumbling green blades
            float yaw = age * 7.0 + rand1(s2 + 6u) * 6.283;
            vec3 ax = vec3(cos(yaw), 0.5 * sin(yaw * 1.2), sin(yaw));
            vec3 ac = normalize(cross(ax, vec3(0.0, 1.0, 0.0) + 0.15 * ax.zxy));
            vec3 col = mix(vec3(0.24, 0.44, 0.16), vec3(0.42, 0.56, 0.22), rand1(s2 + 7u));
            emitQuad(p, ax, ac, vec2(0.055, 0.018), corner, alpha * 0.85, 0.95, vec4(col, 15.0), vec4(0.8, 0.15, 0.0, rand1(s2 + 8u)));
        } else {
            vec3 r, up;
            billboardBasis(p, age * 2.0 + rand1(s2 + 6u) * 6.283, r, up);
            vec3 col = mat == 3 ? vec3(0.82, 0.76, 0.60) : // sand
                       mat == 4 ? vec3(0.32, 0.26, 0.19) : // mud
                       mat == 5 ? vec3(0.84, 0.89, 0.94) : // snow (scene-lit!)
                       mat == 6 ? vec3(0.58, 0.36, 0.18) : // leaf litter
                                  vec3(0.56, 0.49, 0.38);  // dirt/dust/rock
            float sz = (mat == 5 || mat == 2) ? mix(0.035, 0.075, rand1(s2 + 7u)) : mix(0.025, 0.052, rand1(s2 + 7u));
            emitQuad(p, r, up, vec2(sz), corner, alpha * (mat == 2 ? 0.52 : 0.68), 0.95, vec4(col, 16.0), vec4(0.8, 0.2, 0.0, rand1(s2 + 8u)));
        }
    }
}
