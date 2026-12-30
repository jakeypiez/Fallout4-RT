// White dots while the player walks (rt_denoise.hlsl `held`, Settings::giRareOwn). Included by rt_test.cpp.
//
// 1. The arms and the weapon in first person: the lower part of the picture gets a depth nearer than the depth buffer's
//    world part and no motion (rt_test.hlsl, g_pad1 < 0), and the camera walks. Their indirect light must be as smooth
//    as when it stands, not begin again from one ray a pixel in every frame.
// 2. A surface that has just come into view, in the closed room lit by a small glowing box alone: the few rays that hit it
//    are bright dots until the history is long. The dots must be fewer with the rare samples averaged apart, and the
//    light's sum the same.
static double Grain(const Img& a, int y0, int y1)   // mean distance of a pixel from the mean of its 5 x 5, over the mean
{
    double sum = 0, mean = 0; long n = 0;
    for (int y = (std::max)(y0, 2); y < (std::min)(y1, a.h - 2); ++y) for (int x = 2; x < a.w - 2; ++x) {
        double m = 0; for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) m += Lum(a.at(x + i, y + j)); m /= 25;
        sum += std::fabs(Lum(a.at(x, y)) - m); mean += m; ++n; }
    return mean > 0 ? sum / mean : n ? 0 : -1;
}
static long Dots(const Img& a, double times)   // pixels brighter than so many times the median of the ring 4 pixels away, and than a fifth of the picture's mean
{
    const double least = 0.2 * MeanLum(a); long n = 0;
    for (int y = 4; y < a.h - 4; ++y) for (int x = 4; x < a.w - 4; ++x) { const float v = Lum(a.at(x, y)); if (v < least) continue;
        float r[32]; int k = 0; for (int j = -4; j <= 4; ++j) for (int i = -4; i <= 4; ++i) if ((std::max)(std::abs(i), std::abs(j)) == 4) r[k++] = Lum(a.at(x + i, y + j));
        std::nth_element(r, r + 16, r + 32); if (v > times * r[16] + least) ++n; }
    return n;
}
// The slow shimmer of a settled view: the mean change of 8 x 8 blocks between pictures 12 frames apart, over the mean.
static double Shimmer(const Camera& in, const Opt& o)
{
    double sum = 0; int n = 0; Img was; for (int i = 0; i < 160; ++i) Frame(in, in, o);
    for (int i = 0; i <= 96; ++i) { Frame(in, in, o); if (i % 12) continue; Img a = ReadBack(passes.GiHalf()); if (i) { double d = 0, mean = 0;
        for (int y = 0; y + 8 <= a.h; y += 8) for (int x = 0; x + 8 <= a.w; x += 8) { double p = 0, q = 0; for (int j = 0; j < 8; ++j) for (int k = 0; k < 8; ++k) { p += Lum(a.at(x + k, y + j)); q += Lum(was.at(x + k, y + j)); } d += std::fabs(p - q); mean += p; }
        sum += d / mean; ++n; } was = a; }
    return sum / n;
}
static void MovingTests(const std::string& out)
{
    printf("\nwhite dots while the player walks:\n"); const float bumpWas = gBump;
    {   Opt o; o.flags |= rtp::FLAG_FEEDBACK; o.lights = 1; SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 });
        auto at = [](int i) { Camera c; c.eye = { 520.0f - 4.0f * i, 620.0f - 5.0f * i, 260 }; c.target = c.eye + Norm(V3{ 0, 0, 60 } - V3{ 520, 620, 260 }) * 500.0f; c.Update(); return c; };   // 6.4 units a frame, looking the same way
        gBump = -1; const int steps = 40; const Camera last = at(steps); double fresh, still, walk;
        passes.ResetHistory(); frameIndex = 61000; Frame(last, last, o); Img a = ReadBack(passes.GiHalf()); const int y0 = a.h * 3 / 4 + 8, y1 = a.h; fresh = Grain(a, y0, y1);
        passes.ResetHistory(); frameIndex = 61000; for (int i = 0; i <= steps; ++i) Frame(last, last, o); still = Grain(ReadBack(passes.GiHalf()), y0, y1);
        passes.ResetHistory(); frameIndex = 61000; for (int i = 0; i <= steps; ++i) Frame(at(i), at(i ? i - 1 : 0), o); a = ReadBack(passes.GiHalf()); walk = Grain(a, y0, y1); SavePng(out + "moving_held.png", a, 1, 2);
        gBump = bumpWas;
        printf("        grain of the indirect light on what is held in first person: %.4f in the first frame, %.4f standing for %d frames, %.4f walking for as long\n", fresh, still, steps, walk);
        Expect(walk < 2 * still && walk < 0.5 * fresh, "what the player holds keeps its history while they walk: grain %.4f against %.4f standing (< twice) and %.4f with no history (< half)", walk, still, fresh); }
    {   objects[iPlug].on = true; Opt o; o.scene = 1; o.flags = 0; o.lights = 0; o.bounceGrey = 0; const Camera in = InteriorCamera(); const bool was = passes.settings.giRareOwn;
        const int frames[4] = { 1, 4, 8, 16 }; double dots[2][4] = {}, mean[2] = {}, grain[2] = {}; const int runs = 6;
        for (int k = 0; k < 2; ++k) { passes.settings.giRareOwn = k != 0;
            for (int r = 0; r < runs; ++r) { passes.ResetHistory(); frameIndex = 62000 + 500 * r;
                for (int i = 1, f = 0; i <= 16; ++i) { Frame(in, in, o); if (i == frames[f]) { Img a = ReadBack(passes.GiHalf()); dots[k][f++] += (double)Dots(a, 3) / runs; if (!r && i == 4) SavePng(out + (k ? "moving_rare_on.png" : "moving_rare_off.png"), a, 1, 3); } } }
            passes.ResetHistory(); frameIndex = 70000; for (int i = 0; i < 300; ++i) { Frame(in, in, o); if (i >= 200 && i % 10 == 9) mean[k] += MeanLum(ReadBack(passes.GiHalf())) / 10; }
            grain[k] = Grain(ReadBack(passes.GiHalf()), 0, 1 << 20); }
        passes.settings.giRareOwn = was; double truth = 0;   // the raw trace, 8 rays a pixel, the mean of 100 frames: what the light is
        { Opt r = o; r.denoise = false; r.giSpp = 8; passes.ResetHistory(); frameIndex = 80000; for (int i = 0; i < 100; ++i) { Frame(in, in, r); truth += MeanLum(ReadBack(passes.GiHalf())) / 100; } }
        { const UINT had = passes.settings.giRareOwnHistory; double s[5]; const UINT tried[4] = { 96, 32, 24, 16 }; passes.settings.giRareOwn = false; passes.ResetHistory(); frameIndex = 90000; s[0] = Shimmer(in, o); passes.settings.giRareOwn = true;
          for (int k = 0; k < 4; ++k) { passes.settings.giRareOwnHistory = tried[k]; passes.ResetHistory(); frameIndex = 90000; s[k + 1] = Shimmer(in, o); }
          passes.settings.giRareOwnHistory = had; passes.settings.giRareOwn = was;
          printf("        slow shimmer of the settled room: %.4f without; %.4f, %.4f, %.4f, %.4f with at most 96, 32, 24, 16 frames of the rare samples averaged\n", s[0], s[1], s[2], s[3], s[4]);
          Expect(s[3] < s[0], "the settled room shimmers less with the rare samples averaged apart over 24 frames: %.4f against %.4f", s[3], s[0]); }
        objects[iPlug].on = false;
        printf("        dots in the closed room 1, 4, 8, 16 frames after it comes into view: %.0f %.0f %.0f %.0f; with the rare samples averaged apart %.0f %.0f %.0f %.0f; settled grain %.4f, %.4f\n", dots[0][0], dots[0][1], dots[0][2], dots[0][3], dots[1][0], dots[1][1], dots[1][2], dots[1][3], grain[0], grain[1]);
        Expect(dots[0][1] > 50, "the scene shows the fault: %.0f dots in the fourth frame", dots[0][1]);
        Expect(dots[1][1] < 0.5 * dots[0][1], "fewer dots with the rare samples averaged apart: %.0f against %.0f in the fourth frame (< half)", dots[1][1], dots[0][1]);
        Expect(std::fabs(mean[1] - truth) < 0.05 * truth, "and none of the light is lost: mean %.5f against %.5f of the raw trace (within 5 %%; %.5f without, whose clamp cuts the rare samples off)", mean[1], truth, mean[0]); }
}
