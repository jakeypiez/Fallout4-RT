// rr_test.exe -specks: the half-resolution indirect light handed to DLSS Ray Reconstruction, in a dark scene
// (F4RHI_RR_GIHALF; rt_gi.hlsl OutlierSplit). Included by rr_test.cpp.
//
// The scene is rr_test's with the sun out and 3 % of the sky (gDark): the glowing box is the only light that matters, so
// far from it a surface is lit by a ray in some hundreds that happens to hit the box: the "dark room" of the game, where
// F4RHI_RR_GIHALF=1 gives bright spots like stars. Four ways of handing the indirect light over, each at 2560 x 1440 ->
// 3840 x 2160 and at 3840 x 2160:
//     full grid           one ray a pixel (the default under Ray Reconstruction)
//     half grid           F4RHI_RR_GIHALF=1: one ray every fourth pixel, upsampled (a bright sample is a 3 x 3 tent)
//     half grid, split x4 F4RHI_RR_GIHALF=2: bright outliers cut to their neighbourhood, the cut part once on the traced pixel and three times on its diagonal neighbour
//     half grid, split x1 the same, times 1 (no switch in the game: it loses three quarters of what was cut, and shows why the gain is 4)
// Measured on the indirect light as handed over (linear, render size, the mean of 4 frames):
//     mean      its mean luminance (the energy; the split x4 must keep the half grid's)
//     single    pixels brighter than 4 x the median of their 3 x 3 + 0.02: lone bright pixels, noise to the model
//     spots     pixels whose 2 x 2 block is, all four, brighter than 4 x the median of the ring 3 pixels away + 0.02:
//               bright samples spread over neighbours, what the model keeps as detail
// and on the model's output in display space against a reference of 48 x 64 rays a pixel, where the reference is dark
// (no pixel of the 5 x 5 around above 80 of 255): the mean in grey levels, and the pixels brighter than 1.5 x the
// brightest reference pixel of their 5 x 5 + 4 grey levels (specks). GPU time of the traces and the upsample by
// timestamp queries, 16 frames.
// -specks -today: the model behind the display transform with f4rr's detour (as the game has it without F4RHI_DLSS_HDR); without it: on the linear picture.
static bool gToday = false;
struct SpeckRow { const char* size; const char* name; double rawMean = 0, single = 0, spots = 0, outMean = 0, outDark = 0, outSpecks = 0, mae = 0, flicker = 0, ms = 0, msLeast = 0; bool ok = true; };

static void RawStats(const Img& g, SpeckRow& r, int frames)
{
    const int w = g.w, h = g.h; std::vector<float> L((size_t)w * h); double sum = 0; long single = 0, spots = 0;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const float v = Lum(g.at(x, y)); L[(size_t)y * w + x] = v; sum += v; }
    for (int y = 3; y < h - 4; ++y) for (int x = 3; x < w - 4; ++x) {
        const float* p = &L[(size_t)y * w + x]; const float v = *p; if (v <= 0.02f) continue;   // (neither count can take it)
        float n9[9]; int k = 0; for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) n9[k++] = p[j * w + i];
        std::nth_element(n9, n9 + 4, n9 + 9); if (v > 4 * n9[4] + 0.02f) ++single;
        const float mn = (std::min)((std::min)(v, p[1]), (std::min)(p[w], p[w + 1])); if (mn <= 0.02f) continue;
        float ring[24]; k = 0; for (int j = -3; j <= 3; ++j) for (int i = -3; i <= 3; ++i) if ((std::max)(std::abs(i), std::abs(j)) == 3) ring[k++] = p[j * w + i];
        std::nth_element(ring, ring + 12, ring + 24); if (mn > 4 * ring[12] + 0.02f) ++spots;
    }
    r.rawMean += sum / ((double)w * h) / frames; r.single += (double)single / frames; r.spots += (double)spots / frames;
}

