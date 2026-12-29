# Metal in a game without a metal channel (`F4RHI_METAL`)

Version 1.3. State: built, off by default, tried in the game. Its reflections are a feature of their own (`F4RHI_RTREFLECT=metal`,
[`rt_reflections.md`](rt_reflections.md) section 9).

## What was missing

The game's G-buffer holds gloss and specular strength, but nothing that says "this is metal". The light shaders therefore treat steel
as they treat painted wood: a flat body colour under diffuse light and a weak, white highlight. Metal has next to no body colour and
reflects strongly, in its own colour.

## How metal is found

1. **Once for each material file, as the game reads it** (`rhi/materials/metal.inl`, `metalrules.h`). The file already says enough, asked in
   this order: the reflection image it names ("metal", "chrome", "bronze" ... or "glass", "eye", "mud"), then the template it was
   made from, then the words in its texture's path. Hair, decals, blended materials and living things are never metal. A short list of corrections
   (`kNever`) names materials that carry a metal template or a metal's reflection and are not metal. The rules run on whatever
   the installation holds, mods included; no list of the game's files is shipped or needed.
2. **The answer travels in the albedo target's alpha.** That channel is the material's "light from behind", which metal has none of
   (0 in 99 of 100 such files). Values 224 to 235 of 255 mean: plain, tinted (copper, bronze, brass, gold) or polished, and
   how strongly the material is told to shine. Another material's own value that would read as a mark is moved to 223.
3. **Per pixel, in the composite** (`rhi/lighting/metal.hlsli`): a metal material still has rust, paint and dirt on it. A pixel counts as bare
   metal as far as it shines, has no colour of its own and is not pale (bare metal is painted dark in this game).

## What is done with it

- It keeps 35 % of its body colour under diffuse light. (Not 0: what it would mirror of its surroundings is not always traced.)
- It reflects 60 % head-on (polished 75 %), in its own colour, for the lamps' and the sun's highlights and for the cube map alike.
  The gain over what the lights had computed is limited to 5.
- Ray Reconstruction's guides (`rr_guides.hlsl`) get the same split, or the model would clean metal as if it were paint.

Needs `F4RHI_GGX`. An executable other than the expected one: the log says "NOT available" and nothing changes.

## Switches

| switch | default | what |
|---|---|---|
| `F4RHI_METAL` | 0 | 1: on (options window, page "Reflections", row "Metal surfaces"; after a restart) |
| `F4RHI_METAL_AMOUNT` | 100 | how much of the change is made, % |
| `F4RHI_METAL_BODY` | 35 | what bare metal keeps of its body colour, % |
| `F4RHI_METAL_F0` | 60 | what it reflects head-on, % |
| `F4RHI_METAL_GAIN` | 5 | how many times brighter a highlight may get |
| `F4RHI_METAL_VIEW` | 0 | 1: the picture shows how much metal every pixel is (a test view) |

All but the first are read again all the time.

## Checks

- `rhi/materials/test.ps1`: the rules and the file reader, without the game.
- `rhi/lighting/test/build_composite.ps1`: the composite with and without marks; without marks the picture is unchanged.
- In the game the log counts what was judged. Mass Fusion's lobby: "816 material files read: 195 metal, 10 tinted, 1 polished, 610 not (0 could not be read)".
