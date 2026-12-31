#!/bin/sh
# Writes the presets of the FogBank node as a header for the programs that make pictures of them: presets.sh <file>
sed -n '/^struct NoisePreset/,/^const int kFogPresetCount/p' "$(dirname "$0")/../../Engine/Solv3D/Solv3DFogBank.cpp" > "$1"
cat >> "$1" <<'X'
static Solv3D::Fog fogOf(const FogPreset& p, double t)
{
    using namespace Solv3D;
    const auto noise = [t](const NoisePreset& q) { SolvDeep::Noise n; n.look = q.look; n.coverage = q.coverage; n.softness = q.softness; n.evolution = q.evolve * t; for (int i = 0; i < 3; ++i) { n.size[i] = q.size[i]; n.offset[i] = q.wind[i] * t; } return n; };
    Fog f; f.shape = p.shape; f.density = p.density; f.most = p.most; f.from = p.from; f.to = p.to; f.in = p.in; f.out = p.out; f.fade = p.fade; for (int i = 0; i < 6; ++i) f.feather[i] = p.sides[i / 2][i % 2];
    f.nearColor = Vec3(p.nearColor[0], p.nearColor[1], p.nearColor[2]); f.farColor = Vec3(p.farColor[0], p.farColor[1], p.farColor[2]); f.colorTo = p.colorTo; f.tear = p.tear.amount; f.tearNoise = noise(p.tear);
    for (int i = 0; i < 3; ++i) { f.layer[i].amount = p.noise[i].amount; f.layer[i].noise = noise(p.noise[i]); }
    return f;
}
static Solv3D::Mat4 fogPlace(const FogPreset& p) { using namespace Solv3D; return p.shape == 2 ? Mat4() : Mat4::translate( Vec3(0, p.size[1] * .5, 0) ) * Mat4::scale( Vec3(p.size[0], p.size[1], p.size[2]) ); }
X
