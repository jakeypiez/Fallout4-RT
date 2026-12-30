// The path tracing part of rt_test (rhi\rt\rt_path.hlsli; docs\port\rt_path.md). Included by rt_test.cpp after
// bounce_test.inl: its rooms, its path-traced references (bounce_test.hlsl, a loop of its own that knows nothing of
// rt_path.hlsli) and its helpers. gPathBounces goes into rtp::Constants::pathBounces in both kinds of frame.
//   the furnace: n bounces give 1 - 0.8^n, for every n;
//   the two rooms: the raw trace has the mean of the reference with the same number of bounces, in the whole picture and
//   in blocks, through the old pass and through ReSTIR; no pixel depends on what the camera sees;
//   the door shut: exactly nothing in the sealed room; the lamp off: dark in the very next frame;
//   the street and the interior: GPU time for each number of bounces.
static Img PathRaw(const Camera& cam, Opt o, bool useRestir, UINT bounces, int frames)
{
    o.denoise = false; Img sum; gPathBounces = bounces;
    for (int i = 0; i < frames; ++i) { RFrame(cam, cam, o, useRestir); Accumulate(sum, useRestir ? Crop(ReadBack(restir.Raw()), TraceW(RView()), TraceH(RView())) : RHalf(false)); }
    gPathBounces = 0; Scale(sum, 1.0f / frames); return sum;
}
static void PathTiming()
{
    printf("\npath tracing: GPU time of the whole indirect pass at %ux%u (each pass's least time over 16 frames):\n", RW, RH);
    struct Case { const char* name; Camera c; Opt o; } cases[3];
    cases[0].name = "the two rooms"; cases[0].c = CameraInB(); cases[0].o.scene = 4; cases[0].o.lights = 1; cases[0].o.flags = 0;
    cases[1].name = "the interior, 64 lamps"; cases[1].c = InteriorCamera(); cases[1].o.scene = 1; cases[1].o.lights = 64;
    cases[2].name = "the street"; cases[2].c = HeavyCamera(); cases[2].o.scene = 2; cases[2].o.lights = 64;
    for (Case& cs : cases) {
        if (&cs == cases) SetLights({ TwoRoomLamp() }, { kBx, 0, 150 }); else if (&cs == cases + 1) SetLights(ManyLights(64), { kIx, 0, 150 }); else SetLights(HeavyLights(), cs.c.eye);
        printf("    %-24s", cs.name); for (UINT n : { 1u, 2u, 3u, 4u, 8u }) { gPathBounces = n; BReset(false); printf(" %u: %.3f ms  ", n, BTime(cs.c, cs.o, false, 16, RView())); } printf("\n");
        gPathBounces = 0;
    }
    SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 });
}
static void PathTests(const std::string& out)
{
    printf("\n==== path tracing: every bounce traced (trace grid, before any denoiser) ====\n");
    BMode(B_OFF);
    // ---- 1. the furnace (bounce_test.inl) ---------------------------------------------------------------------------
    {
        std::vector<rtp::Instance> saved(objects.size()); memcpy(saved.data(), instAt, saved.size() * sizeof(rtp::Instance));
        for (size_t i = 0; i < objects.size(); ++i) { rtp::Instance x = saved[i]; x.tex = ~0u; x.glow = 0; x.albedo[0] = x.albedo[1] = x.albedo[2] = 0.8f; x.emissive[0] = x.emissive[1] = x.emissive[2] = 0.2f; memcpy(&instAt[i], &x, sizeof x); }
        objects[iPlug].on = true; Camera in = InteriorCamera(); Opt o; o.scene = 1; o.lights = 0; o.flags = 0; o.furnace = true;
        double worst[2] = {}; printf("furnace (0.2 given off, 0.8 reflected: n bounces give 1 - 0.8^n):\n");
        for (int rs = 0; rs < 2; ++rs) { printf("    %-8s", rs ? "ReSTIR" : "old pass");
            for (UINT n : { 1u, 2u, 3u, 4u, 8u, 16u, 32u }) { BReset(rs != 0); const double m = MeanLum(PathRaw(in, o, rs != 0, n, 8)), want = 1 - std::pow(0.8, n); worst[rs] = std::max(worst[rs], std::fabs(m / want - 1)); printf("  %u: %.4f (%.4f)", n, m, want); } printf("\n"); }
        Expect(worst[0] < 0.005 && worst[1] < 0.02, "furnace: every number of bounces has its analytic mean: worst difference %.2f %% (old pass, < 0.5), %.2f %% (ReSTIR, < 2)", 100 * worst[0], 100 * worst[1]);
        objects[iPlug].on = false; memcpy(instAt, saved.data(), saved.size() * sizeof(rtp::Instance));
    }
    // ---- 2. two rooms and a doorway ---------------------------------------------------------------------------------
    const V3 centre = { kBx, 0, 150 }; SetLights({ TwoRoomLamp() }, centre); Opt q; q.scene = 4; q.lights = 1; q.flags = 0;
    struct View { const char* name; Camera c; float exposure; } views[2] = { { "roomB", CameraInB(), 6.0f }, { "behind", CameraInA(), 1.5f } }; double open = 0;
    for (View& v : views) {
        for (UINT n : { 1u, 2u, 3u, 4u, 8u }) {
            Img ref = PathRef(v.c, q, n); const double r = MeanLum(ref); double m[2], e[2];
            for (int rs = 0; rs < 2; ++rs) { BReset(rs != 0); if (rs) PathRaw(v.c, q, true, n, 16);   // (ReSTIR: its history first)
                Img a = PathRaw(v.c, q, rs != 0, n, 64); m[rs] = MeanLum(a) / r; e[rs] = BlockError16(a, ref); if (!rs && (n == 1 || n == 4)) SavePng(out + "path_" + v.name + "_" + std::to_string(n) + ".png", a, 1, v.exposure); if (!rs && n == 4 && &v == views) open = MeanLum(a); }
            printf("    %-7s %u bounces: reference %.4f; the pass %.4f of it (blocks %.4f), ReSTIR %.4f (blocks %.4f)\n", v.name, n, r, m[0], e[0], m[1], e[1]);
            Expect(std::fabs(m[0] - 1) < 0.02 && e[0] < 0.06, "%s, %u bounces: the traced paths have the reference's light: mean %.4f of it (within 2 %%), %.4f from it in 16 x 16 blocks (< 0.06)", v.name, n, m[0], e[0]);
            Expect(std::fabs(m[1] - 1) < 0.04, "    and ReSTIR, which lights a kept sample again from its seed: %.4f (within 4 %%)", m[1]);
        }
    }
    // last frame's indirect light and the lit picture are not asked for when paths are on: the flags change nothing
    { Opt f = q; f.flags |= rtp::FLAG_FEEDBACK | rtp::FLAG_LIT; BReset(false); double a = MeanLum(PathRaw(views[1].c, q, false, 4, 8)); BReset(false); double b = MeanLum(PathRaw(views[1].c, f, false, 4, 8));
      Expect(a == b, "with paths on nothing is taken from the screen or from last frame: %.6f with the feedback and lit flags, %.6f without", b, a); }
    // the chance of the second bounce (Constants::pathGo) changes the noise alone; the lean build of the trace changes nothing at all. (These walls are pale:
    // with the game's 3 every path would go on, so the chance is taken down here until most of them do not.)
    { gPathGo = 0; BReset(false); const Img all = PathRaw(views[1].c, q, false, 4, 256); BReset(false); const Img all1 = PathRaw(views[1].c, q, false, 4, 1);
      for (const float go : { 0.6f, 0.1f }) { gPathGo = go; BReset(false); const Img some1 = PathRaw(views[1].c, q, false, 4, 1); BReset(false); const Img some = PathRaw(views[1].c, q, false, 4, 256); const double m = MeanLum(some) / MeanLum(all), e = BlockError16(some, all), d = BlockError16(some1, all1);
          Expect(d > 0 && std::fabs(m - 1) < 0.005 && e < 0.03, "the second bounce traced for a share of the paths (%.1f x the colour, at least 1/4): %.4f of the light with all of them (within 0.5 %%), %.4f from it in 16 x 16 blocks (< 0.03); one frame %.4f (> 0: some were left out)", go, m, e, d); }
      gPathGo = 3;
      BReset(false); const Img lean = PathRaw(views[1].c, q, false, 4, 2); passes.settings.lean = false; BReset(false); const Img full = PathRaw(views[1].c, q, false, 4, 2); passes.settings.lean = true;
      double worst = 0; for (size_t i = 0; i < full.p.size(); ++i) worst = std::max(worst, (double)std::fabs(full.p[i] - lean.p[i])); Expect(MeanLum(full) > 0 && worst <= 1e-3 * MeanLum(full), "the lean build of the trace gives the full one's picture: largest difference of a pixel %.6f, mean %.4f", worst, MeanLum(full)); }
    // ---- 3. sealed rooms and response -------------------------------------------------------------------------------
    { objects[iBPlug].on = true; BReset(false); const Img shut = PathRaw(views[0].c, q, false, 4, 16); objects[iBPlug].on = false;
      Expect(MaxLum(shut) == 0, "the door shut: the sealed, unlit room gets exactly nothing: largest pixel %.6f (with the door open the mean is %.4f)", MaxLum(shut), open);
      BReset(false); PathRaw(views[0].c, q, false, 4, 8); Opt off = q; off.lights = 0; const Img dark = PathRaw(views[0].c, off, false, 4, 1);
      Expect(MaxLum(dark) == 0, "the lamp switched off: the very next frame is dark: largest pixel %.6f", MaxLum(dark)); }
    // the look control scales bounces 2 and up alone
    { Img one = PathRef(views[1].c, q, 1), four = PathRef(views[1].c, q, 4); gPathGain = 0.5f; BReset(false); const double m = MeanLum(PathRaw(views[1].c, q, false, 4, 64)); gPathGain = 1; const double want = 0.5 * (MeanLum(one) + MeanLum(four));
      Expect(std::fabs(m / want - 1) < 0.02, "the look control at 0.5 halves what bounces 2 and up add: %.4f, half way between the references with 1 and 4 bounces %.4f", m, want); }
    SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 });
}
