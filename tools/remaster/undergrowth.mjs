// Make small plants and rounded leafy bushes from the same leaf sheet and mesh writer as the trees.
import { dirname, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import { mkdirSync, writeFileSync } from 'node:fs'
const here = dirname(fileURLToPath(import.meta.url))
const folder = process.argv[2]
const output = process.argv[3] ?? resolve(here, '../../runtime/remaster/painted/trees')
// A clean checkout has no tree authoring tools. These plants only need
// the single-level CVM1 layout. Keep the optional shared writer for artists.
function writePlant(dir, name, [{v, f}]) {
    const indices = f.flat()
    const bytes = Buffer.alloc(32 + v.length * 64 + indices.length * 2)
    bytes.write('CVM1')
    const header = [1, 64, 0, v.length, ...f.map(list => list.length)]
    header.forEach((x, i) => bytes.writeUInt32LE(x, 4 + 4*i))
    v.forEach((row, i) => {
        if (row.length !== 16 || !row.every(Number.isFinite)) throw Error(name)
        row.forEach((x, j) => bytes.writeFloatLE(x, 32 + 64*i + 4*j))
    })
    indices.forEach((x, i) => bytes.writeUInt16LE(x, 32 + v.length*64 + 2*i))
    writeFileSync(resolve(dir, name + '.cvm'), bytes)
}
const { model, write } = folder ? await import(pathToFileURL(resolve(folder, 'cvm.mjs')))
    : { model: () => ({v: [], f: [[], [], []], sprays: 0}), write: writePlant }
mkdirSync(output, { recursive: true })

// Each frond has its own curved spine and a crease down the middle.
// The center leaves stand up while the oldest leaves hang over the edge.
function plant(cell, kind, count, width, spread, height, arch, seed) {
    const m = model()
    function random() {
        seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0
        return seed / 4294967296
    }
    const blade = cell < 0
    for (let i = 0; i < count; i++) {
        const age = Math.sqrt((i + random()) / count)
        const yaw = i * 2.39996 + random() * .48
        const x = Math.cos(yaw), z = Math.sin(yaw)
        const radius = spread * age * (.78 + .34 * random())
        const h = height * (1 - .54 * age * age) * (.92 + .2 * random())
        const w = width * (.79 + .42 * random())
        const tilt = random() - .5, own = random()
        const sections = blade ? 2 : 4
        const cols = blade ? 2 : 3
        const base = m.v.length
        for (let j = 0; j <= sections; j++) {
            const t = j / sections
            // Let older fronds drape out from the root, following the
            // local ground plane. Keep the original height and reach.
            const a = blade ? 0 : Math.max(0, Math.min(1, (age - .52) / .39))
            const old = a*a*(3-2*a)
            const r = radius * ((.12 + .88*t*t)*(1-old) + (.047+.953*t)*old)
            const flat = .055*t + .12*4*t*(1-t)
            const standing = h*t + arch*age*4*t*(1-t)
            const up = standing*(1-old) + flat*old - (blade ? .045 : .061)*(1-t)
            for (let k = 0; k < cols; k++) {
                const u = k / (cols - 1)
                const side = (u - .5) * w * (blade ? [ .55, 1, .02 ][j] : 1)
                const edge = blade ? 1 : (1-.62*old)*Math.min(1,t*4)
                const y = up + (side*tilt + Math.abs(side)*.27)*edge
                // Blades are tapered geometry. Sample inside the pointed leaf.
                const uv = blade ? [5/6, (.28*t+2.34)/3]
                    : [(cell%3 + .003 + .994*u)/3, (Math.floor(cell/3) + .003 + .994*t)/3]
                // A broad base receives skylight even on the downhill side.
                const lift = .86 - age*.64 + (blade ? 0 : age*(.76*old + .56*(1-t)))
                const n = Math.hypot(1, lift)
                m.v.push([x*r-z*side, y, z*r+x*side, 0,0,0, ...uv, t, kind,
                          x/n, lift/n, z/n, blade ? .5 : -.5, own, 2])
                if (j && k) {
                    const b = base + j * cols + k
                    m.f[2].push(b-cols-1,b-1,b, b-cols-1,b,b-cols)
                }
            }
        }
        m.sprays++
    }
    if (blade) {
        // A few bent flowering stems rise separately above the tuft.
        for (let i=0; i<5; i++) {
            const a=2.4*i+random()*.45, c=Math.cos(a), z=Math.sin(a)
            const top=.60+.055*random(), lean=.08+.17*random()
            const start=m.v.length, own=random()
            const levels=[-.04,.32,top-.115,top-.062,top-.018,top]
            for (let j=0; j<levels.length; j++) {
                const y=levels[j], r=lean*(y/top)**2
                const width=[.005,.004,.003,.014,.009,.001][j]
                for (const side of [-width,width])
                    m.v.push([c*r-z*side,y,z*r+c*side,0,0,0,5/6,.81,y/top,0,
                              c*.65,.76,z*.65,j>=3?2:.5,own,2])
                if (j) {
                    const b=start+j*2
                    m.f[2].push(b-2,b,b+1,b-2,b+1,b-1)
                }
            }
            m.sprays++
        }
    }
    return m
}
write(output, 'bracken', [plant(3, 7, 9, .27, .61, .49, .245, 254)])
write(output, 'dock', [plant(8, 1, 13, .214, .46, .46, .18, 876)])
write(output, 'sedge', [plant(-1, 7, 25, .052, .35, .61, .115, 176)])


// Three to five off-center stems carry fans of leaves at staggered heights.
// Leave the spaces between the fans open all the way through the bush.
function brier(variant) {
    const m = model()
    let seed = 1317 + 421 * variant
    function rand() {
        seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0
        return seed / 4294967296
    }
    const heights = [[.52,.24,.37], [.37,.56,.28,.15], [.57,.18,.41,.28,.14]][variant]
    heights.forEach((h, lobe) => {
        const angle = lobe * 2.4 + rand() * .6
        const radius = (.62 - h) * 1.03 + .08
        const x = Math.cos(angle)*radius, z = Math.sin(angle)*radius
        const base = m.v.length
        for (let j = 0; j <= 2; j++) {
            const t = j * .5
            for (let i = 0; i < 4; i++) {
                const c = Math.cos(i*Math.PI/2), s = Math.sin(i*Math.PI/2)
                const r = .026 - .018*t
                m.v.push([x*(.18+t*t*.82)+r*c, h*t-.08*(1-t), z*t+r*s,
                          0,0,0, i*.03,t*h,0,7, c,0,s, 0,0,0])
                if (j) {
                    const a = base + j*4+i, b=base+j*4+(i+1)%4
                    m.f[0].push(a-4,b-4,b, a-4,b,a)
                }
            }
        }
        const fans = 16 - variant*2
        for (let i=0; i<fans; i++) {
            const a = i*2.4 + angle + rand()*.34
            const c=Math.cos(a), s=Math.sin(a)
            const elevation = .29 - .54*i/fans + rand()*.08
            const reach = .24 + .15*rand()
            const w = .25 + .15*rand()
            const y = h - .10*rand()
            const pivot = [x,y,z]
            const start = m.v.length
            const own = rand(), cell = i%3===0 ? 7 : 1
            const lift = elevation*2.7
            const len = Math.hypot(1,lift)
            for (let j=0; j<=2; j++) {
                const t=j*.5
                for (let k=0; k<3; k++) {
                    const side = (k-1)*w*.5
                    const up = t*elevation + .105*(1-Math.abs(j-1)) - .29*Math.abs(side)
                    m.v.push([x+c*t*reach-s*side, y+up, z+s*t*reach+c*side, ...pivot,
                              (cell%3+.005+.495*k)/3, (Math.floor(cell/3)+.005+.99*t)/3,
                              t,7,c/len,lift/len,s/len,.5,own,2])
                    if (j && k) {
                        const b=start+3*j+k
                        m.f[2].push(b-4,b-1,b,b-4,b,b-3)
                    }
                }
            }
            m.sprays++
        }
    })
    const scale = 1/Math.max(...m.v.map(v=>v[1]))
    for (const v of m.v) for (let i=0; i<6; i++) v[i]*=scale
    return m
}
for (let variant=0; variant<3; variant++) write(output, 'brier_'+variant, [brier(variant)])

// Multi-dome painterly rounded leafy bushes (role 2 cards, kind 3).
// Seeded broadleaf sprays in the extended right column of the shared atlas.
function bushLush(variant) {
    const m = model()
    let seed = 4817 + 733 * variant
    function rand() {
        seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0
        return seed / 4294967296
    }
    const nrm = (x, y, z) => {
        const l = Math.hypot(x, y, z) || 1
        return [x / l, y / l, z / l]
    }
    const cross = (a, b) => [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
    // [cx, cz, cy, rx, ry, innerCards, outerCards]
    const specs = [
        // 0: Broad 3-dome rounded meadow / boulder bush
        [[0.00, 0.00, 0.42, 0.52, 0.46, 20, 36],
         [0.38, 0.14, 0.30, 0.38, 0.34,  10, 20],
         [-0.36, -0.18, 0.27, 0.36, 0.30, 10, 20]],
        // 1: Taller billowing 4-dome trunk / forest-edge bush
        [[0.04, -0.02, 0.48, 0.46, 0.50, 20, 36],
         [-0.34, 0.16, 0.33, 0.35, 0.35,  9, 18],
         [0.33, 0.20, 0.28, 0.33, 0.30,   8, 16],
         [0.05, -0.35, 0.24, 0.32, 0.26,  7, 14]],
        // 2: Low wide 3-dome cushion / companion shrub
        [[0.00, 0.00, 0.34, 0.58, 0.38, 18, 34],
         [-0.42, 0.12, 0.24, 0.40, 0.27,  9, 18],
         [0.40, -0.16, 0.22, 0.38, 0.25,  9, 18]],
    ][variant]

    const lobeNorms = []
    specs.forEach(([cx, cz, cy, rx, ry, innerN, outerN], li) => {
        const avgR = 0.5 * (rx + ry)
        for (const [layer, count] of [[0, innerN], [1, outerN]]) {
            for (let i = 0; i < count; i++) {
                const frac = (i + 0.5) / count
                // Golden-angle hemisphere from base skirt up to rounded crown apex.
                const elev = layer === 0
                    ? -0.12 + 1.04 * frac
                    : -0.22 + 1.19 * frac
                const clampedY = Math.max(-0.35, Math.min(0.985, elev))
                const ring = Math.sqrt(Math.max(0.02, 1 - clampedY * clampedY))
                const az = i * 2.3999632 + li * 1.9 + layer * 1.1 + (rand() - 0.5) * 0.42
                const dir = [Math.cos(az) * ring, clampedY, Math.sin(az) * ring]
                const radScale = layer === 0
                    ? 0.66 + 0.14 * rand()
                    : 0.90 + 0.14 * rand()

                let px = cx + dir[0] * rx * radScale
                let py = cy + dir[1] * ry * radScale
                let pz = cz + dir[2] * rx * radScale
                const skirt = layer === 1 && elev < 0.08
                if (py < 0.06) py = 0.06

                // Outward normal on this sub-lobe ellipsoid.
                const ln = nrm((px - cx) / rx, (py - cy) / ry, (pz - cz) / rx)
                // Build tangent frame around the dome normal, with organic pitch/roll.
                const refUp = Math.abs(ln[1]) > 0.92 ? [1, 0, 0] : [0, 1, 0]
                const t0 = nrm(...cross(refUp, ln))
                const b0 = cross(ln, t0)
                const roll = (rand() - 0.5) * (skirt ? 0.35 : 1.15)
                const cr = Math.cos(roll), sr = Math.sin(roll)
                let side = [t0[0]*cr + b0[0]*sr, t0[1]*cr + b0[1]*sr, t0[2]*cr + b0[2]*sr]
                let upv = [-t0[0]*sr + b0[0]*cr, -t0[1]*sr + b0[1]*cr, -t0[2]*sr + b0[2]*cr]

                // Pitch cards slightly outward from tangent so silhouettes stay leafy.
                const pitch = skirt ? 0.28 : (layer === 0 ? 0.52 : 0.30) + 0.22 * rand()
                const cp = Math.cos(pitch), sp = Math.sin(pitch)
                upv = nrm(upv[0]*cp + ln[0]*sp, upv[1]*cp + ln[1]*sp, upv[2]*cp + ln[2]*sp)
                side = nrm(...cross(upv, ln))

                const sizeScale = (layer === 0 ? 1.12 : 0.96) * (0.86 + 0.28 * rand())
                const halfW = avgR * 0.37 * sizeScale
                const halfH = avgR * 0.39 * sizeScale

                // Match remaster_treegen_leaves.c cells 0, 1 and 2.
                const col = 3, row = layer && i % 4 === 0 ? 2 : (i + li) % 2
                const own = rand()
                const flipU = rand() < 0.5
                const start = m.v.length

                // 4 corners -> 2 triangles per card.
                for (let j = 0; j < 2; j++) {
                    for (let k = 0; k < 2; k++) {
                        const su = (k * 2 - 1) * halfW
                        const sv = skirt ? j * (halfH * 1.85) : (j * 2 - 1) * halfH
                        let vx = px + side[0] * su + upv[0] * sv
                        let vy = (skirt ? 0 : py) + side[1] * su + upv[1] * sv
                        let vz = pz + side[2] * su + upv[2] * sv
                        if (vy < 0.045) vy = 0
                        if (skirt && j === 0 && i % 2) vy = -0.08
                        const u = (col + 0.015 + 0.97 * (flipU ? 1 - k : k)) / 3
                        const v = (row + 0.015 + 0.97 * j) / 3
                        const vn = nrm((vx - cx) / rx, (vy - cy) / ry, (vz - cz) / rx)
                        lobeNorms.push(vn)
                        m.v.push([vx, vy, vz, px, Math.max(0, py), pz, u, v, j, 3,
                                  vn[0], vn[1], vn[2], .78 + .22*own, own, 2])
                    }
                }
                m.f[2].push(start, start + 1, start + 3, start, start + 3, start + 2)
                m.sprays++
            }
        }
    })

    // Normalize height to [0, 1] with y == 0 pinned base, and compute smooth dome normals.
    const maxY = Math.max(...m.v.map(v => v[1]))
    const scale = 1 / maxY
    let maxR = 0
    for (const v of m.v) {
        for (let i = 0; i < 6; i++) v[i] *= scale
        if (v[1] < 0) v[1] = -.08

        maxR = Math.max(maxR, Math.hypot(v[0], v[2]))
    }
    const rRef = Math.max(0.45, maxR * 0.88)
    for (let i = 0; i < m.v.length; i++) {
        const v = m.v[i]
        const ln = lobeNorms[i]
        // Overall rounded dome normal: soft shaded belly near y=0, skyward crown on top.
        const bn = nrm(v[0] / rRef, (v[1] - 0.18) / 0.82, v[2] / rRef)
        const ny = Math.max(-0.35, 0.68 * bn[1] + 0.32 * ln[1])
        const dn = nrm(0.68 * bn[0] + 0.32 * ln[0], ny, 0.68 * bn[2] + 0.32 * ln[2])
        v[10] = dn[0]
        v[11] = dn[1]
        v[12] = dn[2]
        // Pin wind tip = 0 at y == 0 base; ramp smoothly toward outer upper leaves.
        v[8] = Math.max(0, v[1])
    }
    return m
}
for (let variant = 0; variant < 3; variant++) write(output, 'bush_lush_' + variant, [bushLush(variant)])