static void SpeckScene(Size& quality, Size& native, const std::string& out, bool dark)
{
    gDark = dark;
    printf("\n-specks: %s. Reference at %ux%u: 48 frames x 64 rays a pixel\n", dark ? "the dark scene (no sun, 3 % of the sky, the glowing box; clamp 8)" : "the sunlit scene of rr_test (what the split must not spoil)", kOutW, kOutH);
    const Img ref = Reference(native, CameraAt(0), { 0, 0, 0 }, 48, 64); SavePng(out + (dark ? "specks_reference.png" : "sunlit_reference.png"), ref, 2);
    const int W = ref.w, H = ref.h; std::vector<float> refL((size_t)W * H), refMax((size_t)W * H, 1e9f);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) refL[(size_t)y * W + x] = Lum(ref.at(x, y));
    double refDark = 0; long nDark = 0;
    for (int y = 2; y < H - 2; ++y) for (int x = 2; x < W - 2; ++x) { float m = 0; for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) m = (std::max)(m, refL[(size_t)(y + j) * W + x + i]);
        refMax[(size_t)y * W + x] = m; if (m < 80.0f / 255) { refDark += refL[(size_t)y * W + x]; ++nDark; } }
    refDark = nDark ? refDark / nDark * 255 : 0;
    printf("    dark pixels of the reference: %ld (%.0f %%), their mean %.2f grey levels\n", nDark, 100.0 * nDark / ((double)W * H), refDark);

    static const Mode kFull = { "full grid", false, true, true, true, false, false }, kHalf = { "half grid", false, true, false, true, false, false },
                      kSplit4 = { "half grid, split x4", false, true, false, true, false, false, 1, 4 }, kSplit1 = { "half grid, split x1", false, true, false, true, false, false, 1, 1 };
    const Mode* modes[4] = { &kFull, &kHalf, &kSplit4, &kSplit1 }; Size* sizes[2] = { &quality, &native }; const char* sizeNames[2] = { "2560x1440 -> 3840x2160", "3840x2160 -> 3840x2160" };
    const int kStat = 4; std::vector<SpeckRow> rows;
    for (int si = 0; si < 2; ++si) for (int mi = 0; mi < 4; ++mi) {
        Size& s = *sizes[si]; Mode m = *modes[mi]; if (gToday) m.toneMapFirst = m.inverse = m.hue = true; SpeckRow r; r.size = sizeNames[si]; r.name = m.name; printf("  %s, %s\n", r.size, r.name);
        Camera cam = CameraAt(0); s.p.ResetHistory(); UINT n = 0; float sx, sy; Img d, was;
        for (int i = 0; i < 48 && r.ok; ++i) { JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, cam, sx, sy, m, i == 0); }
        timedFrames = 0; memset(catSum, 0, sizeof catSum); timing = true;
        for (int i = 0; i < 16 && r.ok; ++i) { JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, cam, sx, sy, m, false); }
        timing = false; r.ms = (catSum[0] + catSum[1]) / (std::max)(timedFrames, 1); r.msLeast = catMin[0] + catMin[1];
        for (int i = 0; i < kStat && r.ok; ++i) {
            JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, cam, sx, sy, m, false); if (!r.ok) break;
            RawStats(ReadBack(s.p.GiResult()), r, kStat);
            was = d; d = Display(s, m); double sum = 0, dark = 0; long specks = 0; r.mae += Compare(d, ref).mae / kStat; if (i) r.flicker += Compare(d, was).mae / (kStat - 1);
            for (int y = 2; y < H - 2; ++y) for (int x = 2; x < W - 2; ++x) { const float v = Lum(d.at(x, y)), mx = refMax[(size_t)y * W + x]; sum += v;
                if (mx < 80.0f / 255) { dark += v; if (v > 1.5f * mx + 4.0f / 255) ++specks; } }
            r.outMean += sum / ((double)(W - 4) * (H - 4)) * 255 / kStat; r.outDark += (nDark ? dark / nDark : 0) * 255 / kStat; r.outSpecks += (double)specks / kStat;
        }
        Expect(r.ok, "%s, %s: every evaluate succeeded", r.size, r.name);
        if (r.ok) { char name[200]; snprintf(name, sizeof name, "%s%s_%s_%d.png", out.c_str(), gDark ? "specks" : "sunlit", si ? "native" : "quality", mi); SavePng(name, d, 2); }
        rows.push_back(r);
    }

    printf("\n%-23s %-20s | %-31s | %-32s | %-15s | %s\n", "", "", "indirect light as handed over", "after Ray Reconstruction: dark part", "whole picture", "traces + upsample, ms");
    printf("%-23s %-20s | %9s %10s %10s | %10s %10s %10s | %7s %7s | %8s %8s\n", "", "", "mean", "single", "spots", "mean /255", "(ref)", "specks", "error", "flicker", "mean", "least");
    for (const SpeckRow& r : rows) printf("%-23s %-20s | %9.5f %10.0f %10.0f | %10.2f %10.2f %10.0f | %7.2f %7.3f | %8.2f %8.2f\n", r.size, r.name, r.rawMean, r.single, r.spots, r.outDark, refDark, r.outSpecks, r.mae, r.flicker, r.ms, r.msLeast);
    // what the split must do whatever the model makes of it: take the spread bright samples away and keep the energy
    for (int si = 0; si < 2 && dark; ++si) { const SpeckRow& full = rows[si * 4], &half = rows[si * 4 + 1], &s4 = rows[si * 4 + 2], &s1 = rows[si * 4 + 3];
        Expect(half.spots > 20 * (full.spots + 1), "%s: the scene shows the fault: the half grid hands over %.0f bright spots, the full grid %.0f", sizeNames[si], half.spots, full.spots);
        Expect(s4.spots < 0.5 * half.spots, "%s: the split hands over fewer spots: %.0f against the half grid's %.0f (< a half)", sizeNames[si], s4.spots, half.spots);
        Expect(s4.outSpecks < 0.25 * half.outSpecks, "%s: after Ray Reconstruction the split x4 leaves %.0f specks against the half grid's %.0f (< a quarter; the full grid: %.0f)", sizeNames[si], s4.outSpecks, half.outSpecks, full.outSpecks);
        Expect(std::fabs(s4.outDark - full.outDark) < std::fabs(half.outDark - full.outDark), "%s: and is nearer the full grid's brightness: %.2f against the half grid's %.2f (the full grid: %.2f)", sizeNames[si], s4.outDark, half.outDark, full.outDark);
        Expect(std::fabs(s4.rawMean - half.rawMean) < 0.05 * half.rawMean, "%s: the split x4 keeps the energy: mean %.5f against the half grid's %.5f (within 5 %%; the full grid: %.5f)", sizeNames[si], s4.rawMean, half.rawMean, full.rawMean);
        Expect(s1.rawMean < s4.rawMean, "%s: the split x1 hands over less (%.5f against %.5f)", sizeNames[si], s1.rawMean, s4.rawMean); }
    for (int si = 0; si < 2 && !dark; ++si) { const SpeckRow& half = rows[si * 4 + 1], &s4 = rows[si * 4 + 2];
        Expect(std::fabs(s4.rawMean - half.rawMean) < 0.05 * half.rawMean, "%s: the split x4 keeps the energy in the sunlit scene: mean %.5f against the half grid's %.5f (within 5 %%)", sizeNames[si], s4.rawMean, half.rawMean); }
}
static int SpeckTest(Size& quality, Size& native, const std::string& out)
{
    SpeckScene(quality, native, out, true); SpeckScene(quality, native, out, false); gDark = false;
    Size* sizes[2] = { &quality, &native }; for (int si = 0; si < 2; ++si) { if (sizes[si]->sr) { NVSDK_NGX_D3D12_ReleaseFeature(sizes[si]->sr); sizes[si]->sr = nullptr; } sizes[si]->rr.Release(); }
    printf("\n%d check(s) failed\n", failures);
    return failures;
}
