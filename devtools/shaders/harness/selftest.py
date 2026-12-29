"""Self-test of f4shadertest.exe. Run: python devtools\\shaders\\harness\\selftest.py [--adapters NVIDIA,WARP] [--exe <path>]

--exe tests another build (its selftest folder is created next to it); build one with build.ps1 -OutDir <folder>.

Writes small HLSL shaders into .local\\shaders\\harness\\selftest\\, compiles each with fxc (SM5 DXBC) and
dxc (SM6 DXIL), generates a case file, runs the harness on each adapter and checks the results.
Exit code 0 when every check passes on every adapter."""
import os, struct, subprocess, sys, random

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
OUT = os.path.join(ROOT, '.local', 'shaders', 'harness')
EXE = os.path.join(OUT, 'f4shadertest.exe')
if '--exe' in sys.argv:
    EXE = os.path.abspath(sys.argv[sys.argv.index('--exe') + 1]); OUT = os.path.dirname(EXE)
WORK = os.path.join(OUT, 'selftest')
sys.path.insert(0, os.path.dirname(HERE))
from sdk import sdk_tool  # noqa: E402
FXC, DXC = sdk_tool('fxc.exe'), sdk_tool('dxc.exe')

SHADERS = {
'feeder.hlsl': '''
struct VI { float4 pos : POSITION; float4 uv : TEXCOORD0; float4 col : COLOR0; };
struct VO { float4 pos : SV_Position; float4 uv : TEXCOORD0; float4 col : COLOR0; };
VO main(VI i) { VO o; o.pos = i.pos; o.uv = i.uv; o.col = i.col; return o; }
''',
'ps_main.hlsl': '''
#ifndef K
#define K 1.0
#endif
cbuffer C : register(b0) { float4 tint; float4 misc; };
Texture2D tex : register(t0);
Texture2D<float> shadow : register(t1);
SamplerState smp : register(s0);
SamplerComparisonState cmp : register(s1);
struct VO { float4 pos : SV_Position; float4 uv : TEXCOORD0; float4 col : COLOR0; };
struct PO { float4 c0 : SV_Target0; uint4 c1 : SV_Target1; float d : SV_Depth; };
PO main(VO i) {
    float4 t = tex.Sample(smp, i.uv.xy * 2.0);
    float sh = shadow.SampleCmpLevelZero(cmp, i.uv.xy, i.uv.z);
    if (i.col.x > misc.x) discard;
    PO o;
    o.c0 = t * tint * K + sh * i.col;
    o.c1 = uint4(i.pos.xy, t.x * 255.0, sh * 100.0);
    o.d = i.uv.w * 0.5 + 0.25;
    return o;
}
''',
# one resource kind per pixel row of rt0, so the dump shows that every kind delivers data
'ps_kinds.hlsl': '''
Texture1D t1 : register(t0); Texture1DArray t1a : register(t1); Texture2DArray t2a : register(t2); Texture3D t3 : register(t3);
TextureCube tc : register(t4); TextureCubeArray tca : register(t5); Buffer<float4> buf : register(t6);
ByteAddressBuffer raw : register(t7);
struct S { float4 a; uint b; float3 c; };
StructuredBuffer<S> sb : register(t8);
Texture2D<uint4> tu : register(t9); Texture2DMS<float4> tms : register(t10); Texture2D<int4> ti : register(t11);
Texture2D tun : register(t12); Texture2D<uint> tu1 : register(t13); Texture2D<float> tf1 : register(t14); Texture2D t2 : register(t15);
SamplerState smp : register(s0);
struct VO { float4 pos : SV_Position; float4 uv : TEXCOORD0; float4 col : COLOR0; };
struct PO { float4 c0 : SV_Target0; uint4 c1 : SV_Target1; int4 c3 : SV_Target3; };
PO main(VO i) {
    int2 p = int2(i.pos.xy); float2 uv = i.uv.xy; float3 dir = normalize(float3(uv * 2 - 1, 0.7));
    float4 r = 0;
    switch (p.y) {
    case 0: r = t1.SampleLevel(smp, uv.x, 1.5); break;
    case 1: r = t1a.SampleLevel(smp, float2(uv.x, p.x & 3), 0.5); break;
    case 2: r = t2a.SampleLevel(smp, float3(uv, p.x & 3), 1.5); break;
    case 3: r = t3.SampleLevel(smp, float3(uv, uv.x), 0.5); break;
    case 4: r = tc.SampleLevel(smp, dir, 0.5); break;
    case 5: r = tca.SampleLevel(smp, float4(dir, p.x & 1), 0.5); break;
    case 6: r = buf.Load(p.x * 4 + 1); break;
    case 7: r = asfloat(raw.Load4(p.x * 16)); break;
    case 8: r = sb[p.x].a * float4(sb[p.x].c, 1); break;
    case 9: r = tu.Load(int3(p, 0)); break;
    case 10: r = tms.Load(p, 0); break;
    case 11: r = ti.Load(int3(p, 0)); break;
    case 12: r = tun.SampleLevel(smp, uv, 0); break;
    case 13: r = tu1.Load(int3(p, 0)); break;
    case 14: r = tf1.SampleLevel(smp, uv, 2.0); break;
    default: r = t2.SampleLevel(smp, uv, 3.5); break;
    }
    PO o; o.c0 = r; o.c1 = tu.Load(int3(p, 1)) + sb[p.x].b; o.c3 = ti.Load(int3(p, 0)) * 3;
    return o;
}
''',
'vs_main.hlsl': '''
#ifndef K
#define K 1.0
#endif
cbuffer C : register(b0) { float4 scale; };
struct VI { float4 p : POSITION; uint4 k : BLENDINDICES; uint vid : SV_VertexID; uint iid : SV_InstanceID; };
struct VO { float4 pos : SV_Position; float4 a : TEXCOORD0; uint4 b : TEXCOORD1; float2 c : TEXCOORD2; };
VO main(VI i) {
    VO o;
    o.pos = i.p * scale * K + float4(i.vid, i.iid, 0, 0);
    o.a = sin(i.p.yxwz * 3.0) + i.k;
    o.b = i.k * 3 + uint4(i.vid, i.iid, i.vid ^ i.k.x, 7);
    o.c = float2(dot(i.p, scale), i.vid * 0.5);
    return o;
}
''',
'vs_noia.hlsl': '''
struct VO { float4 pos : SV_Position; uint id : TEXCOORD0; };
VO main(uint vid : SV_VertexID) { VO o; o.pos = float4(vid * 0.25, cos(vid * 1.0), vid, 1); o.id = vid * 7 + 1; return o; }
''',
'cs_main.hlsl': '''
#ifndef K
#define K 1.0
#endif
cbuffer C : register(b0) { float4 k; uint4 n; };
Texture2D<float4> src : register(t0);
RWTexture2D<float4> dst : register(u0);
struct S { float4 v; uint id; float3 w; };
RWStructuredBuffer<S> sb : register(u1);
RWByteAddressBuffer raw : register(u2);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    float4 t = src.Load(int3(id.xy, 0));
    uint i = id.y * 16 + id.x;
    dst[id.xy] = t * k * K + float4(id.xy, 0, 1) * 0.01;
    S s = sb[i]; s.v = s.v + t.zyxw * k.x * K; s.id = s.id * n.x + i; s.w = t.xyz; sb[i] = s;
    raw.Store(i * 4, raw.Load(i * 4) ^ (i * n.y));
}
''',
# never finishes in practical time; used only on WARP to test the fence timeout (on a GPU it would cause a TDR)
'cs_hang.hlsl': '''
cbuffer C : register(b0) { uint4 n; };
RWBuffer<uint> u : register(u0);
[numthreads(1, 1, 1)]
void main() { uint x = 1; for (uint i = 0; i < n.x; ++i) { for (uint j = 0; j < n.x; ++j) x = x * 1664525 + 1013904223 + u[j & 3]; } u[0] = x; }
''',
# hull + domain shader pair; TF scales the tessellation factors (different vertex count), K the domain shader's results
'tess.hlsl': '''
#ifndef K
#define K 1.0
#endif
#ifndef TF
#define TF 1.0
#endif
cbuffer C : register(b0) { float4 tf; float4 k; };
Texture2D tex : register(t0);
SamplerState smp : register(s0);
struct CP { float4 pos : POSITION; float4 uv : TEXCOORD0; };
struct PC { float edges[3] : SV_TessFactor; float inside : SV_InsideTessFactor; float bias : PSIZE0; };
struct DO { float4 pos : SV_Position; float4 uv : TEXCOORD0; float3 n : TEXCOORD1; };
CP vs_main(CP i) { return i; }
PC pcf(InputPatch<CP, 3> p, uint pid : SV_PrimitiveID) {
    PC o; o.edges[0] = tf.x * TF; o.edges[1] = tf.y * TF; o.edges[2] = tf.z * TF; o.inside = tf.w * TF + pid; o.bias = p[0].uv.z + pid;
    return o;
}
[domain("tri")] [partitioning("fractional_odd")] [outputtopology("triangle_cw")] [outputcontrolpoints(3)] [patchconstantfunc("pcf")] [maxtessfactor(16.0)]
CP hs_main(InputPatch<CP, 3> p, uint i : SV_OutputControlPointID) { CP o; o.pos = p[i].pos * k.x; o.uv = p[i].uv; return o; }
[domain("tri")]
DO ds_main(PC pc, float3 b : SV_DomainLocation, const OutputPatch<CP, 3> p) {
    DO o;
    float4 pos = b.x * p[0].pos + b.y * p[1].pos + b.z * p[2].pos;
    float4 uv = b.x * p[0].uv + b.y * p[1].uv + b.z * p[2].uv;
    float h = tex.SampleLevel(smp, uv.xy, 0).x;
    pos.z += h * k.y;
    o.pos = pos; o.uv = uv * K + pc.bias; o.n = float3(b.xy, h);
    return o;
}
float4 ps_main(DO i) : SV_Target { return float4(i.pos.z, i.uv.xy, i.n.z); }
''',
'cs_kinds.hlsl': '''
cbuffer C : register(b0) { float4 k; uint4 n; };
RWBuffer<float4> u0 : register(u0); RWTexture1D<float4> u1 : register(u1); RWTexture2DArray<uint4> u2 : register(u2);
RWTexture3D<float> u3 : register(u3); RWTexture2D<unorm float4> u4 : register(u4); RWBuffer<int> u5 : register(u5);
RWTexture2D<uint> u6 : register(u6);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint i = id.y * 16 + id.x;
    if (i < 64) u0[i] = float4(id.xy, i, 1) * k.x;
    if (id.y == 0) u1[id.x] = float4(id.x, 2, 3, 4) * k.y;
    u2[uint3(id.xy, i & 3)] = uint4(id.xy, i, n.x);
    if (id.x < 8 && id.y < 8) for (uint z = 0; z < 8; ++z) u3[uint3(id.xy, z)] = u3[uint3(id.xy, z)] + z * k.x + 1;
    u4[id.xy] = float4(id.xy / 15.0, 0.5, 1);
    if (i < 100) u5[i] = u5[i] * 2 - int(i) - 1000;
    u6[id.xy] = u6[id.xy] + i * n.x + 1;
}
''',
}

