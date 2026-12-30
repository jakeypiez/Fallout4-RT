// lights_test.cpp check 24 (-gobo runs it alone): the pictures lamps throw (F4RHI_LAMPGOBO, rt_lights.hlsl Gobo) and lamps
// close to a wall (F4RHI_LAMPWALLS, rt_common.hlsli LampWallAt). docs\port\rt_lights.md.
static void GoboCheck(const Camera& cam, const std::string& out)
{
    using namespace rtp;
    printf("\n24. lamps with a projected texture, and lamps closer to a wall than their rays go\n");
    const long px = (long)W * H; const bool warp = getenv("RT_WARP") != nullptr;
    auto run = [&](const std::vector<Light>& l, const LOpt& o, int frames, const std::vector<Light>* recs = nullptr) { SetLamps(l, nullptr, recs); passes.ResetHistory(); frameIndex = 140000; for (int i = 0; i < frames; ++i) LFrame(cam, cam, o); return Result(); };
    auto sum = [&](const Pic& p) { double s = 0; for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) s += Shown(p.d, p.s, x, y); return s; };
    SetLamps(RoomLamps(20, false)); passes.ResetHistory(); LFrame(cam, cam, LOpt()); albedoImg = RB(gAlbedo.Get());
    // (a) the look-up: a texture whose red is its column and whose green is its row says at every pixel where the shader read it
    {
        enum { S = 256 }; std::vector<unsigned char> t((size_t)S * S * 4); for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x) { unsigned char* c = &t[((size_t)y * S + x) * 4]; c[0] = (unsigned char)x; c[1] = (unsigned char)y; c[2] = c[3] = 255; }
        static ComPtr<ID3D12Resource> tex; tex = MakeTexture(t, S); Run(); passes.SetMaterialTexture(5, tex.Get());
        const V3 r0 = Norm({ 0.3f, 0.5f, -0.75f }), r1 = Norm(Cross({ 0.2f, -1, 0.1f }, r0)), r2 = Cross(r0, r1); const float rows[9] = { r0.x, r0.y, r0.z, r1.x, r1.y, r1.z, r2.x, r2.y, r2.z };
        LOpt o; o.lsFlags |= LS_NOSHADOW; o.raw = true;
        for (int cone = 0; cone < 2; ++cone) {
            Light plain = PointLight({ -200, 20, 170 }, 900, 4, 4, 4); memcpy(plain.axis, rows, 12); if (cone) plain = Spot(plain, r0, 0.6f, 1.5f);
            std::vector<Light> recs = { LightGoboRecord(plain, rows, 5, S) }; Light g = plain; g.flags |= LIGHT_GOBO; g.exponent = (float)kBoxBase;
            Pic a = run({ plain }, o, 1), b = run({ g }, o, 1, &recs); Img dp = RB(gDepth.Get()); long n = 0, behindN = 0, bad = 0; double worst = 0;
            const float cot = 0.6f / std::sqrt(1 - 0.36f);
            for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0], *pa = a.d.at(x, y), *pb = b.d.at(x, y); if (!(d > 0 && d < 1) || pa[2] < 0.02f) continue;
                const V3 w = cam.Unproject(x + 0.5f, y + 0.5f, d) - V3{ plain.pos[0], plain.pos[1], plain.pos[2] }; float u, v; bool behind = false;
                if (cone) { const float q = Dot(w, r0); u = cot * Dot(w, r2) / q * 0.5f + 0.5f; v = -cot * Dot(w, r1) / q * 0.5f + 0.5f; }
                else {   // DFLight's point lamp (rhi\lighting\df_light.hlsl DF_PROJECTED), with the matrix the running game was seen to use
                    V3 h = { Dot(w, r2), -Dot(w, r1), (Dot(w, r0) - 0.1f) / 0.9f }; behind = h.z * 0.5f + 0.5f < 0; h = Norm(h); h.z += behind ? -1.0f : 1.0f; h = Norm(h);
                    u = h.x / h.z * 0.5f + 0.5f; v = h.y / h.z * 0.5f + 0.5f; v = behind ? (1 - v) * 0.5f + 0.5f : v * 0.5f; }
                const float edge = 2.0f / S; if (u < edge || u > 1 - edge || v < edge || v > 1 - edge || std::fabs(v - 0.5f) < edge) continue;   // (at the picture's edge and at the seam between the halves two texels mix)
                const double du = std::fabs((pb[0] / pa[0] * 255 + 0.5) / S - u), dv = std::fabs((pb[1] / pa[1] * 255 + 0.5) / S - v), e = (std::max)(du, dv); ++n; if (behind) ++behindN; if (e > 0.004) ++bad; worst = (std::max)(worst, e); }
            SaveShown(out + (cone ? "gobo_cone.png" : "gobo_point.png"), b, 1);
            Expect(n > (cone ? px / 200 : px / 20) && (cone || (behindN > px / 200 && behindN < n)) && bad * 1000 < n, "%s: %ld pixels read the picture where the game's formula says (%ld of them in the half behind it), %ld are more than one texel in %d off (limit 1 in 1,000); the farthest %.4f of the picture's width", cone ? "a cone" : "a lamp all round", n, behindN, bad, (int)S, worst);
        }
        // the light's own exponent survives the record: with a white picture the light is the plain one
        std::vector<unsigned char> wt((size_t)8 * 8 * 4, 255); static ComPtr<ID3D12Resource> white; white = MakeTexture(wt, 8); Run(); passes.SetMaterialTexture(6, white.Get());
        std::vector<Light> plain = RoomLamps(20, false), with = plain, recs; for (Light& l : with) { recs.push_back(LightGoboRecord(l, rows, 6, 8)); l.flags |= LIGHT_GOBO; l.exponent = (float)(kBoxBase + recs.size() - 1); }
        LOpt q; Pic a = run(plain, q, 8), b = run(with, q, 8, &recs); const Diff d = Compare(b, a);
        Expect(d.rel < 1e-4, "20 room lamps, a fifth of them cones, with a white picture each: %.5f %% from the same lamps without one, shadows and denoiser included", 100 * d.rel);
        if (!warp) { std::vector<Light> l0 = RoomLamps(200, false), l1 = l0, r1b; for (Light& l : l1) { r1b.push_back(LightGoboRecord(l, rows, 5, S)); l.flags |= LIGHT_GOBO; l.exponent = (float)(kBoxBase + r1b.size() - 1); } double ms[2];
            for (int k = 0; k < 2; ++k) { SetLamps(k ? l1 : l0, nullptr, k ? &r1b : nullptr); passes.LightsRelease(); passes.ResetHistory(); LTime(cam, q, 30); ms[k] = LTotal(false); }
            Expect(ms[1] < ms[0] * 1.35 + 0.05, "the cost with a picture on every one of 200 lamps (the game has a few in view): the pass %.3f ms against %.3f ms", ms[1], ms[0]); }
    }
    // (b) a lamp 10 units behind the thin wall, whose rays stop 40 units short of it: none of it may come through
    {
        LOpt off, on; on.flags = FLAG_LAMPWALLS; off.raw = on.raw = true; Light l = PointLight({ 218, 60, 170 }, 900, 3, 3, 3); l.flags = LIGHT_SPECULAR | (10u << LIGHT_SKIP_SHIFT);
        LOpt open = off; open.lsFlags |= LS_NOSHADOW; const double all = sum(run({ l }, open, 1)), leak = sum(run({ l }, off, 1)), stopped = sum(run({ l }, on, 1));
        Expect(leak > 0.02 * all && stopped < 1e-3 * leak, "a lamp 10 units behind a wall 8 thick, rays 40 short: %.1f %% of its light comes through the wall without the check, %.4f %% with it", 100 * leak / all, 100 * stopped / all);
        // its own shade must not put a lamp out: a closed box 40 units across, which the rays leave out
        objects[iShade].on = true; Light s = PointLight({ -200, 0, 240 }, 900, 3, 3, 3); s.flags = LIGHT_SPECULAR | (10u << LIGHT_SKIP_SHIFT); Pic p0 = run({ s }, off, 1), p1 = run({ s }, on, 1); const double lit = sum(p0); const Diff ds = Compare(p1, p0); objects[iShade].on = false;
        Expect(lit > 0 && ds.rel < 0.01, "a lamp inside a closed shade 40 units across: %.3f %% of its light is lost to the check (limit 1 %%)", 100 * ds.rel);
        // nor may the shade be taken for a wall because other things stand where a wall would go on (the likely reason why two walls of Diamond City's Security office went dark)
        { for (size_t k = 0; k < 3; ++k) objects[iShade2 + k].on = true; Pic t0 = run({ s }, off, 1), t1 = run({ s }, on, 1); const double litT = sum(t0); const Diff dT = Compare(t1, t0); for (size_t k = 0; k < 3; ++k) objects[iShade2 + k].on = false;
          Expect(litT > 0 && dT.rel < 0.01, "the same with a shade that shows its inside, and two things beside it 4 units off its side's plane: %.3f %% (limit 1 %%)", 100 * dT.rel); }
        // lamps on their own side of a wall and under the ceiling light it as before
        std::vector<Light> own; const V3 at[3] = { { 188, 60, 170 }, { -200, -20, 288 }, { -588, 200, 170 } }; for (const V3& p : at) { Light w = PointLight(p, 700, 2, 2, 2); w.flags = LIGHT_SPECULAR | (10u << LIGHT_SKIP_SHIFT); own.push_back(w); }
        Pic w0 = run(own, off, 1), w1 = run(own, on, 1); const Diff dw = Compare(w1, w0); SaveShown(out + "lampwalls_own_side.png", w1, 1);
        Expect(dw.rel < 0.01, "three lamps 12 units before a wall or under the ceiling light their room as without the check: %.3f %% apart (limit 1 %%)", 100 * dw.rel);
        // of one wall only the part that is there stops the light: the rays that pass its end, or through a door, are not lost although they start behind it
        {
            objects[iScreen].on = true; Light w = PointLight({ -282, 250, 170 }, 900, 3, 3, 3); w.flags = LIGHT_SPECULAR | (10u << LIGHT_SKIP_SHIFT); Light near0 = w; near0.flags &= ~(63u << LIGHT_SKIP_SHIFT); near0.flags |= 1u << LIGHT_SKIP_SHIFT;
            Pic truth = run({ near0 }, off, 1), got = run({ w }, on, 1), without = run({ w }, off, 1); objects[iScreen].on = false; const Diff dt = Compare(got, truth), d0 = Compare(without, truth);
            Expect(sum(truth) > 0 && dt.rel < 0.002 && d0.rel > 0.05, "a lamp 10 units before a screen, whose light reaches the other side past the screen's ends alone: %.4f %% from rays that stop 4 units short (limit 0.2 %%), %.1f %% without the check", 100 * dt.rel, 100 * d0.rel);
        }
        if (!warp) { std::vector<Light> many = RoomLamps(200, true); for (Light& m : many) m.flags |= 6u << LIGHT_SKIP_SHIFT; LOpt a, b; b.flags = FLAG_LAMPWALLS; double ms[2]; SetLamps(many);
            for (int k = 0; k < 2; ++k) { passes.LightsRelease(); passes.ResetHistory(); LTime(cam, k ? b : a, 30); ms[k] = LTotal(false); }
            Expect(ms[1] < ms[0] + 0.35, "the cost with 203 lamps whose rays stop up to 24 units short: the pass %.3f ms with the check, %.3f ms without (limit + 0.35 ms)", ms[1], ms[0]); }
    }
    passes.LightsRelease(); SetLamps(RoomLamps(20, false)); passes.ResetHistory(); LFrame(cam, cam, LOpt()); albedoImg = RB(gAlbedo.Get());
}