def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit('FAILED: %s\n%s\n%s' % (' '.join(cmd), r.stdout, r.stderr))
    return r

def compile_all():
    os.makedirs(WORK, exist_ok=True)
    for name, text in SHADERS.items():
        with open(os.path.join(WORK, name), 'w') as f:
            f.write(text)
    built = {}
    def both(src, stage, tag, defs=(), entry='main'):
        s = os.path.join(WORK, src)
        fo = os.path.join(WORK, tag + '.fxc.dxbc'); do = os.path.join(WORK, tag + '.dxc.dxil')
        run([FXC, '/nologo', '/T', stage + '_5_0', '/E', entry, '/Fo', fo] + ['/D' + d for d in defs] + [s])
        run([DXC, '-nologo', '-T', stage + '_6_0', '-E', entry, '-Fo', do] + ['-D' + d for d in defs] + [s])
        built[tag] = (fo, do)
    both('tess.hlsl', 'vs', 'tess_vs', entry='vs_main'); both('tess.hlsl', 'ps', 'tess_ps', entry='ps_main')
    both('tess.hlsl', 'hs', 'tess_hs', entry='hs_main'); both('tess.hlsl', 'hs', 'tess_hs_tf', ['TF=1.5'], entry='hs_main')
    both('tess.hlsl', 'ds', 'tess_ds', entry='ds_main'); both('tess.hlsl', 'ds', 'tess_ds_k', ['K=1.01'], entry='ds_main')
    both('feeder.hlsl', 'vs', 'feeder')
    both('ps_main.hlsl', 'ps', 'ps_main'); both('ps_main.hlsl', 'ps', 'ps_main_k', ['K=1.01'])
    both('ps_kinds.hlsl', 'ps', 'ps_kinds')
    both('vs_main.hlsl', 'vs', 'vs_main'); both('vs_main.hlsl', 'vs', 'vs_main_k', ['K=1.01'])
    both('vs_noia.hlsl', 'vs', 'vs_noia')
    both('cs_main.hlsl', 'cs', 'cs_main'); both('cs_main.hlsl', 'cs', 'cs_main_k', ['K=1.01'])
    both('cs_kinds.hlsl', 'cs', 'cs_kinds'); both('cs_hang.hlsl', 'cs', 'cs_hang')
    rnd = random.Random(1234)
    garbage = os.path.join(WORK, 'garbage.bin')
    with open(garbage, 'wb') as f: f.write(bytes(rnd.randrange(256) for _ in range(700)))
    corrupt = os.path.join(WORK, 'corrupt.dxbc')
    data = bytearray(open(built['ps_main'][0], 'rb').read()); data[len(data) // 2] ^= 0x5A
    with open(corrupt, 'wb') as f: f.write(data)
    built['garbage'] = garbage; built['corrupt'] = corrupt
    return built

def fhex(*v): return struct.pack('<%df' % len(v), *v).hex()

def quad():
    out = b''
    for x, y in [(-1, -1), (-1, 1), (1, -1), (1, -1), (-1, 1), (1, 1)]:
        u, v = x * .5 + .5, .5 - y * .5
        out += struct.pack('<12f', x, y, 0.5, 1, u, v, 0.5, u, u, v, 0.3, 1)
    return out.hex()

def write_cases(b):
    L = []
    feeder = b['feeder'][0]
    def ps_common():
        return ['stage ps', 'feeder ' + feeder, 'feeder ' + b['feeder'][1], 'ia POSITION 0 float', 'ia TEXCOORD 0 float', 'ia COLOR 0 float', 'vertices 6 ' + quad()]
    ps_res = ['target 0 float', 'target 1 uint', 'depth 1', 'size 16 16', 'cb 0 ' + fhex(1, .8, .6, 1, .75, 0, 0, 0),
              'tex 0 2d float 11', 'tex 1 2d depth 12', 'smp 0 linear', 'smp 1 cmp', 'end']
    L += ['case ps_match'] + ps_common() + ['variant fxc ' + b['ps_main'][0], 'variant dxc ' + b['ps_main'][1]] + ps_res
    L += ['case ps_diff'] + ps_common() + ['variant fxc ' + b['ps_main'][0], 'variant fxc_k ' + b['ps_main_k'][0], 'variant dxc_k ' + b['ps_main_k'][1]] + ps_res
    L += ['case ps_kinds'] + ps_common() + ['variant fxc ' + b['ps_kinds'][0], 'variant dxc ' + b['ps_kinds'][1],
          'target 0 float', 'target 1 uint', 'target 3 sint', 'size 16 16',
          'tex 0 1d float 1', 'tex 1 1darray float 2', 'tex 2 2darray float 3', 'tex 3 3d float 4', 'tex 4 cube float 5', 'tex 5 cubearray float 6',
          'tex 6 buffer float 7', 'rawbuf 7 256 8', 'structbuf 8 32 16 9', 'tex 9 2d uint 10', 'tex 10 2dms float 11', 'tex 11 2d sint 12',
          'tex 12 2d unorm 13', 'tex 13 2d uint1 14', 'tex 14 2d float1 15', 'tex 15 2d float 16', 'smp 0 linear', 'end']
    verts = b''
    for i in range(8):
        verts += struct.pack('<4f4I', i * .25 - 1, i * .5, .1 * i, 1, i, i * 2, 100 + i, 3)
    vs = ['stage vs', 'ia POSITION 0 float', 'ia BLENDINDICES 0 uint', 'vertices 8 ' + verts.hex(), 'instances 2',
          'so SV_Position 0 0 4 float', 'so TEXCOORD 0 1 3 float', 'so TEXCOORD 1 0 4 uint', 'so TEXCOORD 2 0 2 float', 'cb 0 ' + fhex(2, 3, 4, 1), 'end']
    L += ['case vs_so', 'variant fxc ' + b['vs_main'][0], 'variant dxc ' + b['vs_main'][1], 'variant fxc_k ' + b['vs_main_k'][0], 'variant dxc_k ' + b['vs_main_k'][1]] + vs
    L += ['case vs_noia', 'stage vs', 'variant fxc ' + b['vs_noia'][0], 'variant dxc ' + b['vs_noia'][1], 'vertices 5',
          'so SV_Position 0 0 4 float', 'so TEXCOORD 0 0 1 uint', 'end']
    cs = ['stage cs', 'dispatch 2 2 1', 'cb 0 ' + fhex(1.5, .5, 2, 1) + struct.pack('<4I', 3, 5, 0, 0).hex(), 'tex 0 2d float 21',
          'uav 0 2d float 0 0 31', 'uav 1 struct float 32 256 32', 'uav 2 raw uint 0 1024 33', 'end']
    L += ['case cs_uav', 'variant fxc ' + b['cs_main'][0], 'variant dxc ' + b['cs_main'][1], 'variant fxc_k ' + b['cs_main_k'][0], 'variant dxc_k ' + b['cs_main_k'][1]] + cs
    L += ['case cs_kinds', 'stage cs', 'variant fxc ' + b['cs_kinds'][0], 'variant dxc ' + b['cs_kinds'][1], 'dispatch 2 2 1',
          'cb 0 ' + fhex(1.5, .5, 2, 1) + struct.pack('<4I', 3, 5, 0, 0).hex(),
          'uav 0 buffer float 0 64 41', 'uav 1 1d float 0 0 42', 'uav 2 2darray uint 0 0 43', 'uav 3 3d float1 0 0 44', 'uav 4 2d unorm 0 0 45',
          'uav 5 buffer sint1 0 100 46', 'uav 6 2d uint1 0 0 47', 'end']
    # tessellation: two triangle patches through feeder VS -> hull -> domain shader, stream output (+ raster)
    tv = b''
    for x, y, u, v in [(-1, -1, 0, 1), (-1, 1, 0, 0), (1, -1, 1, 1), (1, -1, 1, 1), (-1, 1, 0, 0), (1, 1, 1, 0)]:
        tv += struct.pack('<8f', x, y, 0.4, 1, u, v, 0.25, 2)
    def tess(extra=()):
        return ['stage tess', 'feeder ' + b['tess_vs'][0], 'feeder ' + b['tess_vs'][1], 'ia POSITION 0 float', 'ia TEXCOORD 0 float',
                'vertices 6 ' + tv.hex(), 'controlpoints 3', 'topology triangle', 'so SV_Position 0 0 4 float', 'so TEXCOORD 0 0 4 float',
                'so TEXCOORD 1 0 3 float', 'cb 0 ' + fhex(3, 4.5, 2, 3.5, 1, .2, 0, 0), 'tex 0 2d float 51', 'smp 0 linear'] + list(extra) + ['end']
    def pair(name, hs, ds, i): return 'variant %s %s | %s' % (name, b[hs][i], b[ds][i])
    rast = ['raster 32 32', 'pixel ' + b['tess_ps'][0], 'pixel ' + b['tess_ps'][1]]
    L += ['case tess_match', pair('fxc', 'tess_hs', 'tess_ds', 0), pair('dxc', 'tess_hs', 'tess_ds', 1)] + tess(rast)
    L += ['case tess_diff', pair('fxc', 'tess_hs', 'tess_ds', 0), pair('fxc_k', 'tess_hs', 'tess_ds_k', 0), pair('dxc_k', 'tess_hs', 'tess_ds_k', 1)] + tess()
    L += ['case tess_count', pair('fxc', 'tess_hs', 'tess_ds', 0), pair('dxc_tf', 'tess_hs_tf', 'tess_ds', 1), pair('dxc', 'tess_hs', 'tess_ds', 1)] + tess()
    L += ['case tess_overflow', pair('fxc', 'tess_hs', 'tess_ds', 0), pair('dxc', 'tess_hs', 'tess_ds', 1)] + tess(['somax 5'])
    L += ['case tess_mixed', pair('fxc', 'tess_hs', 'tess_ds', 0), 'variant mixed %s | %s' % (b['tess_hs'][0], b['tess_ds'][1])] + tess()
    L += ['case tess_nods', pair('fxc', 'tess_hs', 'tess_ds', 0), 'variant nods ' + b['tess_hs'][0]] + tess()
    L += ['case garbage'] + ps_common() + ['variant fxc ' + b['ps_main'][0], 'variant garbage ' + b['garbage'], 'variant corrupt ' + b['corrupt'],
          'variant wrongstage ' + b['vs_main'][0], 'variant missing ' + os.path.join(WORK, 'does_not_exist.bin'), 'variant dxc ' + b['ps_main'][1]] + ps_res
    L += ['case ref_bad'] + ps_common() + ['variant garbage ' + b['garbage'], 'variant fxc ' + b['ps_main'][0]] + ps_res
    L += ['case bad_syntax', 'stage ps', 'variant a ' + b['ps_main'][0], 'variant b ' + b['ps_main'][1], 'frobnicate 1 2 3', 'end']
    L += ['case ps_after'] + ps_common() + ['variant fxc ' + b['ps_main'][0], 'variant dxc ' + b['ps_main'][1]] + ps_res
    path = os.path.join(WORK, 'cases.txt')
    with open(path, 'w') as f: f.write('\n'.join(L) + '\n')
    return path

def read_tsv(path):
    rows = []
    with open(path) as f:
        head = f.readline().rstrip('\n').split('\t')
        for line in f:
            rows.append(dict(zip(head, line.rstrip('\n').split('\t'))))
    return rows

EXPECT = {  # (case, variant) -> first word of the summary detail
    ('ps_match', 'fxc'): 'ok', ('ps_match', 'dxc'): 'ok',
    ('ps_diff', 'fxc'): 'ok', ('ps_diff', 'fxc_k'): 'mismatch', ('ps_diff', 'dxc_k'): 'mismatch',
    ('ps_kinds', 'fxc'): 'ok', ('ps_kinds', 'dxc'): 'ok',
    ('vs_so', 'fxc'): 'ok', ('vs_so', 'dxc'): 'ok', ('vs_so', 'fxc_k'): 'mismatch', ('vs_so', 'dxc_k'): 'mismatch',
    ('vs_noia', 'fxc'): 'ok', ('vs_noia', 'dxc'): 'ok',
    ('cs_uav', 'fxc'): 'ok', ('cs_uav', 'dxc'): 'ok', ('cs_uav', 'fxc_k'): 'mismatch', ('cs_uav', 'dxc_k'): 'mismatch',
    ('cs_kinds', 'fxc'): 'ok', ('cs_kinds', 'dxc'): 'ok',
    ('garbage', 'fxc'): 'ok', ('garbage', 'garbage'): 'pso_failed', ('garbage', 'corrupt'): 'pso_failed', ('garbage', 'wrongstage'): 'pso_failed',
    ('garbage', 'missing'): 'error', ('garbage', 'dxc'): 'ok',
    ('ref_bad', 'garbage'): 'pso_failed', ('ref_bad', 'fxc'): 'error',
    ('bad_syntax', 'a'): 'error', ('bad_syntax', 'b'): 'error',
    ('ps_after', 'fxc'): 'ok', ('ps_after', 'dxc'): 'ok',
    ('tess_match', 'fxc'): 'ok', ('tess_match', 'dxc'): 'ok',
    ('tess_diff', 'fxc'): 'ok', ('tess_diff', 'fxc_k'): 'mismatch', ('tess_diff', 'dxc_k'): 'mismatch',
    ('tess_count', 'fxc'): 'ok', ('tess_count', 'dxc_tf'): 'mismatch', ('tess_count', 'dxc'): 'ok',
    ('tess_overflow', 'fxc'): 'so_overflow', ('tess_overflow', 'dxc'): 'so_overflow',
    ('tess_mixed', 'fxc'): 'ok', ('tess_mixed', 'mixed'): 'error', ('tess_nods', 'fxc'): 'error', ('tess_nods', 'nods'): 'error',
}

def check(rows, expect, fails, tag):
    summ = {(r['case'], r['variant']): r for r in rows if r['status'] == 'summary'}
    for key, want in expect.items():
        got = summ.get(key, {}).get('detail', '<no row>').split(';')[0].split(' ')[0]
        if got != want: fails.append('%s: %s/%s expected %s, got %s' % (tag, key[0], key[1], want, summ.get(key, {}).get('detail', '<no row>')))
    if set(summ) != set(expect): fails.append('%s: unexpected summary rows %s' % (tag, sorted(set(summ) ^ set(expect))))
    return summ

def main():
    adapters = ['NVIDIA', 'WARP']
    if '--adapters' in sys.argv: adapters = sys.argv[sys.argv.index('--adapters') + 1].split(',')
    if not os.path.exists(EXE) or os.path.getmtime(EXE) < os.path.getmtime(os.path.join(HERE, 'f4shadertest.cpp')):
        run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', os.path.join(HERE, 'build.ps1'), '-OutDir', OUT])
    built = compile_all(); cases = write_cases(built)
    fails = []
    for ad in adapters:
        tsv = os.path.join(WORK, 'results_%s.tsv' % ad); dump = os.path.join(WORK, 'dump_%s' % ad)
        r = subprocess.run([EXE, '--cases', cases, '--out', tsv, '--adapter', ad, '--dump', dump], capture_output=True, text=True)
        print('=== %s (exit %d)' % (ad, r.returncode)); print(r.stdout.strip()); print(r.stderr.strip())
        if r.returncode != 0: fails.append('%s: exit code %d' % (ad, r.returncode)); continue
        rows = read_tsv(tsv)
        check(rows, EXPECT, fails, ad)
        print('%-10s %-10s %-18s %-10s %6s %6s %-12s %-12s %5s %6s %5s  %s' % ('case', 'variant', 'output', 'status', 'elems', 'mism', 'max_abs', 'max_rel', 'nonf', 'clear', 'dist', 'detail'))
        for x in rows:
            print('%-10s %-10s %-18s %-10s %6s %6s %-12s %-12s %5s %6s %5s  %s' % (x['case'], x['variant'], x['output'], x['status'], x['elements'], x['mismatches'],
                  x['max_abs'], x['max_rel'], x['ref_nonfinite'], x['ref_clear'], x['ref_distinct'], x['detail']))
        by = {(x['case'], x['variant'], x['output']): x for x in rows}
        # signal quality: discard leaves a quarter of the pixels at the clear value, the rest is varied
        q = by[('ps_match', 'dxc', 'rt0')]
        if not (0 < int(q['ref_clear']) < int(q['elements']) and int(q['ref_distinct']) > 100): fails.append('%s: ps_match rt0 quality %s' % (ad, q))
        q = by[('ps_match', 'dxc', 'rt1')]
        if int(q['ref_clear']) != int(by[('ps_match', 'dxc', 'rt0')]['ref_clear']): fails.append('%s: uint target clear value count differs from the float target' % ad)
        q = by[('ps_match', 'dxc', 'depth')]
        if not (0 < int(q['ref_clear']) and int(q['ref_distinct']) > 4): fails.append('%s: depth quality %s' % (ad, q))
        # every resource kind delivers varied data: one row of rt0 per kind
        d = open(os.path.join(dump, 'ps_kinds_fxc_rt0.bin'), 'rb').read()
        px = struct.unpack('<%df' % (len(d) // 4), d)
        for y in range(16):
            rowv = set(px[y * 64:(y + 1) * 64])
            if len(rowv) < 8 or 12345.0 in rowv: fails.append('%s: ps_kinds row %d (resource kind %d) has %d distinct values' % (ad, y, y, len(rowv)))
        # every uav kind was written
        for u in range(7):
            q = by[('cs_kinds', 'dxc', 'uav%d' % u)]
            # uav2 is an array of 4 slices of which the shader writes one per pixel: 3/4 keep their initial contents
            if not int(q['ref_clear']) < int(q['elements']) * (13 if u == 2 else 8) // 16: fails.append('%s: cs_kinds uav%d looks unwritten %s' % (ad, u, q))
        for k in [('vs_so', 'dxc', 'so2_TEXCOORD1'), ('cs_uav', 'dxc', 'uav1'), ('cs_uav', 'dxc', 'uav2')]:
            if int(by[k]['ref_distinct']) < 8: fails.append('%s: %s nearly constant' % (ad, k))
        # tessellation: vertices were generated, counted and rasterised; a different factor changes the count
        nv = struct.unpack('<I', open(os.path.join(dump, 'tess_match_fxc_so_vertices.bin'), 'rb').read())[0]
        if nv <= 6 or nv % 3: fails.append('%s: tess_match generated %d vertices' % (ad, nv))
        if os.path.getsize(os.path.join(dump, 'tess_match_dxc_so0_SV_Position0.bin')) != nv * 16: fails.append('%s: tess so0 size is not vertices*16' % ad)
        q = by[('tess_match', 'dxc', 'rt0')]
        if not (int(q['ref_clear']) < int(q['elements']) // 2 and int(q['ref_distinct']) > 100): fails.append('%s: tess raster target looks empty %s' % (ad, q))
        if int(by[('tess_match', 'dxc', 'so2_TEXCOORD1')]['ref_distinct']) < 20: fails.append('%s: tess so2 nearly constant' % ad)
        if by[('tess_count', 'dxc_tf', 'so_vertices')]['status'] != 'mismatch': fails.append('%s: tess_count: vertex count not reported as different' % ad)
        if by[('tess_diff', 'dxc_k', 'so_vertices')]['status'] != 'ok' or by[('tess_diff', 'dxc_k', 'so1_TEXCOORD0')]['status'] != 'mismatch':
            fails.append('%s: tess_diff: expected equal counts and different TEXCOORD0' % ad)
        # an access violation during a case: recorded, the case retried in a fresh process, the run completes
        tsv3 = os.path.join(WORK, 'results_%s_crash.tsv' % ad)
        r = subprocess.run([EXE, '--cases', cases, '--out', tsv3, '--adapter', ad, '--test-crash', 'ps_diff'], capture_output=True, text=True)
        print('--- %s with a simulated crash at ps_diff (exit %d)' % (ad, r.returncode)); print(r.stdout.strip().splitlines()[-1])
        if r.returncode != 0 or 'crashes 1 ' not in r.stdout: fails.append('%s: crash run exit code %d / no crash count' % (ad, r.returncode))
        else:
            s3 = check(read_tsv(tsv3), EXPECT, fails, ad + ' crash')
            if 'retried after crash' not in s3[('ps_diff', 'dxc_k')]['detail'] or 'f4shadertest.exe+0x' not in s3[('ps_diff', 'dxc_k')]['detail']:
                fails.append('%s: crash retry not noted: %s' % (ad, s3[('ps_diff', 'dxc_k')]['detail']))
            if not os.path.exists(tsv3 + '.crashlog'): fails.append('%s: no crash log' % ad)
        r = subprocess.run([EXE, '--cases', cases, '--out', tsv3, '--adapter', ad, '--test-crash-twice', 'vs_so'], capture_output=True, text=True)
        print('--- %s with a crash at vs_so in both attempts (exit %d)' % (ad, r.returncode)); print(r.stdout.strip().splitlines()[-1])
        exp3 = dict(EXPECT)
        for k in exp3:
            if k[0] == 'vs_so': exp3[k] = 'error'
        if r.returncode != 0 or 'crashes 2 ' not in r.stdout: fails.append('%s: double crash run exit code %d / wrong crash count' % (ad, r.returncode))
        else: check(read_tsv(tsv3), exp3, fails, ad + ' crash twice')
        # device removal in the middle of the run: that case is device_lost, everything after it still runs
        tsv2 = os.path.join(WORK, 'results_%s_removed.tsv' % ad)
        r = subprocess.run([EXE, '--cases', cases, '--out', tsv2, '--adapter', ad, '--test-remove', 'vs_so'], capture_output=True, text=True)
        print('--- %s with simulated device removal at vs_so (exit %d)' % (ad, r.returncode)); print(r.stdout.strip()); print(r.stderr.strip())
        exp2 = dict(EXPECT)
        for k in exp2:
            if k[0] == 'vs_so': exp2[k] = 'device_lost'
        if r.returncode != 0: fails.append('%s: removal run exit code %d' % (ad, r.returncode))
        else: check(read_tsv(tsv2), exp2, fails, ad + ' removed')
        # --resume on a complete file runs nothing and keeps the file
        before = open(tsv2, 'rb').read()
        r = subprocess.run([EXE, '--cases', cases, '--out', tsv2, '--adapter', ad, '--resume'], capture_output=True, text=True)
        if r.returncode != 0 or open(tsv2, 'rb').read() != before or '0 cases run' not in r.stdout: fails.append('%s: --resume changed a complete result file' % ad)
    if 'WARP' in adapters:
        # a dispatch that never finishes: the wait times out, the rows are written, the process exits with 3, --resume continues
        kinds = open(cases).read().split('case cs_kinds\n')[1].split('end\n')[0]
        hc = os.path.join(WORK, 'hang_cases.txt'); ht = os.path.join(WORK, 'results_hang.tsv')
        with open(hc, 'w') as f:
            f.write('case before\n' + kinds + 'end\n')
            f.write('case hang\nstage cs\nvariant fxc %s\nvariant dxc %s\ndispatch 1 1 1\ncb 0 ffffffff000000000000000000000000\nuav 0 buffer uint1 0 4 1\nend\n' % built['cs_hang'])
            f.write('case after\n' + kinds + 'end\n')
        r1 = subprocess.run([EXE, '--cases', hc, '--out', ht, '--adapter', 'WARP', '--timeout', '3'], capture_output=True, text=True)
        r2 = subprocess.run([EXE, '--cases', hc, '--out', ht, '--adapter', 'WARP', '--timeout', '3', '--resume'], capture_output=True, text=True)
        print('--- WARP hang test: first run exit %d, resumed run exit %d' % (r1.returncode, r2.returncode)); print(r1.stderr.strip()); print(r2.stdout.strip())
        if r1.returncode != 3 or r2.returncode != 0: fails.append('hang: exit codes %d, %d (expected 3, 0)' % (r1.returncode, r2.returncode))
        else: check(read_tsv(ht), {('before', 'fxc'): 'ok', ('before', 'dxc'): 'ok', ('hang', 'fxc'): 'device_lost', ('hang', 'dxc'): 'device_lost',
                                    ('after', 'fxc'): 'ok', ('after', 'dxc'): 'ok'}, fails, 'hang')
    print()
    if fails:
        print('SELF-TEST FAILED'); [print('  ' + f) for f in fails]; sys.exit(1)
    print('SELF-TEST PASSED on ' + ', '.join(adapters))

if __name__ == '__main__':
    main()
